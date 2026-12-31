/*
 * The Hierarchy panel (see hierarchy.h).
 */
#include "lsp/symbols/hierarchy.h"

#include "application/i18n.h"
#include "editor/editor.h"
#include "editor/tabs.h"
#include "lsp/client/client.h"
#include "lsp/json.h"
#include "lsp/symbols/symbols.h"
#include "window/window.h"
#include "window/palette.h"
#include "window/theme.h"

/* A symbol in the tree ------------------------------------------------------------------------ */

struct _TcodeCall {
  GObject parent;
  char *name, *where; /* "draw", "shape.c:12" */
  int kind;
  char *path;
  int line, column; /* of its name, 0-based */
  JsonNode *item;   /* the server's CallHierarchyItem / TypeHierarchyItem, sent back for the children */
  GListStore *children;
  gboolean asked;
};

#define TCODE_TYPE_CALL (tcode_call_get_type())
G_DECLARE_FINAL_TYPE(TcodeCall, tcode_call, TCODE, CALL, GObject)
G_DEFINE_FINAL_TYPE(TcodeCall, tcode_call, G_TYPE_OBJECT)

static void tcode_call_finalize(GObject *object)
{
  TcodeCall *self = TCODE_CALL(object);

  g_free(self->name);
  g_free(self->where);
  g_free(self->path);
  if (self->item)
    json_node_unref(self->item);
  g_clear_object(&self->children);
  G_OBJECT_CLASS(tcode_call_parent_class)->finalize(object);
}

static void tcode_call_class_init(TcodeCallClass *klass)
{
  G_OBJECT_CLASS(klass)->finalize = tcode_call_finalize;
}

static void tcode_call_init(TcodeCall *self G_GNUC_UNUSED)
{
}

static struct {
  App *app;
  GtkLabel *title, *note;
  GtkToggleButton *up, *down;
  GListStore *roots;
  GtkTreeListModel *tree;
  GtkListView *list;
  char *origin;    /* the editor asked from: its server answers about the children too */
  JsonNode *items; /* what the prepare request found */
  gboolean types;  /* types: supertypes / subtypes; else callers / callees */
  gboolean going_up;
  guint generation; /* a new tree: older answers are dropped */
  GtkToggleButton *follow;
  guint asking, following; /* the latest Shift+Alt+H and cursor prepare requests: older ones are dropped */
  char *skip_path;         /* where a row just opened its symbol: the cursor resting there is not followed */
  int skip_line;
  gint64 skip_until;
} hier;

#define SKIP_US (2 * G_USEC_PER_SEC) /* a row's file opens and its cursor rests within this */

static TcodeCall *hier_call_new(JsonNode *item)
{
  TcodeCall *call = g_object_new(TCODE_TYPE_CALL, NULL);
  const char *uri = json_string_at(item, "uri");
  char *base;

  call->item = json_node_copy(item);
  call->name = g_strdup(json_string_at(item, "name") ?: "");
  call->kind = (int)json_int_at(item, "kind", 0);
  call->path = uri ? lsp_uri_to_path(uri) : NULL;
  call->line = (int)json_int_at(item, "selectionRange.start.line", 0);
  call->column = (int)json_int_at(item, "selectionRange.start.character", 0);
  base = call->path ? g_path_get_basename(call->path) : g_strdup("");
  call->where = g_strdup_printf("%s:%d", base, call->line + 1);
  g_free(base);
  call->children = g_list_store_new(TCODE_TYPE_CALL);
  return call;
}

/* Asking for children ------------------------------------------------------------------------- */

typedef struct {
  TcodeCall *call; /* a reference */
  guint generation;
} HierAsked;

static void hier_on_children(JsonNode *result, gpointer data)
{
  HierAsked *a = data;
  JsonArray *array = result && JSON_NODE_HOLDS_ARRAY(result) ? json_node_get_array(result) : NULL;

  for (guint i = 0; a->generation == hier.generation && array && i < json_array_get_length(array); i++) {
    JsonNode *entry = json_array_get_element(array, i);
    /* incomingCalls: {from, fromRanges}; outgoingCalls: {to, fromRanges}; type hierarchy: items. */
    JsonNode *item = json_at(entry, "from") ? json_at(entry, "from")
                     : json_at(entry, "to") ? json_at(entry, "to")
                                            : entry;
    TcodeCall *child = hier_call_new(item);
    g_list_store_append(a->call->children, child);
    g_object_unref(child);
  }
  g_object_unref(a->call);
  g_free(a);
}

