/*
 * The GTK application (see application.h): which window opens, and quitting cleanly on SIGTERM /
 * SIGINT.
 */
#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
#include "application/application.h"

#include "application/i18n.h"
#include "application/identity.h"
#include "application/log.h"
#include "application/shellenv.h"
#include "debug/debugger.h"
#include "dialogs/welcome.h"
#include "editor/editor.h"
#include "editor/preview/preview.h"
#include "editor/recovery.h"
#include "files/files.h"
#include "git/compare.h"
#include "ipc/socket.h"
#include "lsp/client/client.h"
#include "plugins/plugins.h"
#include "project/session.h"
#include "update/update.h"
#include "window/splash.h"
#include "window/terminal.h"
#include "window/theme.h"
#include "window/window.h"

#ifdef G_OS_UNIX
#include <glib-unix.h>
#endif
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <glib/gstdio.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* TRUE when another t-code window is already running (has a live socket in XDG_RUNTIME_DIR). */
static gboolean already_running(void)
{
  GDir *dir = g_dir_open(g_get_user_runtime_dir(), 0, NULL);
  const char *name;
  gboolean found = FALSE;

  while (dir && !found && (name = g_dir_read_name(dir))) {
    int pid = 0, end = 0; /* the whole name: plugins keep files named after the socket, which stay */
    if (sscanf(name, TCODE_NAME "-%d.sock%n", &pid, &end) != 1 || end == 0 || name[end] || pid <= 0 || pid == getpid())
      continue;
#ifdef G_OS_WIN32
    /* %TEMP% outlives a session, and Windows soon gives a gone t-code's pid to another program: the
     * process has to be a t-code, and a socket left by one that was killed goes. */
    Win32Proc proc = { 0 };
    gboolean ours = win32_proc_read(pid, &proc) && g_strcmp0(proc.name, TCODE_NAME) == 0;
    g_free(proc.name);
    if (!ours) {
      char *path = g_build_filename(g_get_user_runtime_dir(), name, NULL);
      g_unlink(path);
      g_free(path);
    }
    found = ours;
#else
    found = kill(pid, 0) == 0;
#endif
  }
  if (dir)
    g_dir_close(dir);
  return found;
}

/* Started with no folder from the home directory (the app menu does that): reopen the last project
 * instead. Started elsewhere (t-code in a terminal), the current directory is meant. */
static void reopen_last_project(App *t)
{
  char **recent;

  if (!t->settings.reopen_last) /* turned off in Settings */
    return;
  if (strcmp(t->project.root, g_get_home_dir()) != 0) /* started in a folder: that one is meant */
    return;
  recent = session_recent();
  if (recent && recent[0] && g_file_test(recent[0], G_FILE_TEST_IS_DIR)) /* still there */
    g_set_str(&t->project.root, recent[0]);
  g_strfreev(recent);
}

/* The welcome window picked a folder: the main window opens on it, with its tabs from last time. */
static void on_welcome_chosen(const char *folder, gpointer data)
{
  App *t = data;

  g_set_str(&t->project.root, folder);
  build_window(t, GTK_APPLICATION(g_application_get_default()));
  session_restore_tabs(t);
  open_recovered(t);
}

/* "activate": started without folder/file arguments. Close Project's --welcome asks for a folder in
 * the welcome window; so do --new-window and a start from the app menu while another window is open: the last project is probably open over there, and two editors on one file
 * overwrite each other. Otherwise the current folder, or the last project (see above), comes back
 * with its tabs; with neither (the first start), the welcome window asks too. */
#define TRIM_LATER_SECONDS 5 /* files load and color themselves in the background meanwhile */

static guint trim_id;

static gboolean trim_now(gpointer data G_GNUC_UNUSED)
{
  trim_id = 0;
#ifdef __GLIBC__
  malloc_trim(0);
#endif
  return G_SOURCE_REMOVE;
}

void application_trim_later(void)
{
  g_clear_handle_id(&trim_id, g_source_remove);
  trim_id = g_timeout_add_seconds(TRIM_LATER_SECONDS, trim_now, NULL);
}

