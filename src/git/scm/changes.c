/*
 * The Source Control panel's Staged Changes and Changes lists (see state.h): a row per file with
 * its buttons and status letter; a click shows its changes side by side, its right-click menu stages,
 * discards, opens or copies.
 */
#include "git/scm/scm.h"

#include "application/i18n.h"
#include "git/scm/state.h"

#include "editor/editor.h"
#include "files/files.h"
#include "git/compare.h"
#include "git/gitstatus.h"
#include "popups/contextmenu.h"
#include "window/window.h"

#include <string.h>

/* Lists -------------------------------------------------------------------------------------- */

/* A small flat button with an icon (stage, unstage, discard, refresh), shown on hover. */
GtkWidget *scm_icon_button(const char *icon, const char *tooltip)
{
  GtkWidget *button = gtk_button_new_from_icon_name(icon);

  gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
  gtk_widget_set_focusable(button, FALSE);
  gtk_widget_set_tooltip_text(button, tooltip);
  gtk_widget_add_css_class(button, "tool");
  return button;
}

/* Puts a row's main content in a flat button that activates the row: a click, Enter or the
 * accessibility "click" action all open it. */
GtkWidget *scm_open_button(GtkWidget *row, GtkWidget *content)
{
  GtkWidget *button = gtk_button_new();

  gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
  gtk_widget_add_css_class(button, "open");
  gtk_widget_set_hexpand(button, TRUE);
  gtk_button_set_child(GTK_BUTTON(button), content);
  g_signal_connect_swapped(button, "clicked", G_CALLBACK(gtk_widget_activate), row);
  return button;
}

/* The colored status letter on the right of a row (M, A, D, R, U, !). */
GtkWidget *scm_code_label(char code)
{
  char text[2] = { code, 0 };
  char *class = g_strdup_printf("code-%c", code == '!' ? 'x' : code);
  GtkWidget *label = gtk_label_new(text);

  gtk_widget_add_css_class(label, "code");
  gtk_widget_add_css_class(label, class);
  g_free(class);
  return label;
}

/* A row: name, its folder dimmed, then the buttons and the status letter on the right. */
GtkWidget *scm_file_row(const char *path, char code, GtkWidget **box_out)
{
  GtkWidget *row = gtk_list_box_row_new();
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *names = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  char *name = g_path_get_basename(path), *dir = g_path_get_dirname(path);
  GtkWidget *label = gtk_label_new(name);
  GtkWidget *folder = gtk_label_new(strcmp(dir, ".") == 0 ? "" : dir);

  gtk_label_set_ellipsize(GTK_LABEL(folder), PANGO_ELLIPSIZE_START);
  gtk_widget_add_css_class(folder, "dim");
  gtk_widget_set_hexpand(folder, TRUE);
  gtk_label_set_xalign(GTK_LABEL(folder), 0);
  gtk_box_append(GTK_BOX(names), label);
  gtk_box_append(GTK_BOX(names), folder);
  gtk_box_append(GTK_BOX(box), scm_open_button(row, names));
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
  gtk_widget_set_tooltip_text(row, path);
  *box_out = box;
  g_object_set_data(G_OBJECT(row), "code", GINT_TO_POINTER(code));
  g_free(dir);
  g_free(name);
  return row;
}

/* The virtualized changes model (Staged Changes + Changes in one GtkListView) ---------------- */

struct _TcodeScmRow {
  GObject parent;
  gboolean header;
  gboolean staged;
  gboolean open;
  char *title;
  Change *change; /* borrowed from scm.staged / scm.changes; replaced before those arrays are freed */
  char *changelist;
};

#define TCODE_TYPE_SCM_ROW (tcode_scm_row_get_type())
G_DECLARE_FINAL_TYPE(TcodeScmRow, tcode_scm_row, TCODE, SCM_ROW, GObject)
G_DEFINE_FINAL_TYPE(TcodeScmRow, tcode_scm_row, G_TYPE_OBJECT)

static void tcode_scm_row_finalize(GObject *object)
{
  TcodeScmRow *self = TCODE_SCM_ROW(object);

  g_free(self->title);
  g_free(self->changelist);
  G_OBJECT_CLASS(tcode_scm_row_parent_class)->finalize(object);
}

static void tcode_scm_row_class_init(TcodeScmRowClass *klass)
{
  G_OBJECT_CLASS(klass)->finalize = tcode_scm_row_finalize;
}

