/*
 * Projects: the folder t-code works in. Open Folder (Ctrl+Shift+O, title bar button), the recent
 * folders menu, and "Open Folder as Project" in the Files panel all switch it. Switching remembers
 * and closes the current project's tabs, shows the new folder in the Files panel, restarts the
 * shell there, and brings back that folder's tabs from last time.
 */
#include "project/project.h"

#include "application/i18n.h"
#include "application/shellenv.h"

#include "debug/debugger.h"
#include "dialogs/about.h"
#include "dialogs/keybinds.h"
#include "editor/editor.h"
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
  char *question;
  ConfirmedFunc then;
  char *arg;
} Confirm;

static gboolean saving; /* unless_unsaved() waits for its saves */

static void confirm_free(Confirm *c)
{
  g_free(c->question);
  g_free(c->arg);
  g_free(c);
}

/* Saved because the user said so: on, unless a file could not be saved (its error or conflict shows). */
static void on_saved_all(App *t, gpointer data)
{
  Confirm *c = data;

  saving = FALSE;
  if (any_unsaved(t))
    status_say(t, _("Some files could not be saved"));
  else if (!t->closing)
    c->then(t, c->arg);
  confirm_free(c);
}

/* The user answered: 0 Cancel, 1 Don't Save, 2 Save. */
static void on_confirm_answer(GObject *dialog, GAsyncResult *result, gpointer data)
{
  Confirm *c = data;
  int answer = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(dialog), result, NULL);

  if (answer == 2 && !saving) {
    saving = TRUE;
    editors_keep_deleted(c->app);
    save_all(c->app, on_saved_all, c);
    return;
  }
  if (answer == 1 && !c->app->closing) {
    recovery_forget_unsaved(c->app); /* their unsaved changes are given up on purpose */
    c->then(c->app, c->arg);
  }
  confirm_free(c);
}

static void ask(Confirm *c)
{
  GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", c->question);
  const char *buttons[] = { _("Cancel"), _("Don't Save"), _("Save"), NULL };

  gtk_alert_dialog_set_detail(dialog, _("Some files have changes that are not saved yet."));
  gtk_alert_dialog_set_buttons(dialog, buttons);
  gtk_alert_dialog_set_cancel_button(dialog, 0);
  gtk_alert_dialog_set_default_button(dialog, 2);
  gtk_alert_dialog_choose(dialog, c->app->window, NULL, on_confirm_answer, c);
  g_object_unref(dialog);
}

/* Autosave's last save is done: on, or the question when something is still not saved. */
static void on_autosaved(App *t, gpointer data)
{
  Confirm *c = data;

  saving = FALSE;
  if (any_unsaved(t) && !t->closing) {
    ask(c);
    return;
  }
  if (!t->closing)
    c->then(t, c->arg);
  confirm_free(c);
}

void unless_unsaved(App *t, const char *question, ConfirmedFunc then, const char *arg)
{
  if (saving) /* asked again meanwhile */
    return;
  if (!any_unsaved(t)) {
    then(t, arg);
    return;
  }
  Confirm *c = g_new0(Confirm, 1);
  c->app = t;
  c->question = g_strdup(question);
  c->then = then;
  c->arg = g_strdup(arg);
  if (t->settings.autosave && !t->project.files_only) { /* as it would have saved in a moment */
    saving = TRUE;
    save_all(t, on_autosaved, c);
  } else {
    ask(c);
  }
}

/* The answer about the running programs: 1 ends them. */
static void on_running_answer(GObject *dialog, GAsyncResult *result, gpointer data)
{
  Confirm *c = data;

  if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(dialog), result, NULL) == 1 && !c->app->closing)
    unless_unsaved(c->app, c->question, c->then, c->arg);
  confirm_free(c);
}

void before_leaving(App *t, const char *question, const char *button, ConfirmedFunc then, const char *arg)
{
  char *running = shells_running(t);

  if (!running) {
    unless_unsaved(t, question, then, arg);
    return;
  }
  GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", question);
  const char *buttons[] = { _("Cancel"), button, NULL };
  char *detail = g_strdup_printf(_("Still running in the terminal, and will be ended: %s"), running);
  Confirm *c = g_new0(Confirm, 1);
  c->app = t;
  c->question = g_strdup(question);
  c->then = then;
  c->arg = g_strdup(arg);
  gtk_alert_dialog_set_detail(dialog, detail);
  gtk_alert_dialog_set_buttons(dialog, buttons);
  gtk_alert_dialog_set_cancel_button(dialog, 0);
  gtk_alert_dialog_set_default_button(dialog, 0); /* Enter by habit ends nothing */
  gtk_alert_dialog_choose(dialog, t->window, NULL, on_running_answer, c);
  g_object_unref(dialog);
  g_free(detail);
  g_free(running);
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
  title_bar_show_project(t, name);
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
    g_menu_append(t->recent_menu, _("No recent folders"), "win.none");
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
#ifdef G_OS_WIN32
  win32_watch_project(root);
#endif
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
  open_recovered(t);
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
  before_leaving(t, _("Open another folder?"), _("Open"), switch_project, own);
  g_free(own);
#else
  before_leaving(t, _("Open another folder?"), _("Open"), switch_project, root);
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

  gtk_file_dialog_set_title(dialog, _("Open Folder"));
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
