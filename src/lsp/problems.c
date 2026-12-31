/*
 * Problems panel: lists diagnostics (errors, warnings, notes) across open files.
 */
#include "lsp/problems.h"

#include "application/i18n.h"
#include "editor/editor.h"
#include "editor/tabs.h"
#include "files/files.h"
#include "lsp/inline/diagnostics.h"
#include "window/window.h"
#include "window/palette.h"

static const char *const problems_css =
    ".tcode-problems { background: var(--tc-panel); }"
    ".tcode-problems-header { padding: 4px 8px; border-bottom: 1px solid var(--tc-border); font-size: 0.85em; }"
    ".tcode-problems-badge { font-weight: bold; margin-right: 12px; }"
    ".tcode-problem-row { padding: 4px 8px; }"
    ".tcode-problems-section { padding: 6px 8px 2px; font-size: 0.85em; font-weight: bold; color: var(--tc-fg-dim); }"
    ".tcode-problem-error { color: var(--tc-error); }"
    ".tcode-problem-warning { color: var(--tc-warning); }"
    ".tcode-problem-info { color: var(--tc-info); }"
    ".tcode-problem-location { color: var(--tc-fg-dim); font-size: 0.85em; margin-left: 8px; }";

/* One diagnostic as a row of the list. */
G_DECLARE_FINAL_TYPE(TcodeProblem, tcode_problem, TCODE, PROBLEM, GObject)

struct _TcodeProblem {
  GObject parent;
  char *path, *message, *place, *tip;
  int line, col, kind; /* kind: 0 error, 1 warning, 2 the rest, 3 a section's heading (message) */
};

G_DEFINE_FINAL_TYPE(TcodeProblem, tcode_problem, G_TYPE_OBJECT)

static void tcode_problem_finalize(GObject *object)
{
  TcodeProblem *self = TCODE_PROBLEM(object);

  g_free(self->path);
  g_free(self->message);
  g_free(self->place);
  g_free(self->tip);
  G_OBJECT_CLASS(tcode_problem_parent_class)->finalize(object);
}

static void tcode_problem_class_init(TcodeProblemClass *klass)
{
  G_OBJECT_CLASS(klass)->finalize = tcode_problem_finalize;
}

static void tcode_problem_init(TcodeProblem *self G_GNUC_UNUSED)
{
}

typedef struct {
  App *app;
  GtkWidget *panel;
  GtkWidget *list;   /* GtkListView over model: only the rows in sight have widgets */
  GListStore *model; /* TcodeProblem */
  GtkWidget *empty_label;
  GtkLabel *err_label;
  GtkLabel *warn_label;
  GtkLabel *info_label;
  guint update_id; /* a rebuild waiting for the main loop to be idle */
  gboolean stale;  /* the list changed while the panel was hidden: rebuilt when it shows */
  char *shown;     /* what the rows say, one line each: the same list again builds nothing */
} ProblemsView;

static ProblemsView pv = { 0 };

enum { KIND_HEADING = 3 };

/* A row (Enter, a click) opens its place. */
static void on_row_activated(GtkListView *list G_GNUC_UNUSED, guint position, gpointer user_data)
{
  App *t = user_data;
  TcodeProblem *problem = pv.model ? g_list_model_get_item(G_LIST_MODEL(pv.model), position) : NULL;

  if (t && problem && problem->kind != KIND_HEADING)
    open_file_at(t, problem->path, problem->line, problem->col);
  g_clear_object(&problem);
}

void problems_focus(App *t)
{
  (void)t;
  if (pv.list)
    gtk_widget_grab_focus(pv.list);
}

/* A row's widgets, made once and used for whichever problem scrolls into sight: an icon, the message
 * and its place. */
static void setup_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item, gpointer data G_GNUC_UNUSED)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *icon = gtk_image_new(), *label = gtk_label_new(NULL), *where = gtk_label_new(NULL);

  gtk_widget_add_css_class(box, "tcode-problem-row");
  gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(label, TRUE);
  gtk_widget_add_css_class(where, "tcode-problem-location");
  gtk_box_append(GTK_BOX(box), icon);
  gtk_box_append(GTK_BOX(box), label);
  gtk_box_append(GTK_BOX(box), where);
  gtk_list_item_set_child(item, box);
}