static void tcode_scm_row_init(TcodeScmRow *self G_GNUC_UNUSED)
{
}

static TcodeScmRow *scm_row_header(gboolean staged, const char *title, gboolean open)
{
  TcodeScmRow *row = g_object_new(TCODE_TYPE_SCM_ROW, NULL);

  row->header = TRUE;
  row->staged = staged;
  row->open = open;
  row->title = g_strdup(title);
  return row;
}

static TcodeScmRow *scm_row_change(Change *c, const char *changelist, gboolean staged)
{
  TcodeScmRow *row = g_object_new(TCODE_TYPE_SCM_ROW, NULL);

  row->staged = staged;
  row->change = c;
  row->changelist = g_strdup(changelist);
  return row;
}

/* Walks up from any widget inside a recycled list-item row to its bound TcodeScmRow. */
static TcodeScmRow *row_of_widget(GtkWidget *w)
{
  for (; w; w = gtk_widget_get_parent(w)) {
    TcodeScmRow *row = g_object_get_data(G_OBJECT(w), "scm-row");
    if (row)
      return row;
  }
  return NULL;
}

static void on_header_action_clicked(GtkButton *button, gpointer data G_GNUC_UNUSED)
{
  TcodeScmRow *row = row_of_widget(GTK_WIDGET(button));

  if (!row || !row->header)
    return;
  if (row->staged)
    scm_unstage_all();
  else
    scm_stage_all();
}

static void on_stage_clicked(GtkButton *button, gpointer data G_GNUC_UNUSED)
{
  TcodeScmRow *row = row_of_widget(GTK_WIDGET(button));

  if (row && !row->header && row->change)
    scm_stage(row->change->path);
}

static void on_unstage_clicked(GtkButton *button, gpointer data G_GNUC_UNUSED)
{
  TcodeScmRow *row = row_of_widget(GTK_WIDGET(button));

  if (row && !row->header && row->change)
    scm_unstage(row->change);
}

static void on_discard_clicked(GtkButton *button, gpointer data G_GNUC_UNUSED)
{
  TcodeScmRow *row = row_of_widget(GTK_WIDGET(button));

  if (row && !row->header && row->change)
    scm_discard(row->change);
}

/* Rebuilds the flat model from scm.staged and scm.changes in one splice. */
void scm_rebuild_changes(void)
{
  GitRepo *r = git_shown_repo(scm.app);
  GHashTable *changelists = r && r->kind == VCS_SVN ? r->changelists : NULL;
  GPtrArray *items;
  char *title;

  if (!scm.changes_model)
    return;
  items = g_ptr_array_new_with_free_func(g_object_unref);
  if (scm.staged->len > 0) {
    title = g_strdup_printf(_("STAGED CHANGES  %u"), scm.staged->len);
    g_ptr_array_add(items, scm_row_header(TRUE, title, scm.staged_open));
    g_free(title);
    if (scm.staged_open) {
      for (guint i = 0; i < scm.staged->len; i++) {
        Change *c = g_ptr_array_index(scm.staged, i);
        const char *cl = changelists ? g_hash_table_lookup(changelists, c->path) : NULL;
        g_ptr_array_add(items, scm_row_change(c, cl, TRUE));
      }
    }
  }
  title = g_strdup_printf(_("CHANGES  %u"), scm.changes->len);
  g_ptr_array_add(items, scm_row_header(FALSE, title, scm.changes_open));
  g_free(title);
  if (scm.changes_open) {
    for (guint i = 0; i < scm.changes->len; i++) {
      Change *c = g_ptr_array_index(scm.changes, i);
      const char *cl = changelists ? g_hash_table_lookup(changelists, c->path) : NULL;
      g_ptr_array_add(items, scm_row_change(c, cl, FALSE));
    }
  }
  g_list_store_splice(scm.changes_model, 0, g_list_model_get_n_items(G_LIST_MODEL(scm.changes_model)), items->pdata,
                      items->len);
  g_ptr_array_unref(items);
}

guint scm_changes_model_count(gboolean staged)
{
  guint n = scm.changes_model ? g_list_model_get_n_items(G_LIST_MODEL(scm.changes_model)) : 0;
  guint count = 0;

  for (guint i = 0; i < n; i++) {
    TcodeScmRow *row = g_list_model_get_item(G_LIST_MODEL(scm.changes_model), i);
    if (!row->header && row->staged == staged)
      count++;
    g_object_unref(row);
  }
  return count;
}