static void on_activate(GApplication *app, App *t)
{
  if (cli_new_window()) /* a dock's: the folder it starts t-code in says nothing */
    g_set_str(&t->project.root, g_get_home_dir());
  gboolean second = cli_welcome() || (strcmp(t->project.root, g_get_home_dir()) == 0 && already_running());

  if (!second)
    reopen_last_project(t);
  if (second || strcmp(t->project.root, g_get_home_dir()) == 0) { /* no folder to open */
    char **recent = session_recent();
    load_theme(t);
    show_welcome(GTK_APPLICATION(app), (const char *const *)recent, on_welcome_chosen, t);
    g_strfreev(recent);
    return;
  }
  build_window(t, GTK_APPLICATION(app));
  session_restore_tabs(t);
  open_recovered(t);
}

/* t-code [dir] [file...]: a directory becomes the project root, files open as tabs.
 * With no files, the tabs from the last session in that directory come back. */
static void on_open(GApplication *app, GFile **files, int n, const char *hint G_GNUC_UNUSED, App *t)
{
  gboolean any_file = FALSE, any_folder = FALSE;

  for (int i = 0; i < n; i++)
    if (g_file_query_file_type(files[i], G_FILE_QUERY_INFO_NONE, NULL) == G_FILE_TYPE_DIRECTORY) {
      g_free(t->project.root);
      t->project.root = g_file_get_path(files[i]);
      any_folder = TRUE;
    }
  /* Files alone (a terminal, a file manager): they open on their own, in a small window without the
   * side panels, the way a terminal editor would; their folder is still the language servers' and the
   * shell's. With --project that folder is the project. */
  GFile *parent = !any_folder && n > 0 ? g_file_get_parent(files[0]) : NULL;
  if (parent && g_file_is_native(parent)) { /* a URI without a local path leaves the current folder */
    g_free(t->project.root);
    t->project.root = g_file_get_path(parent);
    t->project.files_only = !cli_project();
  }
  g_clear_object(&parent);
  build_window(t, GTK_APPLICATION(app));
  for (int i = 0; i < n; i++)
    if (g_file_query_file_type(files[i], G_FILE_QUERY_INFO_NONE, NULL) != G_FILE_TYPE_DIRECTORY) {
      char *path = g_file_get_path(files[i]);
      if (!path) {
        char *uri = g_file_get_uri(files[i]);
        g_warning("not a local file: %s", uri);
        g_free(uri);
        continue;
      }
      if (cli_preview() && has_preview(path)) /* t-code README.md --preview */
        open_preview_in_new_tab(t, path);
      else
        open_file(t, path);
      g_free(path);
      any_file = TRUE;
    }
  if (!any_file)
    session_restore_tabs(t);
  open_recovered(t);
}

/* A widget's place for the log: its type, name and CSS classes, then its parents'. */
static char *widget_place(GtkWidget *widget)
{
  GString *place = g_string_new(NULL);

  for (int depth = 0; widget && depth < 6; widget = gtk_widget_get_parent(widget), depth++) {
    const char *type = G_OBJECT_TYPE_NAME(widget), *name = gtk_widget_get_name(widget);
    char **classes = gtk_widget_get_css_classes(widget);
    g_string_append_printf(place, "%s%s", depth ? " < " : "", type);
    if (name && strcmp(name, type) != 0)
      g_string_append_printf(place, "#%s", name);
    for (int i = 0; classes && classes[i]; i++)
      g_string_append_printf(place, ".%s", classes[i]);
    g_strfreev(classes);
  }
  return g_string_free(place, FALSE);
}

static void log_popovers_in(GtkWidget *widget, int *count)
{
  if (GTK_IS_POPOVER(widget) && gtk_widget_get_visible(widget)) {
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(widget));
    char *place = widget_place(gtk_widget_get_parent(widget));
    g_message("  %s%s, %s, its surface %s, on %s", G_OBJECT_TYPE_NAME(widget),
              gtk_popover_get_autohide(GTK_POPOVER(widget)) ? " (grabbing)" : "",
              gtk_widget_get_mapped(widget) ? "mapped" : "not mapped",
              surface && gdk_surface_get_mapped(surface) ? "shown" : "not shown", place);
    g_free(place);
    (*count)++;
  }
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    log_popovers_in(child, count);
}

/* GDK or GTK warned about a popup or a grab (a window that then took no clicks came after "Tried
 * to map a grabbing popup with a non-top most parent"): the log gets the popovers open then. */
static void on_log_warning(const char *domain, const char *message)
{
  if ((g_strcmp0(domain, "Gdk") != 0 && g_strcmp0(domain, "Gtk") != 0) ||
      (!strstr(message, "popup") && !strstr(message, "grab")) || !g_main_context_is_owner(g_main_context_default()))
    return;
  GList *windows = gtk_window_list_toplevels();
  int count = 0;

  g_message("The popovers open at this warning:");
  for (GList *l = windows; l; l = l->next)
    log_popovers_in(l->data, &count);
  if (!count)
    g_message("  none");
  g_list_free(windows);
}