static void hier_ask_children(TcodeCall *call)
{
  Tab *tab = hier.origin && hier.app ? find_tab(hier.app, TAB_EDITOR, hier.origin) : NULL;
  const char *method = hier.types ? (hier.going_up ? "typeHierarchy/supertypes" : "typeHierarchy/subtypes")
                                  : (hier.going_up ? "callHierarchy/incomingCalls" : "callHierarchy/outgoingCalls");
  char *item, *params;
  HierAsked *a;

  if (call->asked || !tab)
    return;
  call->asked = TRUE;
  a = g_new0(HierAsked, 1);
  a->call = g_object_ref(call);
  a->generation = hier.generation;
  item = json_to_string(call->item, FALSE);
  params = g_strdup_printf("{\"item\":%s}", item);
  lsp_request(tab, method, params, NULL, hier_on_children, a);
  g_free(params);
  g_free(item);
}

static GListModel *hier_children_of(gpointer item, gpointer data G_GNUC_UNUSED)
{
  TcodeCall *call = item;

  hier_ask_children(call); /* when the row is shown, so its arrow knows */
  return G_LIST_MODEL(g_object_ref(call->children));
}

/* The tree ------------------------------------------------------------------------------------ */

static void hier_note(const char *text)
{
  gtk_label_set_text(hier.note, text ? text : "");
  gtk_widget_set_visible(GTK_WIDGET(hier.note), text != NULL);
}

/* The tree from the prepared items again, in the direction chosen. */
static void hier_restart(void)
{
  JsonArray *items = hier.items && JSON_NODE_HOLDS_ARRAY(hier.items) ? json_node_get_array(hier.items) : NULL;
  const char *name =
      items && json_array_get_length(items) ? json_string_at(json_array_get_element(items, 0), "name") : NULL;
  char *title;

  hier.generation++;
  g_list_store_remove_all(hier.roots);
  for (guint i = 0; items && i < json_array_get_length(items); i++) {
    TcodeCall *call = hier_call_new(json_array_get_element(items, i));
    g_list_store_append(hier.roots, call);
    g_object_unref(call);
  }
  gtk_button_set_label(GTK_BUTTON(hier.up), hier.types ? _("Supertypes") : _("Callers"));
  gtk_button_set_label(GTK_BUTTON(hier.down), hier.types ? _("Subtypes") : _("Callees"));
  label_shrinks(GTK_WIDGET(hier.up)); /* set_label takes it back */
  label_shrinks(GTK_WIDGET(hier.down));
  title = name ? g_strdup_printf(hier.types ? (hier.going_up ? _("Supertypes of %s") : _("Subtypes of %s"))
                                            : (hier.going_up ? _("Callers of %s") : _("Calls from %s")),
                                 name)
               : NULL;
  gtk_label_set_text(hier.title, title ? title : "");
  g_free(title);
  /* The roots open at once: their children are what was asked for. */
  for (guint i = 0; i < g_list_model_get_n_items(G_LIST_MODEL(hier.tree)); i++) {
    GtkTreeListRow *row = gtk_tree_list_model_get_row(hier.tree, i);
    if (row && gtk_tree_list_row_get_depth(row) == 0)
      gtk_tree_list_row_set_expanded(row, TRUE);
    g_clear_object(&row);
  }
}

void hierarchy_set_up(gboolean up)
{
  hier.going_up = up;
  if (hier.up) {
    gtk_toggle_button_set_active(hier.up, up);
    gtk_toggle_button_set_active(hier.down, !up);
  }
  if (hier.roots)
    hier_restart();
}

typedef struct {
  guint asking;
  gboolean types;
  char *followed; /* the editor whose cursor was followed; NULL for Shift+Alt+H */
} HierPrepared;

/* Whether two prepare answers name the same symbol first. */
static gboolean hier_same_symbol(JsonNode *a, JsonNode *b)
{
  JsonArray *x = a && JSON_NODE_HOLDS_ARRAY(a) ? json_node_get_array(a) : NULL;
  JsonArray *y = b && JSON_NODE_HOLDS_ARRAY(b) ? json_node_get_array(b) : NULL;
  JsonNode *i, *j;

  if (!x || !y || !json_array_get_length(x) || !json_array_get_length(y))
    return FALSE;
  i = json_array_get_element(x, 0);
  j = json_array_get_element(y, 0);
  return g_strcmp0(json_string_at(i, "uri"), json_string_at(j, "uri")) == 0 &&
         json_int_at(i, "selectionRange.start.line", -1) == json_int_at(j, "selectionRange.start.line", -1) &&
         json_int_at(i, "selectionRange.start.character", -1) == json_int_at(j, "selectionRange.start.character", -1);
}