gboolean scm_changes_model_has_changelist(gboolean staged, const char *name)
{
  guint n = scm.changes_model ? g_list_model_get_n_items(G_LIST_MODEL(scm.changes_model)) : 0;

  for (guint i = 0; i < n; i++) {
    TcodeScmRow *row = g_list_model_get_item(G_LIST_MODEL(scm.changes_model), i);
    gboolean hit = !row->header && row->staged == staged && g_strcmp0(row->changelist, name) == 0;
    g_object_unref(row);
    if (hit)
      return TRUE;
  }
  return FALSE;
}

/* Whether path has staged changes too. */
static gboolean has_staged(const char *path)
{
  for (guint i = 0; i < scm.staged->len; i++)
    if (strcmp(((Change *)g_ptr_array_index(scm.staged, i))->path, path) == 0)
      return TRUE;
  return FALSE;
}

/* Each comparison below goes into the temporary tab unless keep (a double or middle click). */
static void next(gboolean keep)
{
  if (!keep)
    compare_next_temporary();
}

/* A file with nothing to compare with opens as it is: temporary, like the Files panel's, unless keep. */
static void open_plain(App *t, const char *path, gboolean keep)
{
  (keep ? open_file : open_file_temporary)(t, path);
}

/* A staged change: the staged version (the index) next to the last commit's. */
static void show_staged(App *t, const Change *c, gboolean keep)
{
  next(keep);
  if (c->code == 'A')
    compare_revisions(t, NULL, NULL, INDEX_REV, c->path); /* new: only the staged version */
  else if (c->code == 'D')
    compare_revisions(t, "HEAD", c->path, NULL, NULL); /* only the old version is left */
  else                                                 /* renames and copies: next to where the file came from */
    compare_revisions(t, "HEAD", c->old_path ? c->old_path : c->path, INDEX_REV, c->path);
}

/* An unstaged change: the working file next to its staged version when it has staged changes too,
 * else next to the last commit (the same then, and the gutter follows new commits). */
static void show_unstaged(App *t, const Change *c, gboolean keep)
{
  char *full = g_build_filename(t->project.scm_top, c->path, NULL);

  if (c->code == 'D') {
    next(keep);
    compare_revisions(t, INDEX_REV, c->path, NULL, NULL); /* only the staged version is left */
  } else if (c->code != 'M') {
    open_plain(t, full, keep); /* untracked, conflicted: nothing to compare with */
  } else if (has_staged(c->path) || scm.initial) {
    next(keep);
    compare_with_index(t, full);
  } else {
    next(keep);
    compare_with_head(t, full);
  }
  g_free(full);
}

/* hg / svn (no index: a staged file is the working file): next to the last commit's version. */
static void show_working(App *t, const Change *c, gboolean keep)
{
  char *full = g_build_filename(t->project.scm_top, c->path, NULL);

  if (c->code == 'D') {
    next(keep);
    compare_revisions(t, "HEAD", c->path, NULL, NULL); /* only the old version is left */
  } else if (c->code == 'M') {
    next(keep);
    compare_with_head(t, full);
  } else {
    open_plain(t, full, keep); /* new, renamed, unknown, conflicted */
  }
  g_free(full);
}

/* A file in Staged Changes or Changes: its changes side by side, in the temporary tab unless keep. */
static void show_change(gboolean staged, const Change *c, gboolean keep)
{
  if (!c || !scm.app->project.scm_top)
    return;
  if (scm_kind() != VCS_GIT)
    show_working(scm.app, c, keep);
  else if (staged)
    show_staged(scm.app, c, keep);
  else
    show_unstaged(scm.app, c, keep);
}

/* A changed file's right-click menu: a copy of its change (the lists are made again at every git
 * status), and whether it is staged. */
typedef struct {
  Change change;
  gboolean staged;
} MenuChange;

static void menu_change_free(MenuChange *m)
{
  g_free(m->change.path);
  g_free(m->change.old_path);
  g_free(m);
}

/* The file's whole path, or NULL outside a repository. */
static char *change_full_path(const Change *c)
{
  return scm.app->project.scm_top ? g_build_filename(scm.app->project.scm_top, c->path, NULL) : NULL;
}

