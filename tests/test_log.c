/*
 * Tests for the log file (src/application/log.c, included for drop_old_runs): the last runs are
 * kept, each start and clean quit has its line, messages go in between (debug ones only with
 * G_MESSAGES_DEBUG). GLib-only. The messages are sent before g_test_init(), which takes them over
 * for its own output.
 */
#include "application/log.c"
#include "util.h"

#include <stdint.h>
#include <sys/stat.h>
#ifdef G_OS_WIN32
#include <io.h>
#define WIN32_LEAN_AND_MEAN /* no winsock: its send() is not this file's */
#include <windows.h>
#endif

static char *dir, *path;

/* What fd writes to, to compare: its device and inode; on Windows, whose st_ino is always 0, a file's
 * volume and index, or else (a console, a pipe) its type. */
static char *target_of(int fd)
{
#ifdef G_OS_WIN32
  HANDLE handle = (HANDLE)_get_osfhandle(fd);
  BY_HANDLE_FILE_INFORMATION info;

  if (GetFileType(handle) == FILE_TYPE_DISK && GetFileInformationByHandle(handle, &info))
    return g_strdup_printf("file %lx:%lx:%lx", info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow);
  return g_strdup_printf("type %lu", GetFileType(handle));
#else
  struct stat st;

  g_assert_cmpint(fstat(fd, &st), ==, 0);
  return g_strdup_printf("%ju:%ju", (uintmax_t)st.st_dev, (uintmax_t)st.st_ino);
#endif
}

static int count_of(const char *text, const char *line_start)
{
  int n = 0;

  for (const char *p = text; (p = strstr(p, line_start)); p++)
    n += p == text || p[-1] == '\n';
  return n;
}

/* 60 runs were there: the oldest 11 went, this one is the 50th; it has its message and quit line. */
static void test_log_runs(void)
{
  char *text = NULL;

  g_assert_cmpstr(log_path(), ==, path);
  log_stop();
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_cmpint(count_of(text, "=== 20"), ==, LOG_RUNS);
  g_assert_true(g_str_has_prefix(text, "=== 2026-01-01 00:00:11 t-code old, pid 11\n"));
  g_assert_nonnull(strstr(text, " t-code " TCODE_VERSION ", pid "));
  g_assert_nonnull(strstr(text, "MESSAGE: written 42\n"));
  g_assert_null(strstr(text, "not written"));
  g_assert_cmpint(count_of(text, "=== quit"), ==, LOG_RUNS);
  g_free(text);
}

/* Runs over LOG_MAX_BYTES together: the oldest go until the rest fit. */
static void test_log_bytes(void)
{
  char *big = g_strnfill(LOG_MAX_BYTES / 2, 'x'), *text = NULL, *saved = file_path;
  char *runs = g_strdup_printf("=== 2026-01-01 a t-code old\n%s\n=== 2026-01-02 b t-code old\n%s\n"
                               "=== 2026-01-03 c t-code old\nlast\n",
                               big, big);

  file_path = write_at(dir, "big.log", runs, -1, 0);
  drop_old_runs();
  g_assert_true(g_file_get_contents(file_path, &text, NULL, NULL));
  g_assert_true(g_str_has_prefix(text, "=== 2026-01-02 b"));
  g_free(text);
  g_free(file_path);
  file_path = saved;
  g_free(runs);
  g_free(big);
}

/* A run with a flood of short lines (a warning repeated a million times) is dropped at once: the
 * scan stays linear. */