static void hier_on_prepared(JsonNode *result, gpointer data)
{
  HierPrepared *p = data;
  gboolean found = result && JSON_NODE_HOLDS_ARRAY(result) && json_array_get_length(json_node_get_array(result));

  /* Followed: nothing there, or the symbol already shown, leaves the tree as it is. */
  gboolean take = p->followed ? p->asking == hier.following && found &&
                                    !(p->types == hier.types && hier_same_symbol(result, hier.items))
                              : p->asking == hier.asking;

  if (take && hier.roots) {
    if (p->followed) {
      g_set_str(&hier.origin, p->followed);
      hier.generation++;
      hier.asking++; /* an older Shift+Alt+H's answer */
    }
    if (hier.items)
      json_node_unref(hier.items);
    hier.items = result ? json_node_copy(result) : NULL;
    hier.types = p->types;
    if (!result || !JSON_NODE_HOLDS_ARRAY(result) || json_array_get_length(json_node_get_array(result)) == 0)
      hier_note(p->types ? _("No type at the cursor.") : _("No function at the cursor."));
    else
      hier_note(NULL);
    hier_restart();
  }
  g_free(p->followed);
  g_free(p);
}

/* Asks tab's server for the symbol at its cursor; followed: for the cursor resting there. */
static void hier_prepare(Tab *tab, gboolean types, gboolean followed)
{
  GtkTextIter cursor;
  char *position, *params;
  HierPrepared *p = g_new0(HierPrepared, 1);

  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &cursor,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
  position = lsp_position_params(tab, &cursor);
  params = g_strdup_printf("{%s}", position);
  p->asking = followed ? ++hier.following : ++hier.asking;
  if (!followed)
    hier.following++; /* an older cursor's answer */
  p->types = types;
  p->followed = followed ? g_strdup(tab->path) : NULL;
  lsp_request(tab, types ? "textDocument/prepareTypeHierarchy" : "textDocument/prepareCallHierarchy", params, NULL,
              hier_on_prepared, p);
  g_free(params);
  g_free(position);
}

void hierarchy_show(Tab *tab, gboolean types)
{
  if (!hier.roots)
    return;
  show_sidebar_page(tab->app, "hierarchy");
  if (!lsp_has(tab) || !lsp_capability(tab, types ? "typeHierarchyProvider" : "callHierarchyProvider")) {
    hier.generation++;
    hier.asking++;
    hier.following++;
    g_list_store_remove_all(hier.roots);
    gtk_label_set_text(hier.title, "");
    hier_note(types ? _("The language server has no type hierarchy for this file.")
                    : _("The language server has no call hierarchy for this file."));
    return;
  }
  g_set_str(&hier.origin, tab->path);
  hier.generation++;
  hier_note(types ? _("Looking for the type…") : _("Looking for the function…"));
  hier_prepare(tab, types, FALSE);
}

void hierarchy_cursor_moved(Tab *tab)
{
  GtkTextIter cursor;
  gboolean types = hier.types;

  if (!hier.roots || !gtk_toggle_button_get_active(hier.follow) || tab != current_tab(tab->app) ||
      !panel_shown(tab->app, "hierarchy") || !lsp_has(tab))
    return;
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &cursor,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
  if (hier.skip_path && g_get_monotonic_time() < hier.skip_until && g_strcmp0(hier.skip_path, tab->path) == 0 &&
      gtk_text_iter_get_line(&cursor) == hier.skip_line) {
    g_clear_pointer(&hier.skip_path, g_free); /* the row's own symbol: the tree stays */
    return;
  }
  if (!lsp_capability(tab, types ? "typeHierarchyProvider" : "callHierarchyProvider"))
    return;
  hier_prepare(tab, types, TRUE);
}

/* Rows ---------------------------------------------------------------------------------------- */

