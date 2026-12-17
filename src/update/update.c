/*
 * The new-release check: a few seconds after the window shows (and by "Check for Updates Now"),
 * the latest release's tag on GitHub goes against t-code's own version. A newer one opens a small
 * window ("t-code 0.4 is out"). What it offers depends on how t-code was installed (install.h):
 *
 *   - a repository (Copr, a PPA, the Snap Store, Flatpak): which package manager brings it. Copr, an apt
 *     repository and the Snap Store are asked which version they have first (install_source_version):
 *     until they have the new one the window stays away ("Check for Updates Now" says it is on its way);
 *     with no answer it shows as for the others;
 *   - an AppImage or a release package: Install — SHA256SUMS and SHA256SUMS.sig are fetched, the signature
 *     checked against RELEASE_PUBLIC_KEY, the file downloaded into ~/.cache/t-code/updates/, its sha256
 *     checked, then the AppImage replaced or the package installed through pkexec; Restart starts the new
 *     version when this one has closed (updates_restart_if_asked);
 *   - anything else, or no signature on the release yet: the release page in the browser.
 *
 * Requests go out through curl (else wget) in a GSubprocess, so no HTTP library shows up as a
 * dependency; and both answer empty when offline, in which case nothing is asked. GitHub's
 * "latest release" API only ever returns a stable release — never a draft or pre-release — so a
 * v0.4-rc1 that is out never asks.
 */
#define _DEFAULT_SOURCE /* execv, chdir */

#include "update/update.h"

#include "application/identity.h"
#include "editor/tabs.h"
#include "update/install.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <unistd.h>

#ifndef TCODE_VERSION /* set by the Makefile */
#define TCODE_VERSION "unknown"
#endif

#define RELEASES_URL "https://api.github.com/repos/suacayipkisi/t-code/releases/latest"
#define RELEASES_PAGE "https://github.com/suacayipkisi/t-code/releases" /* a release's page starts so */
#define DOWNLOADS RELEASES_PAGE "/download/" /* and its files so: nothing else is downloaded */
#define API_HEADER "Accept: application/vnd.github+json"
#define GIVE_UP_SECONDS "8"   /* a curl/wget stuck that long ends the check */
#define STALL_SECONDS "60"    /* a download that gets nothing for that long ends */
#define START_DELAY_SECONDS 4 /* nothing asks before the window has come up */
#define VERSION_ROUNDS 8      /* versions do not carry more numbers than that */
#define PROGRESS_MS 200       /* how often the download's bar moves */
#define OUTPUT_LINES 6        /* a failed install shows its last lines */

/* A file of the release: its name, where it downloads from, how big it is. */
typedef struct {
  char *name;
  char *url;
  gint64 size;
} Asset;

/* One check's parts: asked for, filled in by the program's answer, shown, then (when asked to) the
 * download and install. Reference-counted (g_rc_box): the window and each running step hold one. */
typedef struct {
  App *app;
  gboolean silent;   /* "Check for Updates Now" says out loud when there is nothing newer */
  char *latest;      /* the release's tag, without its leading v */
  char *url;         /* the release's page */
  GPtrArray *assets; /* Asset: the release's files */
  Install *install;  /* how t-code was installed, once the newer release asked */
  const Asset *file; /* the file install takes, when it can update itself */
  int in_source;     /* the repository has the release: 1, does not yet: 0, did not say: -1 */

  GtkWidget *window; /* NULL once closed: steps still running stop touching it */
  GtkWidget *body, *progress, *output, *later, *open, *action;
  GCancellable *cancel;
  GSubprocess *running;  /* a download that Cancel ends */
  guint poll;            /* the download's bar */
  char *sums;            /* SHA256SUMS, once fetched (its signature then) */
  char *part, *download; /* the download while it comes, and once it came */
  char *hex;             /* the file's sha256, from the signed SHA256SUMS */
  GPtrArray *steps;      /* the install's commands */
  guint step;
} Check;

static void asset_free(gpointer data)
{
  Asset *asset = data;

  g_free(asset->name);
  g_free(asset->url);
  g_free(asset);
}

static void check_clear(gpointer data)
{
  Check *check = data;

  g_free(check->latest);
  g_free(check->url);
  if (check->assets)
    g_ptr_array_unref(check->assets);
  install_free(check->install);
  g_clear_object(&check->cancel);
  g_clear_object(&check->running);
  g_free(check->sums);
  g_free(check->part);
  g_free(check->download);
  g_free(check->hex);
  if (check->steps)
    g_ptr_array_unref(check->steps);
}

static Check *check_new(App *t, gboolean silent)
{
  Check *check = g_rc_box_new0(Check);

  check->app = t;
  check->silent = silent;
  check->in_source = -1;
  check->cancel = g_cancellable_new();
  return check;
}

static Check *check_ref(Check *check)
{
  return g_rc_box_acquire(check);
}

static void check_unref(Check *check)
{
  g_rc_box_release_full(check, check_clear);
}

/* Versions ---------------------------------------------------------------------------------- */

/* The next number of a dotted version: "0.3.0", "v0.4", "0.4.1-rc2" (a pre-release counts only by
 * its own numbers). next ends on the rest's first dot or the string's end. */