static void test_log_flood(void)
{
  GString *runs = g_string_new("=== 2026-01-01 a t-code old\n");
  char *text = NULL, *saved = file_path;

  while (runs->len < 5 * LOG_MAX_BYTES)
    g_string_append(runs, "Tried to remove non-child\n");
  g_string_append(runs, "=== 2026-01-02 b t-code old\nlast\n");
  file_path = write_at(dir, "flood.log", runs->str, -1, 0);
  drop_old_runs();
  g_assert_true(g_file_get_contents(file_path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "=== 2026-01-02 b t-code old\nlast\n");
  g_free(text);
  g_free(file_path);
  file_path = saved;
  g_string_free(runs, TRUE);
}

/* Another t-code cuts the file while this one has it open: this one's next lines still land in it. */
static void test_log_two_windows(void)
{
  char *big = g_strnfill(LOG_MAX_BYTES / 2, 'x'), *text = NULL, *saved = file_path;
  char *runs = g_strdup_printf("=== 2026-01-01 a t-code old\n%s\n=== 2026-01-02 b t-code old\n%s\n", big, big);
  FILE *other;

  file_path = write_at(dir, "shared.log", runs, -1, 0);
  other = fopen(file_path, "ab"); /* the first window's open log */
  g_assert_nonnull(other);
  drop_old_runs(); /* the second window starts */
  fputs("from the first window\n", other);
  fclose(other);
  g_assert_true(g_file_get_contents(file_path, &text, NULL, NULL));
  g_assert_true(g_str_has_prefix(text, "=== 2026-01-02 b"));
  g_assert_true(g_str_has_suffix(text, "\nfrom the first window\n"));
  g_free(text);
  g_free(file_path);
  file_path = saved;
  g_free(runs);
  g_free(big);
}

static int hook_calls;
static char *hook_seen;

static void send(GLogLevelFlags level, const char *domain, const char *message)
{
  const GLogField fields[] = { { "GLIB_DOMAIN", domain, -1 }, { "MESSAGE", message, -1 } };

  write_log(level, fields, G_N_ELEMENTS(fields), NULL);
}

static void on_warning(const char *domain, const char *message)
{
  hook_calls++;
  g_free(hook_seen);
  hook_seen = g_strconcat(domain, ": ", message, NULL);
  send(G_LOG_LEVEL_WARNING, "Test", "the hook's own warning"); /* does not call it again */
}

/* The hook runs after warnings and criticals, not after notes, and not for its own warnings. */
static void test_log_hook(void)
{
  GLogLevelFlags fatal = g_log_set_always_fatal(G_LOG_FATAL_MASK); /* g_test_init made warnings fatal */

  log_set_hook(on_warning);
  send(G_LOG_LEVEL_MESSAGE, "Test", "a note");
  g_assert_cmpint(hook_calls, ==, 0);
  send(G_LOG_LEVEL_WARNING, "Gdk", "Tried to map a grabbing popup");
  g_assert_cmpint(hook_calls, ==, 1);
  g_assert_cmpstr(hook_seen, ==, "Gdk: Tried to map a grabbing popup");
  send(G_LOG_LEVEL_CRITICAL, "Gtk", "assertion failed");
  g_assert_cmpint(hook_calls, ==, 2);
  send(G_LOG_LEVEL_WARNING, "Gdk", "gdk_frame_timings_submitted() called on submitted frame."); /* GTK's own */
  g_assert_cmpint(hook_calls, ==, 2);
  send(G_LOG_LEVEL_CRITICAL, "Gtk", "gtk_text_view_paint: assertion 'priv->onscreen_validated' failed"); /* 4.25 */
  g_assert_cmpint(hook_calls, ==, 2);
  log_set_hook(NULL);
  send(G_LOG_LEVEL_WARNING, "Gdk", "after");
  g_assert_cmpint(hook_calls, ==, 2);
  g_log_set_always_fatal(fatal);
  g_free(hook_seen);
}

/* Domains are printed before the level, and G_MESSAGES_DEBUG filters debug/info per domain. */
static void test_log_domains_filter(void)
{
  char *p = write_at(dir, "domains.log", "", 0, 0), *text = NULL;
  char *saved = g_strdup(file_path);

  g_log_writer_default_set_debug_domains(NULL);
  log_start(p);
  send(G_LOG_LEVEL_MESSAGE, "t-code-lsp", "started clangd");
  send(G_LOG_LEVEL_DEBUG, "t-code-lsp", "hidden debug");
  send(G_LOG_LEVEL_INFO, "t-code-git", "hidden info");
  const char *domains[] = { "t-code-lsp", NULL };
  g_log_writer_default_set_debug_domains(domains);
  send(G_LOG_LEVEL_DEBUG, "t-code-lsp", "shown debug");
  send(G_LOG_LEVEL_DEBUG, "t-code-git", "filtered git");
  g_log_writer_default_set_debug_domains(NULL);
  log_stop();

  g_assert_true(g_file_get_contents(p, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "t-code-lsp-MESSAGE: started clangd\n"));
  g_assert_null(strstr(text, "hidden debug"));
  g_assert_null(strstr(text, "hidden info"));
  g_assert_nonnull(strstr(text, "t-code-lsp-DEBUG: shown debug\n"));
  g_assert_null(strstr(text, "filtered git"));
  g_free(text);
  g_free(p);
  g_free(file_path);
  file_path = saved;
}

/* A previous run without a quit mark is noted when its pid is gone, not while it is still running. */
static void test_log_unclean_end(void)
{
  char *saved = g_strdup(file_path), *text = NULL;
  char *dead = write_at(dir, "dead.log", "=== 2026-01-01 00:00:00 t-code old, pid 99999999\nsomething\n", -1, 0);
  char *live_body = g_strdup_printf("=== 2026-01-01 00:00:00 t-code old, pid %d\nsomething\n", (int)getpid());
  char *live = write_at(dir, "live.log", live_body, -1, 0);

  log_start(dead);
  log_stop();
  g_assert_true(g_file_get_contents(dead, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "=== previous run (pid 99999999) did not quit cleanly (try: "));
  g_assert_cmpint(count_of(text, "=== 20"), ==, 2);
  g_free(text);

  /* A second start does not treat the "=== previous" line as a run start. */
  log_start(dead);
  log_stop();
  g_assert_true(g_file_get_contents(dead, &text, NULL, NULL));
  g_assert_cmpint(count_of(text, "=== 20"), ==, 3);
  g_assert_cmpint(count_of(text, "=== previous "), ==, 1);
  g_free(text);

  /* A running pid (another window) is not reported as crashed. */
  log_start(live);
  log_stop();
  g_assert_true(g_file_get_contents(live, &text, NULL, NULL));
  g_assert_null(strstr(text, "=== previous "));
  g_free(text);

  /* Two windows: the other one's quit after this run's start does not hide that this run never quit. */
  char *masked_body = g_strdup_printf("=== 2026-01-01 00:00:00 t-code old, pid %d\n"
                                      "=== 2026-01-01 00:00:01 t-code old, pid 99999999\n"
                                      "=== quit 00:00:02, pid %d\n",
                                      (int)getpid(), (int)getpid());
  char *masked = write_at(dir, "masked.log", masked_body, -1, 0);
  log_start(masked);
  log_stop();
  g_assert_true(g_file_get_contents(masked, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "=== previous run (pid 99999999) did not quit cleanly"));
  g_free(text);

  /* Its own quit line (with its pid), and an older one without a pid, end a run cleanly. */
  char *clean_body = "=== 2026-01-01 00:00:00 t-code old, pid 99999999\n=== quit 00:00:02, pid 99999999\n"
                     "=== 2026-01-01 00:00:03 t-code older, pid 99999998\n=== quit 00:00:04\n";
  char *clean = write_at(dir, "clean.log", clean_body, -1, 0);
  log_start(clean);
  log_stop();
  g_assert_true(g_file_get_contents(clean, &text, NULL, NULL));
  g_assert_null(strstr(text, "=== previous "));
  char *own_quit = g_strdup_printf(", pid %d\n", (int)getpid()); /* this run's quit line ends so */
  g_assert_true(g_str_has_suffix(text, own_quit));
  g_free(own_quit);
  g_free(text);

  g_free(clean);
  g_free(masked);
  g_free(masked_body);
  g_free(live_body);
  g_free(live);
  g_free(dead);
  g_free(file_path);
  file_path = saved;
}

/* With stderr captured, what other code writes there lands in the file; log_stop() gives stderr back. */
static void test_log_stderr(void)
{
  char *p = write_at(dir, "stderr.log", "", 0, 0), *text = NULL, *saved = g_strdup(file_path);
  char *before = target_of(STDERR_FILENO), *during, *after;

  log_start(p);
  log_capture_stderr();
  during = target_of(STDERR_FILENO);
  fprintf(stderr, "a driver's note\n");
  fflush(stderr);
  log_stop();
  after = target_of(STDERR_FILENO);
  g_assert_cmpstr(during, !=, before); /* into the log */
  g_assert_cmpstr(after, ==, before);  /* and back */
  g_free(before);
  g_free(during);
  g_free(after);
  g_assert_true(g_file_get_contents(p, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "\na driver's note\n"));
  g_free(text);
  g_free(p);
  g_free(file_path);
  file_path = saved;
}

int main(int argc, char **argv)
{
  GString *old = g_string_new(NULL);
  int status;

  dir = g_dir_make_tmp("t-code-log-XXXXXX", NULL);
  for (int i = 0; i < 60; i++)
    g_string_append_printf(old, "=== 2026-01-01 00:00:%02d t-code old, pid %d\nsomething\n=== quit 00:00:%02d\n", i, i,
                           i);
  path = write_at(dir, "state/t-code.log", old->str, -1, 0);
  g_string_free(old, TRUE);
  g_unsetenv("G_MESSAGES_DEBUG");
  log_start(path);
  g_debug("not written");
  g_message("written %d", 42);
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/log/runs", test_log_runs);
  g_test_add_func("/log/bytes", test_log_bytes);
  g_test_add_func("/log/flood", test_log_flood);
  g_test_add_func("/log/two-windows", test_log_two_windows);
  g_test_add_func("/log/hook", test_log_hook);
  g_test_add_func("/log/domains-filter", test_log_domains_filter);
  g_test_add_func("/log/unclean-end", test_log_unclean_end);
  g_test_add_func("/log/stderr", test_log_stderr);
  status = g_test_run();
  char *rm[] = { "rm", "-rf", dir, NULL };
  g_spawn_sync(NULL, rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(path);
  g_free(dir);
  return status;
}