static void hier_setup_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item,
                           gpointer data G_GNUC_UNUSED)
{
  GtkWidget *expander = gtk_tree_expander_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  GtkWidget *kind = gtk_label_new(NULL), *name = gtk_label_new(NULL), *where = gtk_label_new(NULL);

  gtk_widget_add_css_class(kind, "kind");
  gtk_widget_add_css_class(where, "where");
  gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
  gtk_label_set_ellipsize(GTK_LABEL(where), PANGO_ELLIPSIZE_START);
  gtk_box_append(GTK_BOX(box), kind);
  gtk_box_append(GTK_BOX(box), name);
  gtk_box_append(GTK_BOX(box), where);
  gtk_tree_expander_set_child(GTK_TREE_EXPANDER(expander), box);
  gtk_list_item_set_child(item, expander);
}

static void hier_bind_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item,
                          gpointer data G_GNUC_UNUSED)
{
  GtkTreeListRow *row = gtk_list_item_get_item(item);
  GtkWidget *expander = gtk_list_item_get_child(item);
  GtkWidget *kind = gtk_widget_get_first_child(gtk_tree_expander_get_child(GTK_TREE_EXPANDER(expander)));
  GtkWidget *name = gtk_widget_get_next_sibling(kind), *where = gtk_widget_get_next_sibling(name);
  TcodeCall *call = gtk_tree_list_row_get_item(row);

  gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(expander), row);
  gtk_label_set_text(GTK_LABEL(kind), symbols_kind_mark(call->kind));
  gtk_label_set_text(GTK_LABEL(name), call->name);
  gtk_label_set_text(GTK_LABEL(where), call->where);
  gtk_widget_set_tooltip_text(expander, call->path);
  g_object_unref(call);
}

/* A row activated: its symbol's file opens at its name. */
static void hier_on_activate(GtkListView *list G_GNUC_UNUSED, guint position, gpointer data G_GNUC_UNUSED)
{
  GtkTreeListRow *row = gtk_tree_list_model_get_row(hier.tree, position);
  TcodeCall *call = row ? gtk_tree_list_row_get_item(row) : NULL;

  if (call && call->path) {
    g_set_str(&hier.skip_path, call->path);
    hier.skip_line = call->line;
    hier.skip_until = g_get_monotonic_time() + SKIP_US;
    open_file_at(hier.app, call->path, call->line + 1, call->column + 1);
  }
  g_clear_object(&call);
  g_clear_object(&row);
}

static void hier_add_text(GString *out, GListModel *level, int depth)
{
  for (guint i = 0; i < g_list_model_get_n_items(level); i++) {
    TcodeCall *call = g_list_model_get_item(level, i);
    g_string_append_printf(out, "%*s%s %s\n", depth * 2, "", call->name, call->where);
    hier_add_text(out, G_LIST_MODEL(call->children), depth + 1);
    g_object_unref(call);
  }
}

char *hierarchy_text(void)
{
  GString *out = g_string_new(NULL);

  g_string_append_printf(out, "[%s]\n", hier.title ? gtk_label_get_text(hier.title) : "");
  if (hier.note && gtk_widget_get_visible(GTK_WIDGET(hier.note)))
    g_string_append_printf(out, "(%s)\n", gtk_label_get_text(hier.note));
  if (hier.roots)
    hier_add_text(out, G_LIST_MODEL(hier.roots), 0);
  return g_string_free(out, FALSE);
}

static void hier_on_direction(GtkToggleButton *button, gpointer data G_GNUC_UNUSED)
{
  if (!gtk_toggle_button_get_active(button))
    return;
  gboolean up = button == hier.up;
  if (up != hier.going_up)
    hierarchy_set_up(up);
}

static const char *const hierarchy_css = ".tcode-hierarchy { background: var(--tc-panel); }"
                                         ".tcode-hierarchy listview { background: transparent; }"
                                         ".tcode-hierarchy .title { color: var(--tc-fg-strong); margin: 8px 8px 4px; }"
                                         ".tcode-hierarchy .note { color: var(--tc-fg-dim); margin: 8px; }"
                                         ".tcode-hierarchy .kind { color: var(--tc-accent); min-width: 16px; }"
                                         ".tcode-hierarchy .where { color: var(--tc-fg-faint); font-size: 0.85em; }"
                                         ".tcode-hierarchy .directions { margin: 4px 8px; }"
                                         ".tcode-hierarchy .directions button { min-height: 0; padding: 1px 8px; }";

static const char *const hier_default_note =
    N_("Shift+Alt+H on a function shows its callers and callees, \"Show Type Hierarchy\" a type's "
       "supertypes and subtypes; with Follow on, the panel shows the function at the cursor by itself.");