static long next_number(const char *s, char **next)
{
  char *end;
  long number = strtol(s, &end, 10);

  if (*end) { /* nothing came out ("rc…"), or more of the version follows: to the next dot or the end */
    const char *dot = strchr(end, '.');
    *next = (char *)(dot ? dot + 1 : end + strlen(end));
  } else
    *next = end;
  return number;
}

/* TRUE when theirs is a version above ours ("0.4" above "0.3.0"): number by number, and nothing
 * else — 0.3.0-rc2 sits with 0.3.0. */
gboolean newer_version(const char *ours, const char *theirs)
{
  char *a, *b;

  if (*ours == 'v')
    ours++;
  if (*theirs == 'v')
    theirs++;
  for (int round = 0; round < VERSION_ROUNDS; round++) {
    long ours_number = next_number(ours, &a), theirs_number = next_number(theirs, &b);

    if (ours_number != theirs_number)
      return theirs_number > ours_number;
    if (!*a && !*b)
      break;
    ours = a;
    theirs = b;
  }
  return FALSE;
}

char *update_check_message(const char *ours, const char *latest)
{
  if (!latest)
    return g_strdup("Could not check for updates: no answer from GitHub (offline?).");
  if (newer_version(ours, latest))
    return NULL; /* the update window says it */
  if (newer_version(latest, ours))
    return g_strdup_printf("You have t-code %s, newer than the latest release (%s).", ours,
                           *latest == 'v' ? latest + 1 : latest);
  return g_strdup_printf("You have the latest release, t-code %s.", ours);
}

/* The window -------------------------------------------------------------------------------- */

/* "Check for Updates Now" with nothing newer: what it found, over the window. */
static void show_message(App *t, const char *message)
{
  GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", message);

  gtk_alert_dialog_set_buttons(dialog, (const char *const[]){ "OK", NULL });
  gtk_alert_dialog_show(dialog, t->window);
  g_object_unref(dialog);
}

/* The update window while it waits (at most one exists). */
static GtkWidget *update_window;

/* Restart: what starts when t-code has closed, and in which folder (its project comes back). */
static char *restart_exe, *restart_folder;
static GStrv restart_files; /* files alone (App.project.files_only): they open again, not their folder */

/* The window goes: a download stops, an install through pkexec goes on (ending it halfway would be worse);
 * the steps still running see check->window NULL and touch nothing. */
static void on_update_close(GtkWindow *window G_GNUC_UNUSED, gpointer data)
{
  Check *check = data;

  check->window = NULL;
  g_cancellable_cancel(check->cancel);
  if (check->poll) {
    g_source_remove(check->poll);
    check->poll = 0;
  }
  if (check->running)
    g_subprocess_force_exit(check->running);
  check_unref(check);
}

static void on_uri_launched(GObject *source, GAsyncResult *result, gpointer user_data)
{
  GtkUriLauncher *launcher = GTK_URI_LAUNCHER(source);
  char *url = user_data;
  GError *error = NULL;

  if (!gtk_uri_launcher_launch_finish(launcher, result, &error)) {
    if (url && *url)
      g_app_info_launch_default_for_uri(url, NULL, NULL);
    g_clear_error(&error);
  }
  g_free(url);
}

/* "Open the Release": the system's URI handler takes over (the browser), then the window goes. */
static void on_open_release(GtkButton *button, gpointer data G_GNUC_UNUSED)
{
  const char *url = g_object_get_data(G_OBJECT(button), "release-url");
  GtkWindow *dialog = GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button)));
  GtkWindow *parent = gtk_window_get_transient_for(dialog);

  if (url && *url) {
    GtkUriLauncher *launcher = gtk_uri_launcher_new(url);
    gtk_uri_launcher_launch(launcher, parent, NULL, on_uri_launched, g_strdup(url));
    g_object_unref(launcher);
  }
  gtk_window_destroy(dialog);
}

static void on_later(GtkButton *button, gpointer data G_GNUC_UNUSED)
{
  gtk_window_destroy(GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))));
}

static void set_body(Check *check, const char *text)
{
  if (check->window)
    gtk_label_set_text(GTK_LABEL(check->body), text);
}

static void set_output(Check *check, const char *text)
{
  if (!check->window)
    return;
  gtk_label_set_text(GTK_LABEL(check->output), text ? text : "");
  gtk_widget_set_visible(check->output, text && *text);
}

static void remove_downloads(Check *check)
{
  if (check->part)
    g_unlink(check->part);
  if (check->download)
    g_unlink(check->download);
}

/* Something on the way did not work: why, and the release page instead; nothing was installed. */
static void fail(Check *check, const char *why)
{
  g_message("update to %s stopped: %s", check->latest, why);
  remove_downloads(check);
  if (!check->window)
    return;
  set_body(check, why);
  gtk_widget_set_visible(check->progress, FALSE);
  gtk_widget_set_visible(check->action, FALSE);
  gtk_widget_set_visible(check->open, TRUE);
  gtk_widget_set_sensitive(check->later, TRUE);
  gtk_button_set_label(GTK_BUTTON(check->later), "Close");
}