static void menu_open_changes(gpointer data)
{
  MenuChange *m = data;

  if (!scm.app->project.scm_top)
    return;
  if (m->staged)
    show_staged(scm.app, &m->change, TRUE); /* asked from the menu: kept */
  else
    show_unstaged(scm.app, &m->change, TRUE);
}

static void menu_open_file(gpointer data)
{
  char *full = change_full_path(&((MenuChange *)data)->change);

  if (full && g_file_test(full, G_FILE_TEST_IS_REGULAR))
    open_file(scm.app, full);
  g_free(full);
}

/* clang-format off */
static void menu_stage(gpointer data) { scm_stage(((MenuChange *)data)->change.path); }
static void menu_unstage(gpointer data) { scm_unstage(&((MenuChange *)data)->change); }
static void menu_stage_hunk(gpointer data) { scm_choose_hunk(((MenuChange *)data)->change.path, FALSE); }
static void menu_unstage_hunk(gpointer data) { scm_choose_hunk(((MenuChange *)data)->change.path, TRUE); }
static void menu_discard(gpointer data) { scm_discard(&((MenuChange *)data)->change); }
static void menu_copy_relative(gpointer data) { copy_to_clipboard(((MenuChange *)data)->change.path); }
/* clang-format on */

static void menu_copy_path(gpointer data)
{
  char *full = change_full_path(&((MenuChange *)data)->change);

  copy_to_clipboard(full);
  g_free(full);
}

static void menu_reveal(gpointer data)
{
  char *full = change_full_path(&((MenuChange *)data)->change);

  if (full) {
    show_sidebar_page(scm.app, "files");
    files_reveal(scm.app, full);
  }
  g_free(full);
}

/* A right click in Staged Changes or Changes: the file's menu. */
static void on_changes_menu(GtkWidget *list, double x, double y, gpointer data G_GNUC_UNUSED)
{
  GtkWidget *hit = gtk_widget_pick(list, x, y, GTK_PICK_DEFAULT);
  TcodeScmRow *row = row_of_widget(hit);
  Change *c = row && !row->header ? row->change : NULL;
  MenuItem items[12];
  int n = 0;

  if (!c)
    return;
  MenuChange *m = g_new0(MenuChange, 1);
  m->change = (Change){ g_strdup(c->path), g_strdup(c->old_path), c->code };
  m->staged = row->staged;
  items[n++] = (MenuItem){ _("Open Changes"), menu_open_changes };
  if (c->code != 'D')
    items[n++] = (MenuItem){ _("Open File"), menu_open_file };
  items[n++] = (MenuItem){ NULL, NULL };
  if (m->staged) {
    items[n++] = (MenuItem){ _("Unstage Changes"), menu_unstage };
    if (c->code == 'M' && scm_kind() == VCS_GIT)
      items[n++] = (MenuItem){ _("Unstage Hunk…"), menu_unstage_hunk };
  } else {
    items[n++] = (MenuItem){ _("Stage Changes"), menu_stage };
    if (c->code == 'M' && scm_kind() == VCS_GIT)
      items[n++] = (MenuItem){ _("Stage Hunk…"), menu_stage_hunk };
    items[n++] = (MenuItem){ _("Discard Changes…"), menu_discard };
  }
  items[n++] = (MenuItem){ NULL, NULL };
  items[n++] = (MenuItem){ _("Copy Path"), menu_copy_path };
  items[n++] = (MenuItem){ _("Copy Relative Path"), menu_copy_relative };
  if (c->code != 'D')
    items[n++] = (MenuItem){ _("Reveal in Files"), menu_reveal };
  context_menu(list, x, y, items, n, m, (GDestroyNotify)menu_change_free);
}

/* The GtkListView widgetry (recycled row widgets) --------------------------------------------- */

typedef struct {
  GtkWidget *header_box, *chevron, *title, *header_btn;
  GtkWidget *file_box, *name, *folder, *cl_tag, *unstage_btn, *discard_btn, *stage_btn, *code;
} RowWidgets;

static void set_code_class(GtkWidget *label, char code)
{
  static const char *const classes[] = { "code-M", "code-A", "code-U", "code-D", "code-R", "code-C", "code-x" };
  char cls[8];

  for (size_t i = 0; i < G_N_ELEMENTS(classes); i++)
    gtk_widget_remove_css_class(label, classes[i]);
  g_snprintf(cls, sizeof(cls), "code-%c", code == '!' ? 'x' : code);
  gtk_widget_add_css_class(label, cls);
}