void hierarchy_reset(void)
{
  hier.generation++;
  hier.asking++;
  hier.following++;
  g_clear_pointer(&hier.origin, g_free);
  g_clear_pointer(&hier.items, json_node_unref);
  g_clear_pointer(&hier.skip_path, g_free);
  hier.skip_line = 0;
  hier.skip_until = 0;
  if (hier.roots)
    g_list_store_remove_all(hier.roots);
  if (hier.title)
    gtk_label_set_text(hier.title, "");
  if (hier.note)
    hier_note(_(hier_default_note));
}

/* The panel went (its window closed): answers still on their way find no tree to change. */
static void hier_on_destroy(GtkWidget *panel G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  g_clear_object(&hier.roots);
  hier.generation++;
  hier.asking++;
  hier.following++;
}

GtkWidget *hierarchy_panel(App *t)
{
  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), *scroll = gtk_scrolled_window_new();
  GtkWidget *directions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *directions_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkListItemFactory *factory = gtk_signal_list_item_factory_new();

  palette_add_css(hierarchy_css);
  hier.app = t;
  hier.going_up = TRUE;
  gtk_widget_add_css_class(panel, "tcode-hierarchy");

  hier.title = GTK_LABEL(gtk_label_new(NULL));
  gtk_widget_add_css_class(GTK_WIDGET(hier.title), "title");
  gtk_label_set_xalign(hier.title, 0);
  gtk_label_set_ellipsize(hier.title, PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(panel), GTK_WIDGET(hier.title));

  gtk_widget_add_css_class(directions_row, "directions");
  gtk_widget_add_css_class(directions, "linked");
  hier.up = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label(_("Callers")));
  hier.down = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label(_("Callees")));
  gtk_toggle_button_set_group(hier.down, hier.up);
  gtk_toggle_button_set_active(hier.up, TRUE);
  g_signal_connect(hier.up, "toggled", G_CALLBACK(hier_on_direction), NULL);
  g_signal_connect(hier.down, "toggled", G_CALLBACK(hier_on_direction), NULL);
  gtk_box_append(GTK_BOX(directions), GTK_WIDGET(hier.up));
  gtk_box_append(GTK_BOX(directions), GTK_WIDGET(hier.down));
  hier.follow = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label(_("Follow")));
  gtk_widget_add_css_class(GTK_WIDGET(hier.follow), "follow");
  gtk_widget_set_tooltip_text(GTK_WIDGET(hier.follow), _("Show the function or type at the cursor once it rests"));
  gtk_toggle_button_set_active(hier.follow, TRUE);
  gtk_box_append(GTK_BOX(directions_row), GTK_WIDGET(directions));
  gtk_box_append(GTK_BOX(directions_row), GTK_WIDGET(hier.follow));
  label_shrinks(GTK_WIDGET(hier.up));
  label_shrinks(GTK_WIDGET(hier.down));
  label_shrinks(GTK_WIDGET(hier.follow));
  gtk_box_append(GTK_BOX(panel), directions_row);

  hier.note = GTK_LABEL(gtk_label_new(NULL));
  gtk_widget_add_css_class(GTK_WIDGET(hier.note), "note");
  gtk_label_set_wrap(hier.note, TRUE);
  gtk_label_set_xalign(hier.note, 0);
  gtk_box_append(GTK_BOX(panel), GTK_WIDGET(hier.note));
  hier_note(_(hier_default_note));

  hier.roots = g_list_store_new(TCODE_TYPE_CALL);
  hier.tree =
      gtk_tree_list_model_new(G_LIST_MODEL(g_object_ref(hier.roots)), FALSE, FALSE, hier_children_of, NULL, NULL);
  g_signal_connect(factory, "setup", G_CALLBACK(hier_setup_row), NULL);
  g_signal_connect(factory, "bind", G_CALLBACK(hier_bind_row), NULL);
  hier.list = GTK_LIST_VIEW(
      gtk_list_view_new(GTK_SELECTION_MODEL(gtk_single_selection_new(G_LIST_MODEL(g_object_ref(hier.tree)))), factory));
  gtk_list_view_set_single_click_activate(hier.list, TRUE);
  g_signal_connect(hier.list, "activate", G_CALLBACK(hier_on_activate), NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(hier.list));
  gtk_widget_set_vexpand(scroll, TRUE);
  gtk_box_append(GTK_BOX(panel), scroll);
  g_signal_connect(panel, "destroy", G_CALLBACK(hier_on_destroy), NULL);
  return panel;
}