/* The new version is in place: Restart offers it. */
static void installed(Check *check)
{
  char *text;

  g_message("t-code %s installed, from %s", check->latest, check->file->name);
  remove_downloads(check);
  if (!check->window)
    return;
  text =
      g_strdup_printf("t-code %s is installed. Restart t-code to use it (unsaved changes ask first).", check->latest);
  set_body(check, text);
  g_free(text);
  set_output(check, NULL);
  gtk_widget_set_visible(check->progress, FALSE);
  gtk_widget_set_sensitive(check->later, TRUE);
  gtk_button_set_label(GTK_BUTTON(check->later), "Later");
  gtk_button_set_label(GTK_BUTTON(check->action), "Restart t-code");
  gtk_widget_set_visible(check->action, TRUE);
  g_object_set_data(G_OBJECT(check->action), "installed", GINT_TO_POINTER(TRUE));
}

/* Windows: the checked installer waits for Restart, as t-code's own files cannot be replaced while it
 * runs; it stays in the updates folder until then (the next update's download clears that). */
static void setup_ready(Check *check)
{
  char *text = g_strdup_printf("The installer of t-code %s is downloaded and checked. Restart t-code to install it:"
                               " t-code closes (unsaved changes ask first), the installer runs and t-code starts"
                               " again.",
                               check->latest);

  g_message("t-code %s installer ready: %s", check->latest, check->download);
  set_body(check, text);
  g_free(text);
  set_output(check, NULL);
  gtk_widget_set_visible(check->progress, FALSE);
  gtk_widget_set_sensitive(check->later, TRUE);
  gtk_button_set_label(GTK_BUTTON(check->later), "Later");
  gtk_button_set_label(GTK_BUTTON(check->action), "Restart and Install");
  gtk_widget_set_visible(check->action, TRUE);
  g_object_set_data(G_OBJECT(check->action), "installed", GINT_TO_POINTER(TRUE));
}

/* Downloading ------------------------------------------------------------------------------- */

/* curl (else wget) fetching url into out, or onto stdout when out is NULL; at most max bytes; header (or
 * NULL) sent with the request. */
static char **fetch_argv(const char *url, const char *out, gint64 max, const char *header)
{
  GPtrArray *argv = g_ptr_array_new();
  char *curl = g_find_program_in_path("curl");

  if (curl) {
    const char *const words[] = { "curl", "-fsSL", "--proto", "=https", "--proto-redir", "=https", NULL };
    for (const char *const *word = words; *word; word++)
      g_ptr_array_add(argv, g_strdup(*word));
    g_ptr_array_add(argv, g_strdup("--max-filesize"));
    g_ptr_array_add(argv, g_strdup_printf("%" G_GINT64_FORMAT, max));
    if (out) { /* big: no time limit, but a stalled one ends */
      const char *const more[] = { "--speed-limit", "1", "--speed-time", STALL_SECONDS, "-o", out, NULL };
      for (const char *const *word = more; *word; word++)
        g_ptr_array_add(argv, g_strdup(*word));
    } else {
      g_ptr_array_add(argv, g_strdup("--max-time"));
      g_ptr_array_add(argv, g_strdup(GIVE_UP_SECONDS));
    }
    if (header) {
      g_ptr_array_add(argv, g_strdup("-H"));
      g_ptr_array_add(argv, g_strdup(header));
    }
    g_ptr_array_add(argv, g_strdup("--url"));
  } else {
    const char *const words[] = {
      "wget", "-q", "-T", out ? STALL_SECONDS : GIVE_UP_SECONDS, "-O", out ? out : "-", NULL
    };
    for (const char *const *word = words; *word; word++)
      g_ptr_array_add(argv, g_strdup(*word));
    if (header)
      g_ptr_array_add(argv, g_strdup_printf("--header=%s", header));
  }
  g_ptr_array_add(argv, g_strdup(url));
  g_ptr_array_add(argv, NULL);
  g_free(curl);
  return (char **)g_ptr_array_free(argv, FALSE);
}

static const Asset *asset_named(Check *check, const char *name)
{
  for (guint i = 0; check->assets && i < check->assets->len; i++) {
    const Asset *asset = g_ptr_array_index(check->assets, i);

    if (strcmp(asset->name, name) == 0)
      return asset;
  }
  return NULL;
}

/* A small file of the release (SHA256SUMS, its signature) onto done's stdout. */
static void fetch_text(Check *check, const char *name, GAsyncReadyCallback done)
{
  const Asset *asset = asset_named(check, name);
  char **argv = asset ? fetch_argv(asset->url, NULL, 1000000, NULL) : NULL;
  GSubprocess *process =
      argv ? g_subprocess_newv((const char *const *)argv,
                               G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL)
           : NULL;

  g_strfreev(argv);
  if (!process) {
    fail(check, "Could not download the release's checksums: install it from the release page.");
    return;
  }
  g_subprocess_communicate_utf8_async(process, NULL, check->cancel, done, check_ref(check));
  g_object_unref(process);
}

/* What a fetch_text() brought, or NULL. */
static char *fetched(GObject *source, GAsyncResult *result)
{
  char *out = NULL;

  if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &out, NULL, NULL) ||
      !g_subprocess_get_successful(G_SUBPROCESS(source)) || !out || !*out) {
    g_free(out);
    return NULL;
  }
  return out;
}

