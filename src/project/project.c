/*
 * Projects: the folder t-code works in. Open Folder (Ctrl+Shift+O, title bar button), the recent
 * folders menu, and "Open Folder as Project" in the Files panel all switch it. Switching remembers
 * and closes the current project's tabs, shows the new folder in the Files panel, restarts the
 * shell there, and brings back that folder's tabs from last time.
 */
#include "project/project.h"

#include "application/shellenv.h"

#include "debug/debugger.h"
#include "dialogs/about.h"
#include "dialogs/keybinds.h"
#include "editor/recovery.h"
#include "editor/tabs.h"
#include "files/files.h"
#include "git/gitstatus.h"
#include "git/scm/scm.h"
#include "ipc/socket.h"
#include "lsp/client/client.h"
#include "lsp/symbols/hierarchy.h"
#include "lsp/symbols/navigate.h"
#include "lsp/symbols/outline.h"
#include "plugins/plugins.h"
#include "project/session.h"
#include "project/trust.h"
#include "search/search.h"
#include "testing/testing.h"
#include "window/docks/docks.h"
#include "window/statusbar.h"
#include "window/terminal.h"
#include "window/window.h"

#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <string.h>

/* Unsaved changes ---------------------------------------------------------------------------- */

typedef struct {
  App *app;
  ConfirmedFunc then;
  char *arg;
} Confirm;

/* The user answered unless_unsaved()'s question. */
static void on_confirm_answer(GObject *dialog, GAsyncResult *result, gpointer data)
{
  Confirm *c = data;

  if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(dialog), result, NULL) == 1) {
    recovery_forget_unsaved(c->app); /* their unsaved changes are given up on purpose */
    c->then(c->app, c->arg);
  }
  g_free(c->arg);
  g_free(c);
}

/* Asks before throwing away unsaved changes; runs then(t, arg) on "yes", or right away when
 * nothing is unsaved. */
void unless_unsaved(App *t, const char *question, const char *button, ConfirmedFunc then, const char *arg)
{
  if (!any_unsaved(t)) {
    then(t, arg);
    return;
  }

  GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", question);
  const char *buttons[] = { "Cancel", button, NULL };
  Confirm *c = g_new0(Confirm, 1);

  c->app = t;
  c->then = then;
  c->arg = g_strdup(arg);
  gtk_alert_dialog_set_detail(dialog, "Some files have changes that are not saved yet.");
  gtk_alert_dialog_set_buttons(dialog, buttons);
  gtk_alert_dialog_set_cancel_button(dialog, 0);
  gtk_alert_dialog_set_default_button(dialog, 1);
  gtk_alert_dialog_choose(dialog, t->window, NULL, on_confirm_answer, c);
  g_object_unref(dialog);
}

/* Switching ---------------------------------------------------------------------------------- */

/* The folder's name. */
void update_title(App *t)
{
  Tab *tab = t->project.files_only ? current_tab(t) : NULL; /* files alone: the current file's name */
  char *name = !tab        ? g_path_get_basename(t->project.root)
               : tab->path ? g_path_get_basename(tab->path)
                           : g_strdup(gtk_label_get_text(tab->label)); /* not saved yet */

  gtk_window_set_title(t->window, name);
  g_free(name);
}

/* path with the home folder written as "~", for the recent folders menu. */
static char *home_relative(const char *path)
{
  const char *home = g_get_home_dir();
  size_t n = strlen(home);

  if (strncmp(path, home, n) == 0 && (path[n] == '/' || path[n] == '\0'))
    return g_strconcat("~", path + n, NULL);
  return g_strdup(path);
}

void rebuild_recent_menu(App *t)
{
  char **recent = session_recent();
  int shown = 0;

  g_menu_remove_all(t->recent_menu);
  for (int i = 0; recent && recent[i]; i++) {
    if (strcmp(recent[i], t->project.root) == 0 || !g_file_test(recent[i], G_FILE_TEST_IS_DIR))
      continue;
    char *label = home_relative(recent[i]);
    GMenuItem *item = g_menu_item_new(label, NULL);
    g_menu_item_set_action_and_target_value(item, "win.open-recent", g_variant_new_string(recent[i]));
    g_menu_append_item(t->recent_menu, item);
    g_object_unref(item);
    g_free(label);
    shown++;
  }
  if (!shown)
    g_menu_append(t->recent_menu, "No recent folders", "win.none");
  g_strfreev(recent);
}

/* Switches to root: the current tabs are saved and closed, the Files panel shows root, the shell
 * restarts there, the panels empty, and root's tabs from last time come back. */