/* After cli.c's handle-local-options, which ends the emission for --version and --send: t-code
 * really starts, so the log file gets this run's line (before GTK opens the display, whose failure
 * is worth logging too). */
static int start_log(void)
{
  log_start(NULL);
  log_capture_stderr(); /* a terminal t-code was started from stays clean */
  log_set_hook(on_log_warning);
  return -1; /* go on */
}

/* Then the start-up screen (window/splash.h), with the settings' colors and corners. */
static int show_splash(GApplication *app G_GNUC_UNUSED, GVariantDict *options G_GNUC_UNUSED, App *t)
{
  splash_start(t);
  return -1; /* go on */
}

/* The login shell's environment came, or did not (see shellenv.h): the language servers it makes
 * findable start for the open tabs ("No LSP" goes), and the project's plugins, which waited for it,
 * start. Before the window is built nothing needs doing: it starts them itself. */
static void on_shell_env(gboolean changed, gpointer data)
{
  App *t = data;

  if (!t->window || t->closing)
    return;
  if (changed)
    lsp_open_installed(t);
  plugins_start_project(t);
}

/* "startup": this process really is t-code. Inside Flatpak and Snap the user's shell is not the
 * one their programs run with, and its folders are not there. On Windows programs get their PATH
 * from the system, not from a login shell: a $SHELL there is Git Bash's or MSYS2's, whose PATH is
 * written the Unix way. */
static void on_startup(GApplication *app G_GNUC_UNUSED, App *t)
{
  splash_gtk_up(t);
#ifdef G_OS_WIN32
  (void)t;
  (void)on_shell_env;
  win32_gtk_env_restore(); /* GTK has read them (main.c): not for the programs t-code starts */
#else
  const char *shell = g_getenv("SHELL");

  if (shell && *shell && !g_getenv("FLATPAK_ID") && !g_getenv("SNAP"))
    shell_env_load(shell, 5000, on_shell_env, t);
#endif
}

/* "shutdown": the window is gone. The sockets' files and the old file versions are removed, and the
 * language servers stop. */
static void on_shutdown(GApplication *app G_GNUC_UNUSED, App *t)
{
  t->closing = TRUE;
  splash_close(); /* there when t-code ends without having shown a window */
  debug_end(t);
  stop_socket(t);
  files_stop(t);
  lsp_stop(t);
  remove_temp_dir(t);
  plugins_stop(t);
  g_clear_pointer(&t->plugin_diagnostics, g_hash_table_unref);
}

/* The signals t-code ends on: none on Windows. */
#ifdef G_OS_UNIX
static gboolean ending; /* the plugins' programs end, the window is hidden but still there */

static void quit_now(App *t)
{
  if (ending) {
    ending = FALSE;
    if (t->editors.second)
      gtk_window_destroy(t->editors.second);
    gtk_window_destroy(t->window);
  }
  g_application_quit(g_application_get_default());
}

static void on_signal_saved(App *t, gpointer data G_GNUC_UNUSED)
{
  if (ending) /* else a second signal came meanwhile */
    end_programs(t, quit_now);
}

/* SIGTERM / SIGINT: save the session and quit normally, so the socket file is removed. The window
 * goes like on a normal close: the plugins' programs in terminal tabs end first, its tabs stop their
 * editors, the terminals hang up on theirs. A second signal while they end quits at once. */
static gboolean on_signal(gpointer data)
{
  App *t = data;

  if (t->window && !t->closing) {
    session_save(t);
    t->closing = TRUE;
    ending = TRUE;
    recovery_save_all(t); /* first: nothing typed is lost, whatever happens to the saves */
    if (t->settings.autosave && !t->project.files_only)
      save_all(t, on_signal_saved, NULL);
    else
      end_programs(t, quit_now);
    return G_SOURCE_REMOVE;
  }
  t->closing = TRUE; /* closing: the window is gone already, unless its programs are still ending */
  quit_now(t);
  return G_SOURCE_REMOVE;
}
#endif

#ifdef G_OS_WIN32
/* "query-end": Windows asks before it logs off or shuts down, then ends t-code without a word. The session
 * and what is typed but not saved are written now, the next start offers them. Nothing closes: the user may
 * still stay logged in. */