static gboolean on_progress(gpointer data)
{
  Check *check = data;
  GStatBuf info;
  gint64 have = check->part && g_stat(check->part, &info) == 0 ? info.st_size : 0;
  char *text;

  if (check->file->size > 0) {
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(check->progress), MIN(1.0, (double)have / check->file->size));
    text = g_strdup_printf("%.1f of %.1f MB", have / 1e6, check->file->size / 1e6);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(check->progress), text);
    g_free(text);
  } else
    gtk_progress_bar_pulse(GTK_PROGRESS_BAR(check->progress));
  return G_SOURCE_CONTINUE;
}

/* The checks that read the whole file (and the AppImage's copy) run in a thread. */
typedef struct {
  char *path, *hex, *appimage;
} Verify;

static void verify_free(gpointer data)
{
  Verify *verify = data;

  g_free(verify->path);
  g_free(verify->hex);
  g_free(verify->appimage);
  g_free(verify);
}

static void verify_thread(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel G_GNUC_UNUSED)
{
  Verify *verify = data;
  GError *error = NULL;

  if (!install_file_matches(verify->path, verify->hex, &error)) {
    if (!error)
      error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_FAILED,
                                  "The download does not match the signed checksum: nothing was installed.");
    g_task_return_error(task, error);
  } else if (verify->appimage && !install_appimage_swap(verify->appimage, verify->path, &error))
    g_task_return_error(task, error);
  else
    g_task_return_boolean(task, TRUE);
}

static void run_step(Check *check);

static void on_step(GObject *source, GAsyncResult *result, gpointer data)
{
  Check *check = data;
  GSubprocess *process = G_SUBPROCESS(source);
  char *out = NULL;
  gboolean done = g_subprocess_communicate_utf8_finish(process, result, &out, NULL, NULL);

  if (done && g_subprocess_get_successful(process)) {
    check->step++;
    run_step(check);
  } else if (g_subprocess_get_if_exited(process) && g_subprocess_get_exit_status(process) == 126 &&
             g_str_equal(((char **)g_ptr_array_index(check->steps, check->step))[0], "pkexec"))
    fail(check, "Installing was cancelled (no permission from pkexec): nothing changed.");
  else {
    char **lines = g_strsplit(g_strstrip(out ? out : ""), "\n", -1);
    guint count = g_strv_length(lines);
    char *last = g_strjoinv("\n", lines + (count > OUTPUT_LINES ? count - OUTPUT_LINES : 0));

    g_message("update install step failed: %s", out ? out : "");
    fail(check, "Installing failed; the package manager said:");
    set_output(check, last);
    g_free(last);
    g_strfreev(lines);
  }
  g_free(out);
  check_unref(check);
}

/* The install's commands one by one (pkexec asks for the password itself). */
static void run_step(Check *check)
{
  GError *error = NULL;
  GSubprocess *process;

  if (check->step >= check->steps->len) {
    installed(check);
    return;
  }
  process = g_subprocess_newv(g_ptr_array_index(check->steps, check->step),
                              G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &error);
  if (!process) {
    fail(check, error->message);
    g_error_free(error);
    return;
  }
  g_subprocess_communicate_utf8_async(process, NULL, NULL, on_step, check_ref(check));
  g_object_unref(process);
}

static void on_verified(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data)
{
  Check *check = data;
  GError *error = NULL;

  if (!g_task_propagate_boolean(G_TASK(result), &error)) {
    fail(check, error->message);
    g_error_free(error);
  } else if (check->install->kind == INSTALL_APPIMAGE)
    installed(check);
  else if (check->install->kind == INSTALL_WINDOWS && check->window)
    setup_ready(check);
  else if (check->window) { /* closed meanwhile: nothing is installed without the window asking */
    char *text, *line;

    check->steps = install_steps(check->install, check->download);
    line = install_steps_text(check->steps);
    text = g_strdup_printf("Runs: %s", line);
    g_message("update install: %s", line);
    set_body(check, "Installing: pkexec asks for your password.");
    set_output(check, text);
    gtk_widget_set_visible(check->progress, FALSE);
    gtk_widget_set_sensitive(check->later, FALSE); /* an install is not ended halfway */
    g_free(text);
    g_free(line);
    run_step(check);
  } else
    remove_downloads(check);
  check_unref(check);
}

static void on_downloaded(GObject *source, GAsyncResult *result, gpointer data)
{
  Check *check = data;
  gboolean done = g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, NULL);

  g_clear_object(&check->running);
  if (check->poll) {
    g_source_remove(check->poll);
    check->poll = 0;
  }
  if (!check->window) /* closed or cancelled */
    remove_downloads(check);
  else if (!done || g_rename(check->part, check->download) != 0)
    fail(check, "The download failed (offline, or GitHub did not answer): nothing was installed.");
  else {
    Verify *verify = g_new0(Verify, 1);
    GTask *task = g_task_new(NULL, NULL, on_verified, check_ref(check));

    set_body(check, check->install->kind == INSTALL_APPIMAGE ? "Checking the download and putting it in place."
                                                             : "Checking the download.");
    verify->path = g_strdup(check->download);
    verify->hex = g_strdup(check->hex);
    verify->appimage = check->install->kind == INSTALL_APPIMAGE ? g_strdup(check->install->exe) : NULL;
    g_task_set_task_data(task, verify, verify_free);
    g_task_run_in_thread(task, verify_thread);
    g_object_unref(task);
  }
  check_unref(check);
}