static void bind_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item, gpointer data G_GNUC_UNUSED)
{
  static const char *const icons[] = { "tcode-error-symbolic", "tcode-warning-symbolic", "tcode-info-symbolic" };
  static const char *const classes[] = { "tcode-problem-error", "tcode-problem-warning", "tcode-problem-info" };
  TcodeProblem *problem = gtk_list_item_get_item(item);
  GtkWidget *box = gtk_list_item_get_child(item), *icon = gtk_widget_get_first_child(box);
  GtkWidget *label = gtk_widget_get_next_sibling(icon), *where = gtk_widget_get_next_sibling(label);
  gboolean heading = problem->kind == KIND_HEADING;

  gtk_list_item_set_activatable(item, !heading);
  gtk_list_item_set_selectable(item, !heading);
  gtk_list_item_set_focusable(item, !heading);
  gtk_widget_set_visible(icon, !heading);
  gtk_widget_set_visible(where, !heading);
  gtk_widget_remove_css_class(box, heading ? "tcode-problem-row" : "tcode-problems-section");
  gtk_widget_add_css_class(box, heading ? "tcode-problems-section" : "tcode-problem-row");
  gtk_label_set_text(GTK_LABEL(label), problem->message);
  gtk_widget_set_tooltip_text(box, problem->tip);
  if (heading)
    return;
  gtk_image_set_from_icon_name(GTK_IMAGE(icon), icons[problem->kind]);
  for (int k = 0; k < 3; k++)
    gtk_widget_remove_css_class(icon, classes[k]);
  gtk_widget_add_css_class(icon, classes[problem->kind]);
  gtk_label_set_text(GTK_LABEL(where), problem->place);
}

/* A diagnostic's row: its message, its place in the file and the tooltip that names the whole path. */
static TcodeProblem *problem_new(Tab *tab, const char *name, Diagnostic *d, int kind)
{
  TcodeProblem *problem = g_object_new(tcode_problem_get_type(), NULL);
  int line = 1, col = 1;

  diagnostic_position(tab, d, &line, &col);
  problem->path = g_strdup(tab->path);
  problem->message = g_strdup(diagnostic_message(d));
  problem->place = g_strdup_printf("%s:%d:%d", name, line, col);
  problem->tip = g_strdup_printf("%s (%s:%d:%d)", problem->message, tab->path, line, col);
  problem->line = line;
  problem->col = col;
  problem->kind = kind;
  return problem;
}

/* A section's heading row. */
static TcodeProblem *heading_new(const char *title)
{
  TcodeProblem *heading = g_object_new(tcode_problem_get_type(), NULL);

  heading->message = g_strdup(title);
  heading->kind = KIND_HEADING;
  return heading;
}

/* The diagnostics of an editor tab with a file, or NULL. */
static GPtrArray *tab_diagnostics(Tab *tab)
{
  return tab->kind == TAB_EDITOR && tab->path ? diagnostics_of(tab) : NULL;
}

/* What the rows would say now: each diagnostic's file, whether it is on screen, its place, severity
 * and message. */
static char *problems_text(App *t)
{
  GString *text = g_string_new(NULL);

  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    GPtrArray *diags = tab_diagnostics(tab);
    gboolean shown = diags && diags->len > 0 && tab_shown(tab);
    for (guint j = 0; diags && j < diags->len; j++) {
      Diagnostic *d = g_ptr_array_index(diags, j);
      int line = 1, col = 1;
      diagnostic_position(tab, d, &line, &col);
      g_string_append_printf(text, "%d:%s:%d:%d:%d:%s\n", shown, tab->path, line, col, diagnostic_severity(d),
                             diagnostic_message(d));
    }
  }
  return g_string_free(text, FALSE);
}

/* Adds the rows of the open editors on screen (shown) or behind other tabs, under their heading when
 * they have any; counts them by kind. */
static void add_section(App *t, GPtrArray *rows, gboolean shown, int counts[3])
{
  gboolean headed = FALSE;

  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    GPtrArray *diags = tab_diagnostics(tab);
    if (!diags || diags->len == 0 || tab_shown(tab) != shown)
      continue;
    if (!headed)
      g_ptr_array_add(rows, heading_new(shown ? _("On Screen") : _("Other Open Files")));
    headed = TRUE;
    char *name = g_path_get_basename(tab->path);
    for (guint j = 0; j < diags->len; j++) {
      Diagnostic *d = g_ptr_array_index(diags, j);
      int severity = diagnostic_severity(d), kind = severity == 1 ? 0 : severity == 2 ? 1 : 2;
      counts[kind]++;
      g_ptr_array_add(rows, problem_new(tab, name, d, kind));
    }
    g_free(name);
  }
}

/* "3 Errors": format has the count's place. */
static void set_count(GtkLabel *label, const char *format, int count)
{
  char *text = g_strdup_printf(format, count);

  gtk_label_set_text(label, text);
  g_free(text);
}

static void show_counts(const int counts[3])
{
  set_count(pv.err_label, i18n_plural("%d Error", "%d Errors", (unsigned long)counts[0]), counts[0]);
  set_count(pv.warn_label, i18n_plural("%d Warning", "%d Warnings", (unsigned long)counts[1]), counts[1]);
  set_count(pv.info_label, i18n_plural("%d Note", "%d Notes", (unsigned long)counts[2]), counts[2]);
}

/* Rebuilds the list from every open editor's diagnostics, the files on screen first (when they are not the ones shown: the
 * server sends a file's list again after each change, mostly the same). */