static void setup_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item, gpointer data G_GNUC_UNUSED)
{
  GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  RowWidgets *w = g_new0(RowWidgets, 1);

  /* Section header (STAGED CHANGES / CHANGES) */
  w->header_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  w->chevron = gtk_image_new_from_icon_name("tcode-chevron-down-symbolic");
  w->title = gtk_label_new(NULL);
  w->header_btn = scm_icon_button("tcode-add-symbolic", _("Stage All"));
  gtk_widget_add_css_class(w->header_box, "section");
  gtk_widget_add_css_class(w->chevron, "chevron");
  gtk_label_set_xalign(GTK_LABEL(w->title), 0);
  gtk_widget_set_hexpand(w->title, TRUE);
  g_signal_connect(w->header_btn, "clicked", G_CALLBACK(on_header_action_clicked), NULL);
  gtk_box_append(GTK_BOX(w->header_box), w->chevron);
  gtk_box_append(GTK_BOX(w->header_box), w->title);
  gtk_box_append(GTK_BOX(w->header_box), w->header_btn);
  gtk_box_append(GTK_BOX(wrap), w->header_box);

  /* File change row */
  w->file_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  w->name = gtk_label_new(NULL);
  w->folder = gtk_label_new(NULL);
  w->cl_tag = gtk_label_new(NULL);
  w->unstage_btn = scm_icon_button("tcode-remove-symbolic", _("Unstage"));
  w->discard_btn = scm_icon_button("tcode-discard-symbolic", _("Discard changes"));
  w->stage_btn = scm_icon_button("tcode-add-symbolic", _("Stage"));
  w->code = gtk_label_new(NULL);
  gtk_widget_add_css_class(w->file_box, "change-row");
  gtk_label_set_ellipsize(GTK_LABEL(w->folder), PANGO_ELLIPSIZE_START);
  gtk_widget_add_css_class(w->folder, "dim");
  gtk_widget_set_hexpand(w->folder, TRUE);
  gtk_label_set_xalign(GTK_LABEL(w->folder), 0);
  gtk_widget_add_css_class(w->cl_tag, "dim");
  gtk_widget_set_tooltip_text(w->cl_tag, _("Its Subversion changelist"));
  gtk_widget_add_css_class(w->code, "code");
  g_signal_connect(w->unstage_btn, "clicked", G_CALLBACK(on_unstage_clicked), NULL);
  g_signal_connect(w->discard_btn, "clicked", G_CALLBACK(on_discard_clicked), NULL);
  g_signal_connect(w->stage_btn, "clicked", G_CALLBACK(on_stage_clicked), NULL);
  gtk_box_append(GTK_BOX(w->file_box), w->name);
  gtk_box_append(GTK_BOX(w->file_box), w->folder);
  gtk_box_append(GTK_BOX(w->file_box), w->cl_tag);
  gtk_box_append(GTK_BOX(w->file_box), w->unstage_btn);
  gtk_box_append(GTK_BOX(w->file_box), w->discard_btn);
  gtk_box_append(GTK_BOX(w->file_box), w->stage_btn);
  gtk_box_append(GTK_BOX(w->file_box), w->code);
  gtk_box_append(GTK_BOX(wrap), w->file_box);

  g_object_set_data_full(G_OBJECT(wrap), "widgets", w, g_free);
  gtk_list_item_set_child(item, wrap);
}