/* The file into ~/.cache/t-code/updates/ (what an earlier update left there goes first). */
static void start_download(Check *check)
{
  char *folder = g_build_filename(g_get_user_cache_dir(), "t-code", "updates", NULL), *text, **argv;
  GDir *dir;
  const char *name;
  GError *error = NULL;

  g_mkdir_with_parents(folder, 0700);
  if ((dir = g_dir_open(folder, 0, NULL))) {
    while ((name = g_dir_read_name(dir))) {
      char *old = g_build_filename(folder, name, NULL);
      g_unlink(old);
      g_free(old);
    }
    g_dir_close(dir);
  }
  check->download = g_build_filename(folder, check->file->name, NULL);
  check->part = g_strconcat(check->download, ".part", NULL);
  argv = fetch_argv(check->file->url, check->part, check->file->size + 1000000, NULL);
  check->running = g_subprocess_newv((const char *const *)argv,
                                     G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &error);
  g_strfreev(argv);
  g_free(folder);
  if (!check->running) {
    fail(check, error->message);
    g_error_free(error);
    return;
  }
  text = g_strdup_printf("Downloading %s.", check->file->name);
  set_body(check, text);
  g_free(text);
  gtk_widget_set_visible(check->progress, TRUE);
  on_progress(check);
  check->poll = g_timeout_add(PROGRESS_MS, on_progress, check);
  g_subprocess_wait_check_async(check->running, NULL, on_downloaded, check_ref(check));
}

static void on_signature(GObject *source, GAsyncResult *result, gpointer data)
{
  Check *check = data;
  char *signature = fetched(source, result);

  if (!check->window)
    ;
  else if (!signature || !install_sums_signed(check->sums, strlen(check->sums), signature, RELEASE_PUBLIC_KEY))
    fail(check, "The release's signature does not match t-code's release key: nothing was downloaded. Install"
                " it from the release page.");
  else if (!(check->hex = install_sums_lookup(check->sums, check->file->name)))
    fail(check, "The signed checksums do not list this release's file: install it from the release page.");
  else
    start_download(check);
  g_free(signature);
  check_unref(check);
}

static void on_sums(GObject *source, GAsyncResult *result, gpointer data)
{
  Check *check = data;

  check->sums = fetched(source, result);
  if (!check->window)
    ;
  else if (!check->sums)
    fail(check, "Could not download the release's checksums: install it from the release page.");
  else
    fetch_text(check, "SHA256SUMS.sig", on_signature);
  check_unref(check);
}

/* Restart: t-code closes (its windows ask about unsaved changes), then updates_restart_if_asked() starts
 * the new version. */
static void restart(Check *check)
{
  g_set_str(&restart_exe, check->install->exe);
  g_set_str(&restart_folder, check->app->project.root);
  g_clear_pointer(&restart_files, g_strfreev);
  if (check->install->kind == INSTALL_WINDOWS) { /* the installer, which starts t-code at its end */
    g_set_str(&restart_exe, check->download);
    restart_files = install_setup_argv(check->download);
  } else if (check->app->project.files_only) {
    GStrvBuilder *files = g_strv_builder_new();
    g_strv_builder_add(files, restart_exe);
    for (int i = 0; i < tab_count(check->app); i++) {
      Tab *tab = tab_nth(check->app, i);
      if ((tab->kind == TAB_EDITOR || tab->kind == TAB_PREVIEW) && tab->path)
        g_strv_builder_add(files, tab->path);
    }
    restart_files = g_strv_builder_end(files);
    g_strv_builder_unref(files);
  }
  GtkWindow *main_window = check->app->window;

  g_message("restarting into t-code %s: %s", check->latest, restart_exe);
  gtk_window_destroy(GTK_WINDOW(check->window)); /* may free check: the window held its last reference */
  gtk_window_close(main_window);
}

/* Install, then Restart. */
static void on_action(GtkButton *button, gpointer data)
{
  Check *check = data;

  if (g_object_get_data(G_OBJECT(button), "installed")) {
    restart(check);
    return;
  }
  g_message("update to %s: %s", check->latest, check->file->name);
  gtk_widget_set_visible(check->action, FALSE);
  gtk_widget_set_visible(check->open, FALSE);
  gtk_button_set_label(GTK_BUTTON(check->later), "Cancel");
  set_body(check, "Checking the release's signature.");
  fetch_text(check, "SHA256SUMS", on_sums);
}

/* Whether the window offers Install: allowed in Settings, an install kind that can, its file, a signed
 * SHA256SUMS beside it. */
static gboolean offers_install(Check *check)
{
  return check->app->settings.install_updates && check->install && install_can_update(check->install) && check->file &&
         asset_named(check, "SHA256SUMS") && asset_named(check, "SHA256SUMS.sig");
}