static void rebuild(App *t)
{
  int counts[3] = { 0 }; /* errors, warnings, the rest */
  char *text = problems_text(t);

  if (g_strcmp0(text, pv.shown) == 0) {
    g_free(text);
    return;
  }
  g_free(pv.shown);
  pv.shown = text;
  GPtrArray *rows = g_ptr_array_new_with_free_func(g_object_unref);
  add_section(t, rows, TRUE, counts);
  add_section(t, rows, FALSE, counts);
  g_list_store_splice(pv.model, 0, g_list_model_get_n_items(G_LIST_MODEL(pv.model)), rows->pdata, rows->len);
  g_ptr_array_unref(rows);
  show_counts(counts);
  gtk_widget_set_visible(pv.empty_label, counts[0] + counts[1] + counts[2] == 0);
  gtk_widget_set_visible(gtk_widget_get_parent(pv.list), counts[0] + counts[1] + counts[2] > 0); /* its scroll */
}

/* A hidden panel is not laid out, and GtkListView lets go of removed rows only then: it is rebuilt
 * when it shows instead (also less work). */
static gboolean rebuild_now(gpointer data)
{
  pv.update_id = 0;
  if (gtk_widget_get_mapped(pv.panel))
    rebuild(data);
  else
    pv.stale = TRUE;
  return G_SOURCE_REMOVE;
}

static void on_panel_map(GtkWidget *panel G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  if (pv.stale) {
    pv.stale = FALSE;
    rebuild(pv.app);
  }
}

/* The server publishes diagnostics file by file, often while typing: one rebuild for a burst. */
void problems_update(App *t)
{
  if (t)
    files_problems_changed(t);
  if (!pv.list || !t || t->closing || pv.update_id)
    return;
  pv.update_id = g_idle_add(rebuild_now, t);
}

/* The panel goes with its window: a rebuild still waiting must not reach its widgets. */
static void on_panel_destroy(GtkWidget *panel G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  g_clear_handle_id(&pv.update_id, g_source_remove);
  g_free(pv.shown);
  g_clear_object(&pv.model);
  pv = (ProblemsView){ 0 };
}

GtkWidget *problems_panel(App *t)
{
  pv.app = t;

  palette_add_css(problems_css);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(box, "tcode-problems");

  /* Header bar with badges */
  GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_add_css_class(header, "tcode-problems-header");

  pv.err_label = GTK_LABEL(gtk_label_new(NULL));
  gtk_widget_add_css_class(GTK_WIDGET(pv.err_label), "tcode-problem-error");
  gtk_widget_add_css_class(GTK_WIDGET(pv.err_label), "tcode-problems-badge");
  gtk_label_set_ellipsize(pv.err_label, PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(header), GTK_WIDGET(pv.err_label));

  pv.warn_label = GTK_LABEL(gtk_label_new(NULL));
  gtk_widget_add_css_class(GTK_WIDGET(pv.warn_label), "tcode-problem-warning");
  gtk_widget_add_css_class(GTK_WIDGET(pv.warn_label), "tcode-problems-badge");
  gtk_label_set_ellipsize(pv.warn_label, PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(header), GTK_WIDGET(pv.warn_label));

  pv.info_label = GTK_LABEL(gtk_label_new(NULL));
  gtk_widget_add_css_class(GTK_WIDGET(pv.info_label), "tcode-problem-info");
  gtk_widget_add_css_class(GTK_WIDGET(pv.info_label), "tcode-problems-badge");
  gtk_label_set_ellipsize(pv.info_label, PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(header), GTK_WIDGET(pv.info_label));

  show_counts((const int[3]){ 0 });
  gtk_box_append(GTK_BOX(box), header);

  /* Scrolled list of problems */
  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_widget_set_vexpand(scroll, TRUE);
  gtk_widget_set_hexpand(scroll, TRUE);

  GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
  GtkSingleSelection *selection;
  pv.model = g_list_store_new(tcode_problem_get_type());
  selection = gtk_single_selection_new(G_LIST_MODEL(g_object_ref(pv.model)));
  gtk_single_selection_set_autoselect(selection, FALSE);
  gtk_single_selection_set_can_unselect(selection, TRUE);
  g_signal_connect(factory, "setup", G_CALLBACK(setup_row), NULL);
  g_signal_connect(factory, "bind", G_CALLBACK(bind_row), NULL);
  pv.list = gtk_list_view_new(GTK_SELECTION_MODEL(selection), factory);
  gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(pv.list), TRUE);
  gtk_widget_set_vexpand(pv.list, TRUE);
  g_signal_connect(pv.list, "activate", G_CALLBACK(on_row_activated), t);

  pv.empty_label = gtk_label_new(_("No problems have been detected in the workspace."));
  gtk_widget_set_margin_top(pv.empty_label, 20);
  gtk_widget_set_margin_bottom(pv.empty_label, 20);
  gtk_widget_add_css_class(pv.empty_label, "tcode-problem-location");

  gtk_box_append(GTK_BOX(box), pv.empty_label);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), pv.list); /* directly: it makes the rows in sight */
  gtk_box_append(GTK_BOX(box), scroll);

  pv.panel = box;
  g_signal_connect(box, "destroy", G_CALLBACK(on_panel_destroy), NULL);
  g_signal_connect(box, "map", G_CALLBACK(on_panel_map), NULL);
  pv.stale = TRUE; /* built when it first shows */

  return box;
}