static void bind_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item, gpointer data G_GNUC_UNUSED)
{
  TcodeScmRow *row = gtk_list_item_get_item(item);
  GtkWidget *wrap = gtk_list_item_get_child(item);
  RowWidgets *w = g_object_get_data(G_OBJECT(wrap), "widgets");

  g_object_set_data(G_OBJECT(wrap), "scm-row", row);
  gtk_widget_set_visible(w->header_box, row->header);
  gtk_widget_set_visible(w->file_box, !row->header);
  if (row->header) {
    gtk_image_set_from_icon_name(GTK_IMAGE(w->chevron),
                                 row->open ? "tcode-chevron-down-symbolic" : "tcode-chevron-right-symbolic");
    gtk_label_set_text(GTK_LABEL(w->title), row->title ? row->title : "");
    gtk_button_set_icon_name(GTK_BUTTON(w->header_btn), row->staged ? "tcode-remove-symbolic" : "tcode-add-symbolic");
    gtk_widget_set_tooltip_text(w->header_btn, row->staged ? _("Unstage All") : _("Stage All"));
    gtk_widget_set_tooltip_text(wrap, NULL);
    return;
  }
  const Change *c = row->change;
  char *name = g_path_get_basename(c->path), *dir = g_path_get_dirname(c->path);
  char code_text[2] = { c->code, 0 };

  gtk_label_set_text(GTK_LABEL(w->name), name);
  gtk_label_set_text(GTK_LABEL(w->folder), strcmp(dir, ".") == 0 ? "" : dir);
  gtk_label_set_text(GTK_LABEL(w->cl_tag), row->changelist ? row->changelist : "");
  gtk_widget_set_visible(w->cl_tag, row->changelist != NULL);
  gtk_widget_set_visible(w->unstage_btn, row->staged);
  gtk_widget_set_visible(w->discard_btn, !row->staged);
  gtk_widget_set_visible(w->stage_btn, !row->staged);
  gtk_label_set_text(GTK_LABEL(w->code), code_text);
  set_code_class(w->code, c->code);
  gtk_widget_set_tooltip_text(wrap, c->path);
  g_free(dir);
  g_free(name);
}

static void unbind_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item, gpointer data G_GNUC_UNUSED)
{
  GtkWidget *wrap = gtk_list_item_get_child(item);

  if (wrap)
    g_object_set_data(G_OBJECT(wrap), "scm-row", NULL);
}

static void on_row_activated(GtkListView *view G_GNUC_UNUSED, guint position, gpointer data G_GNUC_UNUSED)
{
  TcodeScmRow *row = scm.changes_model ? g_list_model_get_item(G_LIST_MODEL(scm.changes_model), position) : NULL;

  if (!row)
    return;
  if (row->header) {
    if (row->staged)
      scm.staged_open = !scm.staged_open;
    else
      scm.changes_open = !scm.changes_open;
    scm_rebuild_changes();
  } else if (row->change) {
    show_change(row->staged, row->change, FALSE);
  }
  g_object_unref(row);
}

static void on_view_keep_pressed(GtkGestureClick *gesture, int n_press, double x, double y, gpointer data G_GNUC_UNUSED)
{
  GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
  guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
  TcodeScmRow *row;

  if (!((button == GDK_BUTTON_PRIMARY && n_press == 2) || (button == GDK_BUTTON_MIDDLE && n_press == 1)))
    return;
  row = row_of_widget(gtk_widget_pick(view, x, y, GTK_PICK_DEFAULT));
  if (row && !row->header && row->change)
    show_change(row->staged, row->change, TRUE);
}

static void on_changes_view_destroyed(GtkWidget *view G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  g_clear_object(&scm.changes_model);
  scm.changes_view = NULL;
}

GtkWidget *scm_changes_view(void)
{
  GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
  GtkNoSelection *selection;
  GtkGesture *keep = gtk_gesture_click_new();

  scm.staged_open = TRUE;
  scm.changes_open = TRUE;
  scm.changes_model = g_list_store_new(TCODE_TYPE_SCM_ROW);
  selection = gtk_no_selection_new(G_LIST_MODEL(g_object_ref(scm.changes_model)));
  g_signal_connect(factory, "setup", G_CALLBACK(setup_row), NULL);
  g_signal_connect(factory, "bind", G_CALLBACK(bind_row), NULL);
  g_signal_connect(factory, "unbind", G_CALLBACK(unbind_row), NULL);
  scm.changes_view = GTK_LIST_VIEW(gtk_list_view_new(GTK_SELECTION_MODEL(selection), factory));
  gtk_list_view_set_single_click_activate(scm.changes_view, TRUE);
  g_signal_connect(scm.changes_view, "activate", G_CALLBACK(on_row_activated), NULL);
  g_signal_connect(scm.changes_view, "destroy", G_CALLBACK(on_changes_view_destroyed), NULL);
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(keep), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(keep), GTK_PHASE_CAPTURE);
  g_signal_connect(keep, "pressed", G_CALLBACK(on_view_keep_pressed), NULL);
  gtk_widget_add_controller(GTK_WIDGET(scm.changes_view), GTK_EVENT_CONTROLLER(keep));
  context_menu_attach(GTK_WIDGET(scm.changes_view), on_changes_menu, NULL);
  return GTK_WIDGET(scm.changes_view);
}