/* The newest release's window: its version, ours, and what can be done about it. */
static void show_update(Check *check)
{
  GtkWidget *window, *headline, *buttons, *pane;
  gboolean install = offers_install(check);
  char *text, *escape;

  window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(window), "Update t-code");
  gtk_window_set_transient_for(GTK_WINDOW(window), check->app->window);
  gtk_widget_add_css_class(window, "tcode-dialog"); /* window/theme.c: its edge */
  gtk_window_set_default_size(GTK_WINDOW(window), 420, -1);
  g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&update_window);
  update_window = window;
  check->window = window;
  g_signal_connect(window, "destroy", G_CALLBACK(on_update_close), check_ref(check));

  escape = g_markup_escape_text(check->latest, -1);
  text = g_strdup_printf("<b>t-code %s is out</b>", escape);
  g_free(escape);
  headline = gtk_label_new(NULL);
  gtk_label_set_markup(GTK_LABEL(headline), text);
  gtk_widget_set_halign(headline, GTK_ALIGN_START);
  g_free(text);

  if (check->install && check->install->kind == INSTALL_REPOSITORY && check->in_source == 1)
    text = g_strdup_printf("You have t-code %s. %s has it now: it comes with the system's updates (%s).", TCODE_VERSION,
                           check->install->repository, check->install->upgrade);
  else if (check->install && check->install->kind == INSTALL_REPOSITORY)
    text = g_strdup_printf("You have t-code %s. %s brings it with the system's updates once it has it (%s).",
                           TCODE_VERSION, check->install->repository, check->install->upgrade);
  else if (install && check->install->kind == INSTALL_APPIMAGE) {
    char *name = g_path_get_basename(check->install->exe);
    text = g_strdup_printf("You have t-code %s. Install downloads it, checks its signature and puts it in place of %s.",
                           TCODE_VERSION, name);
    g_free(name);
  } else if (install && check->install->kind == INSTALL_WINDOWS)
    text = g_strdup_printf("You have t-code %s. Install downloads the installer and checks its signature; on Restart"
                           " t-code closes, the installer runs and t-code starts again.",
                           TCODE_VERSION);
  else if (install)
    text = g_strdup_printf("You have t-code %s. Install downloads the package, checks its signature and installs it"
                           " through pkexec, which asks for your password.",
                           TCODE_VERSION);
  else
    text = g_strdup_printf("You have t-code %s. Open the release page to download it.", TCODE_VERSION);
  check->body = gtk_label_new(text);
  gtk_label_set_wrap(GTK_LABEL(check->body), TRUE);
  gtk_label_set_xalign(GTK_LABEL(check->body), 0);
  g_free(text);

  check->progress = gtk_progress_bar_new();
  gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(check->progress), TRUE);
  gtk_widget_set_visible(check->progress, FALSE);
  check->output = gtk_label_new(NULL);
  gtk_label_set_wrap(GTK_LABEL(check->output), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(check->output), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_selectable(GTK_LABEL(check->output), TRUE);
  gtk_label_set_xalign(GTK_LABEL(check->output), 0);
  gtk_widget_add_css_class(check->output, "monospace");
  gtk_widget_set_visible(check->output, FALSE);

  check->open = gtk_button_new_with_label("Open the Release");
  g_object_set_data_full(G_OBJECT(check->open), "release-url", g_strdup(check->url), g_free);
  g_signal_connect(check->open, "clicked", G_CALLBACK(on_open_release), NULL);
  check->later = gtk_button_new_with_label("Not Now");
  g_signal_connect(check->later, "clicked", G_CALLBACK(on_later), NULL);
  check->action = gtk_button_new_with_label("Install");
  gtk_widget_add_css_class(check->action, "suggested-action");
  g_signal_connect(check->action, "clicked", G_CALLBACK(on_action), check);
  gtk_widget_set_visible(check->action, install);
  if (!install && !(check->install && check->install->kind == INSTALL_REPOSITORY))
    gtk_widget_add_css_class(check->open, "suggested-action");
  buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(buttons, GTK_ALIGN_END);
  gtk_box_append(GTK_BOX(buttons), check->later);
  gtk_box_append(GTK_BOX(buttons), check->open);
  gtk_box_append(GTK_BOX(buttons), check->action);

  pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_top(pane, 20);
  gtk_widget_set_margin_bottom(pane, 20);
  gtk_widget_set_margin_start(pane, 24);
  gtk_widget_set_margin_end(pane, 24);
  gtk_box_append(GTK_BOX(pane), headline);
  gtk_box_append(GTK_BOX(pane), check->body);
  gtk_box_append(GTK_BOX(pane), check->progress);
  gtk_box_append(GTK_BOX(pane), check->output);
  gtk_box_append(GTK_BOX(pane), buttons);
  gtk_window_set_child(GTK_WINDOW(window), pane);
  gtk_window_present(GTK_WINDOW(window));
  /* No button has the focus: the window may open while the user types in the editor, and a space or
   * Enter meant for the text would press it. Tab reaches the buttons. */
  gtk_window_set_focus(GTK_WINDOW(window), NULL);
}

/* The window, unless the repository t-code came from said it does not have the release yet: then only
 * "Check for Updates Now" says so, and the next check asks again. */