static void switch_project(App *t, const char *root)
{
  if (strcmp(root, t->project.root) == 0)
    return;
  session_save(t);
  debug_end(t); /* the program is the old project's */
  plugins_stop_project(t);
  close_all_tabs(t);
  join_groups(t);
  lsp_stop(t); /* stop every server for the old project before loading the new one */
#ifdef __GLIBC__
  malloc_trim(0); /* the old project's tabs are gone: give their memory back */
#endif

  g_set_str(&t->project.root, root);
  if (t->project.files_only) { /* files alone became a project: its panels come out */
    t->project.files_only = FALSE;
    set_pane_visible(t, t->layout.left, side_has_pages(t, 0));
    set_pane_visible(t, t->layout.bottom, side_has_pages(t, 1));
    update_close_project(t);
  }
  g_message("Switched to the project %s", root); /* for the log: what came before a warning */
  restart_shell_pane(t); /* before session_load_project opens the terminals the new project kept */
  session_load_project(t);
  update_title(t);
  session_add_recent(t);
  rebuild_recent_menu(t);
  scm_reset();
  search_reset();
  outline_reset(t);
  hierarchy_reset();
  navigate_reset();
  trust_reset(t); /* before the tabs start the new project's servers */
  testing_reset(t);
  watch_git(t); /* t->project.repo_top for the Files panel's git colors */
  files_set_root(t);

  session_restore_tabs(t);
  outline_show_tab(t);
  update_editor_area(t);
  g_clear_handle_id(&t->status.say_id, g_source_remove);
  update_status(t);
  if (!current_tab(t))
    files_focus(t);
  socket_project_changed(t);
  if (!shell_env_loading()) /* else once the login shell's environment is there */
    plugins_start_project(t);
}

void open_project(App *t, const char *root)
{
#ifdef G_OS_WIN32
  /* "C:\\dir" (a plugin's, --send's) and an 8.3 name are the project "C:/dir", as in build_window */
  char *own = win32_long_path(root);
  unless_unsaved(t, "Open another folder?", "Open", switch_project, own);
  g_free(own);
#else
  unless_unsaved(t, "Open another folder?", "Open", switch_project, root);
#endif
}

/* Choosing a folder -------------------------------------------------------------------------- */

static void on_folder_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
  GFile *folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), result, NULL);

  if (!folder)
    return;
  char *path = g_file_get_path(folder);
  if (path)
    open_project(data, path);
  g_free(path);
  g_object_unref(folder);
}

void choose_folder(App *t)
{
  GtkFileDialog *dialog = gtk_file_dialog_new();
  GFile *start = g_file_new_for_path(t->project.root);

  gtk_file_dialog_set_title(dialog, "Open Folder");
  gtk_file_dialog_set_initial_folder(dialog, start);
  gtk_file_dialog_select_folder(dialog, t->window, NULL, on_folder_chosen, t);
  g_object_unref(start);
  g_object_unref(dialog);
}

/* The window actions, for the title bar's buttons and menus. */
static void on_open_folder_action(GSimpleAction *action G_GNUC_UNUSED, GVariant *param G_GNUC_UNUSED, gpointer t)
{
  choose_folder(t);
}

static void on_keybinds_action(GSimpleAction *action G_GNUC_UNUSED, GVariant *param G_GNUC_UNUSED, gpointer t)
{
  show_keybinds(t);
}

static void on_about_action(GSimpleAction *action G_GNUC_UNUSED, GVariant *param G_GNUC_UNUSED, gpointer t)
{
  show_about(t);
}

typedef struct {
  App *t;
  GtkWindow *window; /* a reference: the window may close before the idle runs */
  char *root;
} RecentOpen;

static gboolean open_recent_later(gpointer data)
{
  RecentOpen *open = data;

  if (!gtk_widget_in_destruction(GTK_WIDGET(open->window)) && gtk_widget_get_visible(GTK_WIDGET(open->window)))
    open_project(open->t, open->root);
  g_object_unref(open->window);
  g_free(open->root);
  g_free(open);
  return G_SOURCE_REMOVE;
}

/* A Recent Folders item: the switch (closing every tab, stopping the servers, rebuilding the menu
 * this item sits in) runs from an idle, outside the click that chose it. */
static void on_open_recent_action(GSimpleAction *action G_GNUC_UNUSED, GVariant *param, gpointer data)
{
  App *t = data;
  RecentOpen *open = g_new(RecentOpen, 1);

  open->t = t;
  open->window = g_object_ref(t->window);
  open->root = g_variant_dup_string(param, NULL);
  g_idle_add(open_recent_later, open);
}

/* win.open-folder, win.open-recent, win.keybinds and win.about, used by the title bar buttons and menus; and the recent menu. */
void add_project_actions(App *t)
{
  static const GActionEntry actions[] = {
    { .name = "open-folder", .activate = on_open_folder_action },
    { .name = "keybinds", .activate = on_keybinds_action },
    { .name = "about", .activate = on_about_action },
    { .name = "open-recent", .activate = on_open_recent_action, .parameter_type = "s" },
  };

  g_action_map_add_action_entries(G_ACTION_MAP(t->window), actions, G_N_ELEMENTS(actions), t);
  t->recent_menu = g_menu_new();
}