static void on_query_end(GtkApplication *app G_GNUC_UNUSED, App *t)
{
  if (!t->window || t->closing)
    return;
  session_save(t);
  recovery_save_all(t);
}
#endif

/* Another t-code with option, from the home directory. */
static void start_another(char *option)
{
  char *exe = g_file_read_link("/proc/self/exe", NULL);
  char *argv[] = { exe, option, NULL };
  GError *error = NULL;

  if (!exe || !g_spawn_async(g_get_home_dir(), argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &error))
    g_warning("cannot open a new window: %s", error ? error->message : "no /proc/self/exe");
  g_clear_error(&error);
  g_free(exe);
}

void application_new_window(void)
{
  start_another("--new-window");
}

void application_show_welcome(void)
{
  start_another("--welcome");
}

/* app.new-window, on the session bus: the docks (GNOME's, Dash to Dock) open a new window on a
 * middle click only when the running app exports it. */
static void on_new_window_action(GSimpleAction *action G_GNUC_UNUSED, GVariant *param G_GNUC_UNUSED,
                                 gpointer data G_GNUC_UNUSED)
{
  application_new_window();
}

/* What is left of the App once the window and the services are gone. */
static void app_free(App *t)
{
  g_clear_object(&t->service);
  plugins_stop(t);
  g_clear_pointer(&t->plugin_diagnostics, g_hash_table_unref);
  g_free(t->paths.socket);
  g_free(t->paths.tcp);
  g_free(t->paths.tcp_key);
  g_free(t->paths.styles);
  g_free(t->paths.icons);
  g_free(t->paths.temp);
  g_free(t->debug.disassembly);
  g_free(t->project.repo_top);
  g_free(t->project.scm_top);
  g_free(t->project.root);
  g_free(t->settings.font);
  g_free(t->settings.files_font);
  g_free(t->settings.ui_font);
  g_free(t->settings.language);
  g_free(t->settings.clangd.extra);
  g_free(t->settings.color_theme);
  g_strfreev(t->settings.divider_colors);
}

/* Everything happens inside g_application_run(): it parses the command line, calls on_activate or
 * on_open, runs the main loop until the window closes, then calls on_shutdown. */
int application_run(int argc, char **argv)
{
  static const GActionEntry actions[] = { { .name = "new-window", .activate = on_new_window_action } };
  App t = { .project.root = g_get_current_dir(),
            .settings.font_scale = 1.0,
            .settings.preview_scale = 1.0,
            .settings.html_preview_scale = 1.0 };
  GtkApplication *app = gtk_application_new(TCODE_APP_ID, G_APPLICATION_HANDLES_OPEN | G_APPLICATION_NON_UNIQUE);
  int status;

#ifdef G_OS_WIN32
  /* started from the Start menu or Explorer, in System32 or its own folder: no folder was meant, as when
   * the app menu starts it in the home directory (the welcome window, or the last project) */
  if (win32_start_folder(t.project.root))
    g_set_str(&t.project.root, g_get_home_dir());
#endif
  cli_add_options(G_APPLICATION(app));
  g_signal_connect(app, "handle-local-options", G_CALLBACK(start_log), NULL);
  g_signal_connect(app, "handle-local-options", G_CALLBACK(show_splash), &t);
  g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
  session_load_settings(&t);
  /* before any text is shown; English unless a language (or the system's) was picked */
  i18n_init(!t.settings.language ? "en" : strcmp(t.settings.language, "system") == 0 ? NULL : t.settings.language);
  g_signal_connect(app, "startup", G_CALLBACK(on_startup), &t);
  g_signal_connect(app, "activate", G_CALLBACK(on_activate), &t);
  g_signal_connect(app, "open", G_CALLBACK(on_open), &t);
  g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), &t);
#ifdef G_OS_UNIX
  g_unix_signal_add(SIGTERM, on_signal, &t);
  g_unix_signal_add(SIGINT, on_signal, &t);
#endif
#ifdef G_OS_WIN32
  g_signal_connect(app, "query-end", G_CALLBACK(on_query_end), &t);
#endif
  char **spelled = cli_spelled(argc, argv);
  status = g_application_run(G_APPLICATION(app), argc, spelled);
  g_strfreev(spelled);
  g_object_unref(app);
  app_free(&t);
  log_stop();
  updates_restart_if_asked(); /* the update window's Restart: the new version takes over */
  return status;
}