static void present(Check *check)
{
  if (check->app->closing)
    return;
  if (update_window) /* the previous window: its answer is behind ours */
    gtk_window_destroy(GTK_WINDOW(update_window));
  if (check->in_source == 0) {
    g_debug("update: %s does not have %s yet", check->install->repository, check->latest);
    if (!check->silent) {
      char *message = g_strdup_printf("t-code %s is out, but %s does not have it yet. Once it does, t-code tells you.",
                                      check->latest, check->install->repository);
      show_message(check->app, message);
      g_free(message);
    }
    return;
  }
  show_update(check);
}

static void on_source(GObject *source, GAsyncResult *result, gpointer data)
{
  Check *check = data;
  GBytes *out = NULL;
  char *version = NULL;

  if (g_subprocess_communicate_finish(G_SUBPROCESS(source), result, &out, NULL, NULL) &&
      g_subprocess_get_successful(G_SUBPROCESS(source)))
    version = install_source_version(check->install, out);
  if (version) /* the repository's version is not behind the release's */
    check->in_source = newer_version(version, check->latest) ? 0 : 1;
  g_debug("update: %s has %s", check->install->repository, version ? version : "(no answer)");
  g_free(version);
  if (out)
    g_bytes_unref(out);
  present(check);
  check_unref(check);
}

/* Asks the repository which version it has (install->source_url); no answer leaves in_source at -1. */
static void ask_source(Check *check)
{
  char **argv = fetch_argv(check->install->source_url, NULL, 5000000, check->install->source_header);
  GSubprocess *process = g_subprocess_newv((const char *const *)argv,
                                           G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);

  g_strfreev(argv);
  if (!process) {
    present(check);
    return;
  }
  g_subprocess_communicate_async(process, NULL, check->cancel, on_source, check_ref(check));
  g_object_unref(process);
}

/* How t-code was installed (rpm / dnf and the like take a moment): asked in a thread. */
static void detect_thread(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED,
                          GCancellable *cancel G_GNUC_UNUSED)
{
  char *exe = g_file_read_link("/proc/self/exe", NULL);

  g_task_return_pointer(task, install_detect(exe ? exe : "/usr/bin/t-code"), (GDestroyNotify)install_free);
  g_free(exe);
}

static void on_detected(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data)
{
  Check *check = data;

  check->install = g_task_propagate_pointer(G_TASK(result), NULL);
  for (guint i = 0; check->install && check->assets && i < check->assets->len && !check->file; i++) {
    const Asset *asset = g_ptr_array_index(check->assets, i);

    if (install_wants(check->install, asset->name))
      check->file = asset;
  }
  g_debug("update: install kind %d, file %s", check->install ? (int)check->install->kind : -1,
          check->file ? check->file->name : "none");
  if (check->install && check->install->kind == INSTALL_REPOSITORY && check->install->source_url)
    ask_source(check);
  else
    present(check);
  check_unref(check);
}

/* An answer's turn: a newer release's window replaces the one from before, and a same-or-older one
 * says what the newest release is (when the answer came from the palette command). */
static void show_result(Check *check)
{
  if (check->latest && check->url && newer_version(TCODE_VERSION, check->latest)) {
    GTask *task = g_task_new(NULL, NULL, on_detected, check_ref(check));
    g_task_run_in_thread(task, detect_thread);
    g_object_unref(task);
  } else {
    char *message = check->silent || check->app->closing ? NULL : update_check_message(TCODE_VERSION, check->latest);
    if (update_window)
      gtk_window_destroy(GTK_WINDOW(update_window));
    if (message)
      show_message(check->app, message);
    g_free(message);
  }
}

/* The answer -------------------------------------------------------------------------------- */

/* The release's files that download from t-code's own releases. */
static void read_assets(JsonObject *release, Check *check)
{
  JsonArray *assets =
      json_object_has_member(release, "assets") ? json_object_get_array_member(release, "assets") : NULL;
  guint count = assets ? json_array_get_length(assets) : 0;

  check->assets = g_ptr_array_new_with_free_func(asset_free);
  for (guint i = 0; i < count; i++) {
    JsonNode *node = json_array_get_element(assets, i);
    JsonObject *object = JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
    const char *name = object ? json_object_get_string_member_with_default(object, "name", NULL) : NULL;
    const char *url = object ? json_object_get_string_member_with_default(object, "browser_download_url", NULL) : NULL;

    if (name && url && g_str_has_prefix(url, DOWNLOADS) && !strchr(name, '/')) {
      Asset *asset = g_new0(Asset, 1);
      asset->name = g_strdup(name);
      asset->url = g_strdup(url);
      asset->size = json_object_get_int_member_with_default(object, "size", 0);
      g_ptr_array_add(check->assets, asset);
    }
  }
}

/* The release's tag ("v0.4"), page and files, only when the JSON is a release object (GitHub answers
 * other things on error, always JSON though). */
static void read_release(JsonParser *parser, Check *check)
{
  JsonNode *root = json_parser_get_root(parser);
  JsonObject *release = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;

  if (release && (json_object_has_member(release, "tag_name") || json_object_has_member(release, "html_url"))) {
    if (json_object_has_member(release, "tag_name")) {
      const char *tag = json_object_get_string_member(release, "tag_name");
      g_set_str(&check->latest, tag && *tag == 'v' ? tag + 1 : tag); /* "v0.4" is t-code 0.4 */
    }
    if (json_object_has_member(release, "html_url")) {
      /* launched on a click: only t-code's own release pages, whatever the answer says */
      const char *url = json_object_get_string_member(release, "html_url");
      g_set_str(&check->url, url && g_str_has_prefix(url, RELEASES_PAGE "/") ? url : RELEASES_PAGE);
    }
    read_assets(release, check);
  }
}

/* The program answered (or did not): its JSON becomes the newest release's window. */
static void on_fetched(GObject *source, GAsyncResult *result, gpointer data)
{
  Check *check = data;
  char *out = NULL;
  JsonParser *parser;
  GError *error = NULL;

  if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &out, NULL, &error) && out &&
      *g_strstrip(out)) {
    parser = json_parser_new();
    if (json_parser_load_from_data(parser, out, -1, &error))
      read_release(parser, check);
    else if (error)
      g_debug("update check JSON failed: %s", error->message);
    g_clear_error(&error);
    g_object_unref(parser);
  } else if (error) {
    g_debug("update check failed: %s", error->message);
    g_clear_error(&error);
  } /* nothing readable: offline, or GitHub is unhappy — the window quietly stays away */
  g_debug("update check result: %s", check->latest ? check->latest : "none");
  g_free(out);
  show_result(check);
  check_unref(check);
}

/* Asks GitHub for the latest release, through curl (usually there) or wget. Takes check. */
static void fetch_latest(Check *check)
{
  const char *curl[] = { "curl",   "-fsSL",         "--max-time", GIVE_UP_SECONDS,  "--proto",
                         "=https", "--proto-redir", "=https",     "--max-filesize", "1000000",
                         "-H",     API_HEADER,      "--url",      RELEASES_URL,     NULL };
  const char *wget[] = { "wget", "-q", "-T", GIVE_UP_SECONDS, "--header=" API_HEADER, "-O-", RELEASES_URL, NULL };
  char *found = g_find_program_in_path("curl");
  const char *const *command = found ? curl : wget;
  GSubprocess *process;
  GError *error = NULL;

  g_free(found);
  process = g_subprocess_newv(command, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &error);
  if (!process) { /* neither downloader is there: the check quietly stops this time */
    g_debug("update check could not start %s: %s", command[0], error->message);
    g_clear_error(&error);
    if (!check->silent)
      show_message(check->app, "Could not check for updates: neither curl nor wget is installed.");
    check_unref(check);
    return;
  }
  g_subprocess_communicate_utf8_async(process, NULL, NULL, on_fetched, check);
  g_object_unref(process);
}

/* Starts the check after the window has come up (begin_first_check put this one in its place). */
static gboolean start_check(gpointer data)
{
  Check *check = data;

  if (check->app->settings.check_updates)
    fetch_latest(check);
  else
    check_unref(check); /* turned off meanwhile: nothing asks */
  return G_SOURCE_REMOVE;
}

/* The check that comes after the window has come up (updates_start put this one in its place). */
static gboolean begin_first_check(gpointer data)
{
  App *t = data;

  /* stays silent: a newer release's window is the only thing they see */
  if (t->settings.check_updates && !update_window)
    g_timeout_add_seconds(START_DELAY_SECONDS, start_check, check_new(t, TRUE));
  return G_SOURCE_REMOVE;
}

/* Outside ----------------------------------------------------------------------------------- */

void updates_start(App *t)
{
  static gboolean scheduled; /* at most one by itself: more windows would mean more checks */

  if (scheduled || TCODE_DEV) /* the dev variant is newer than any release */
    return;
  scheduled = TRUE;
  install_cleanup(g_getenv("APPIMAGE")); /* this is the new version, if an update replaced the AppImage */
  g_timeout_add_seconds(1, begin_first_check, t);
}

void updates_check_now(App *t)
{
  if (update_window) /* the window from before: ours replaces it */
    gtk_window_destroy(GTK_WINDOW(update_window));
  fetch_latest(check_new(t, FALSE));
}

void updates_restart_if_asked(void)
{
  if (!restart_exe)
    return;
#ifdef G_OS_WIN32 /* its execv neither quotes arguments nor keeps the process: a program of its own */
  GError *error = NULL;
  if (!g_spawn_async(restart_folder, restart_files ? restart_files : (char *[]){ restart_exe, NULL }, NULL,
                     G_SPAWN_DEFAULT, NULL, NULL, NULL, &error)) {
    g_printerr("t-code: restart: could not start %s: %s\n", restart_exe, error->message);
    g_error_free(error);
  }
  return;
#endif
  if (restart_folder && chdir(restart_folder) != 0)
    g_printerr("t-code: restart: %s: %s\n", restart_folder, g_strerror(errno));
  execv(restart_exe, restart_files ? restart_files : (char *[]){ restart_exe, NULL });
  g_printerr("t-code: restart: could not start %s: %s\n", restart_exe, g_strerror(errno));
}
