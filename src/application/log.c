/*
 * The log file (see log.h).
 */
#define _DEFAULT_SOURCE /* getpid() under -std=c23 with musl */

#include "application/log.h"

#include "application/identity.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

/* Where a crash is told of; %s: the program's name */
#ifdef G_OS_WIN32
#define CRASH_HINT "Event Viewer, Windows Logs > Application, %s.exe"
#else
#define CRASH_HINT "coredumpctl list %s"
#endif

#ifndef O_BINARY /* Windows: no "\r\n" in place of "\n", and no end at a ^Z */
#define O_BINARY 0
#endif

#ifndef TCODE_VERSION /* set by the Makefile */
#define TCODE_VERSION "unknown"
#endif

static char *file_path;
static FILE *file;  /* from log_start() to log_stop() */
static GMutex lock; /* messages come from any thread */
static LogHook hook;
static thread_local gboolean in_hook; /* the hook's own warnings do not call it again */
static int file_fd = -1;              /* file's descriptor, for the crash handler */
static int terminal_fd = -1;          /* the stderr t-code started with, once stderr goes to the file */
static char crash_note[1024];         /* "t-code crashed (signal ", then crash_tail */
static char crash_tail[1024];         /* "), its log: <path>\n" */
static volatile sig_atomic_t told;    /* the terminal heard about the end already */
static struct sigaction crash_old[NSIG];
static const int crash_signals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };

char *log_default_path(void)
{
  return g_build_filename(g_get_user_state_dir(), TCODE_NAME, "t-code.log", NULL);
}

const char *log_path(void)
{
  return file_path;
}

static const char *level_name(GLogLevelFlags level)
{
  if (level & G_LOG_LEVEL_ERROR)
    return "ERROR";
  if (level & G_LOG_LEVEL_CRITICAL)
    return "CRITICAL";
  if (level & G_LOG_LEVEL_WARNING)
    return "WARNING";
  if (level & G_LOG_LEVEL_MESSAGE)
    return "MESSAGE";
  if (level & G_LOG_LEVEL_INFO)
    return "INFO";
  return "DEBUG";
}

/* "=== <time-format>": a line of the file's own. */
static void write_mark(const char *format)
{
  GDateTime *now = g_date_time_new_now_local();
  char *text = g_date_time_format(now, format);

  flock(fileno(file), LOCK_EX);
  fprintf(file, "=== %s\n", text);
  fflush(file);
  flock(fileno(file), LOCK_UN);
  g_free(text);
  g_date_time_unref(now);
}

/* The process id in a start or quit line of length len (", pid <n>"), or -1 when it has none. */
static int pid_in(const char *line, gsize len)
{
  for (gsize p = 0; p + 6 < len; p++)
    if (memcmp(line + p, ", pid ", 6) == 0) {
      long pid = strtol(line + p + 6, NULL, 10);
      return pid > 0 && pid <= G_MAXINT ? (int)pid : -1;
    }
  return -1;
}

/* All of fd's file, read through fd itself: on Windows the lock (LockFileEx) keeps any other handle,
 * g_file_get_contents' among them, from reading it. */
static gboolean read_all(int fd, char **text, gsize *size)
{
  GString *all = g_string_new(NULL);
  char chunk[65536];
  ssize_t n;

  if (lseek(fd, 0, SEEK_SET) != 0) {
    g_string_free(all, TRUE);
    return FALSE;
  }
  while ((n = read(fd, chunk, sizeof chunk)) > 0)
    g_string_append_len(all, chunk, n);
  if (n < 0) {
    g_string_free(all, TRUE);
    return FALSE;
  }
  *size = all->len;
  *text = g_string_free(all, FALSE);
  return TRUE;
}

/* Keeps the last LOG_RUNS - 1 runs (this one comes after them), fewer when they hold over
 * LOG_MAX_BYTES; a run starts at a line "=== <date> t-code ...". The file is cut in place under a
 * lock: another t-code writing to it keeps its open file (a new file in its place would take its lines).
 * Returns the previous run's pid when it had no quit line (-1 when its line had no pid), or 0. */
static int drop_old_runs(void)
{
  char *text = NULL;
  gsize size = 0;
  GArray *starts;
  int last_pid = 0;
  gboolean last_quit = TRUE;
  int fd = g_open(file_path, O_RDWR | O_CLOEXEC | O_BINARY, 0);

  if (fd < 0)
    return 0;
  flock(fd, LOCK_EX);
  if (!read_all(fd, &text, &size)) {
    close(fd); /* and the lock */
    return 0;
  }
  starts = g_array_new(FALSE, FALSE, sizeof(gsize));
  /* memcmp, not g_str_has_prefix: that one measures the rest of the file at every line, which never
   * ends on a log grown to hundreds of MB */
  for (gsize at = 0; at < size;) {
    const char *end = memchr(text + at, '\n', size - at);
    gsize len = end ? (gsize)(end - (text + at)) : size - at;
    if (len >= 4 && memcmp(text + at, "=== ", 4) == 0) {
      if (len >= 8 && memcmp(text + at, "=== quit", 8) == 0) {
        /* Another t-code's quit (both write here) says nothing about this run; an older quit line
         * has no pid. */
        int pid = pid_in(text + at, len);
        if (pid < 0 || pid == last_pid)
          last_quit = TRUE;
      } else if (!(len >= 13 && memcmp(text + at, "=== previous ", 13) == 0)) {
        g_array_append_val(starts, at);
        last_quit = FALSE;
        last_pid = pid_in(text + at, len);
      }
    }
    at = end ? (gsize)(end - text) + 1 : size;
  }
  guint first = starts->len >= LOG_RUNS ? starts->len - (LOG_RUNS - 1) : 0;
  while (first < starts->len && size - g_array_index(starts, gsize, first) > LOG_MAX_BYTES)
    first++;
  gsize keep_from = first < starts->len ? g_array_index(starts, gsize, first) : size;
  if (keep_from > 0) {
    gsize left = size - keep_from, done = 0;
    ssize_t n;
    while (done < left && (n = pwrite(fd, text + keep_from + done, left - done, (off_t)done)) > 0)
      done += (gsize)n;
    if (ftruncate(fd, (off_t)done) != 0) /* the writer is not set yet */
      g_printerr("t-code: cannot cut the log %s\n", file_path);
  }
  close(fd);
  gboolean unclean = starts->len > 0 && !last_quit;
  g_array_free(starts, TRUE);
  g_free(text);
  return unclean ? last_pid : 0;
}

/* Whether GLib aborts after this message: an error, or a level made fatal (g_log_set_always_fatal). */
static gboolean is_fatal(GLogLevelFlags level)
{
  if (level & (G_LOG_LEVEL_ERROR | G_LOG_FLAG_FATAL))
    return TRUE;
  if (!(level & (G_LOG_LEVEL_CRITICAL | G_LOG_LEVEL_WARNING)))
    return FALSE;
  GLogLevelFlags always = g_log_set_always_fatal(G_LOG_FATAL_MASK); /* read by setting it */
  g_log_set_always_fatal(always);
  return (level & always & G_LOG_LEVEL_MASK) != 0;
}

/* A fatal signal (a crash, an abort): one line in the terminal and one in the log, then the signal's
 * own handling (a core dump). Only async-signal-safe calls. */
static void on_crash(int sig)
{
  char number[12];
  int len = 0;

  for (int v = sig; len == 0 || v > 0; v /= 10)
    number[len++] = (char)('0' + v % 10);
  for (int i = 0; i < len / 2; i++) {
    char c = number[i];
    number[i] = number[len - 1 - i];
    number[len - 1 - i] = c;
  }
  if (file_fd >= 0) {
    static const char mark[] = "=== crashed (signal ";
    gboolean ok = write(file_fd, mark, sizeof mark - 1) > 0 && write(file_fd, number, len) > 0;
    ok = ok && write(file_fd, ")\n", 2) > 0;
    (void)ok; /* nothing else to try */
  }
  if (!told) {
    told = 1;
    int out = terminal_fd >= 0 ? terminal_fd : STDERR_FILENO;
    gboolean ok = write(out, crash_note, strlen(crash_note)) > 0 && write(out, number, len) > 0;
    ok = ok && write(out, crash_tail, strlen(crash_tail)) > 0;
    (void)ok;
  }
  sigaction(sig, &crash_old[sig], NULL);
  raise(sig);
}

static GLogWriterOutput write_log(GLogLevelFlags level, const GLogField *fields, gsize n, gpointer data G_GNUC_UNUSED)
{
  const char *domain = NULL, *message = NULL;
  gboolean logging; /* the file is open */

  for (gsize i = 0; i < n; i++)
    if (g_strcmp0(fields[i].key, "GLIB_DOMAIN") == 0)
      domain = fields[i].value;
    else if (g_strcmp0(fields[i].key, "MESSAGE") == 0)
      message = fields[i].value;
  /* GTK's own noise, not a problem worth the log, the warning hook or stderr: 4.24's frame clock warns
   * about its frame timings now and then, and 4.25 asserts while drawing a GtkSourceView whose coloring
   * changed since it was laid out (a plain GtkSourceView scrolled shows it too; the text is drawn at the
   * next frame). No t-code code in either stack. */
  if (message && g_strcmp0(domain, "Gdk") == 0 && strstr(message, "gdk_frame_timings_submitted"))
    return G_LOG_WRITER_HANDLED;
  if (message && g_strcmp0(domain, "Gtk") == 0 && strstr(message, "gtk_text_view_paint") &&
      strstr(message, "onscreen_validated"))
    return G_LOG_WRITER_HANDLED;
  g_mutex_lock(&lock);
  logging = file != NULL;
  g_mutex_unlock(&lock);
  if (message && ((level & (G_LOG_LEVEL_ERROR | G_LOG_LEVEL_CRITICAL | G_LOG_LEVEL_WARNING)) ||
                  !g_log_writer_default_would_drop(level, domain))) {
    g_mutex_lock(&lock);
    if (file) {
      flock(fileno(file), LOCK_EX); /* another t-code may be cutting the file */
      GDateTime *now = g_date_time_new_now_local();
      char *time = g_date_time_format(now, "%H:%M:%S");
      fprintf(file, "%s.%03d %s%s%s: %s\n", time, g_date_time_get_microsecond(now) / 1000, domain ? domain : "",
              domain ? "-" : "", level_name(level), message);
      fflush(file);
      flock(fileno(file), LOCK_UN);
      g_free(time);
      g_date_time_unref(now);
    }
    g_mutex_unlock(&lock);
  }
  if (hook && message && (level & (G_LOG_LEVEL_CRITICAL | G_LOG_LEVEL_WARNING)) && !in_hook) {
    in_hook = TRUE;
    hook(domain, message);
    in_hook = FALSE;
  }
  /* The log file has them: the terminal t-code was started from stays clean, unless the user asked for
   * the messages there (G_MESSAGES_DEBUG) or there is no file. Fatal ones: one line, GLib aborts next. */
  if (!logging || g_getenv("G_MESSAGES_DEBUG"))
    return g_log_writer_default(level, fields, n, NULL); /* stderr or the journal, and fatal levels */
  if (is_fatal(level) && !told) {
    told = 1;
    dprintf(terminal_fd >= 0 ? terminal_fd : STDERR_FILENO, "t-code stopped: %s%s%s (its log: %s)\n",
            domain ? domain : "", domain ? ": " : "", message ? message : "a fatal error", file_path);
  }
  return G_LOG_WRITER_HANDLED;
}

void log_set_hook(LogHook new_hook)
{
  hook = new_hook;
}

void log_start(const char *path)
{
  static gboolean writer_set;

  g_free(file_path);
  file_path = path ? g_strdup(path) : log_default_path();
  char *folder = g_path_get_dirname(file_path);
  g_mkdir_with_parents(folder, 0700);
  g_free(folder);
  int prev = drop_old_runs();
  if ((file = g_fopen(file_path, "ab"))) { /* "b": "\n", not "\r\n", on Windows */
    char *format = g_strdup_printf("%%Y-%%m-%%d %%H:%%M:%%S t-code %s, pid %d", TCODE_VERSION, (int)getpid());
    write_mark(format);
    g_free(format);
    if (prev > 0 && kill(prev, 0) != 0 && errno == ESRCH) {
      flock(fileno(file), LOCK_EX);
      fprintf(file, "=== previous run (pid %d) did not quit cleanly (try: " CRASH_HINT ")\n", prev, TCODE_NAME);
      fflush(file);
      flock(fileno(file), LOCK_UN);
    } else if (prev < 0) {
      flock(fileno(file), LOCK_EX);
      fprintf(file, "=== previous run did not quit cleanly (try: " CRASH_HINT ")\n", TCODE_NAME);
      fflush(file);
      flock(fileno(file), LOCK_UN);
    }
  }
  file_fd = file ? fileno(file) : -1;
  g_snprintf(crash_note, sizeof crash_note, "t-code crashed (signal ");
  g_snprintf(crash_tail, sizeof crash_tail, "), its log: %s\n", file_path);
  if (!writer_set) {
    g_log_set_writer_func(write_log, NULL, NULL);
    struct sigaction crash = { .sa_handler = on_crash, .sa_flags = SA_NODEFER };
    sigemptyset(&crash.sa_mask);
    for (size_t i = 0; i < G_N_ELEMENTS(crash_signals); i++)
      sigaction(crash_signals[i], &crash, &crash_old[crash_signals[i]]);
    writer_set = TRUE;
  }
}

void log_capture_stderr(void)
{
  g_mutex_lock(&lock);
  if (file && terminal_fd < 0 && !g_getenv("G_MESSAGES_DEBUG")) {
    fflush(stderr);
    terminal_fd = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
    if (terminal_fd >= 0 && dup2(fileno(file), STDERR_FILENO) < 0) { /* the file is O_APPEND: lines stay whole */
      close(terminal_fd);
      terminal_fd = -1;
    }
  }
  g_mutex_unlock(&lock);
}

void log_stop(void)
{
  g_mutex_lock(&lock);
  if (terminal_fd >= 0) { /* stderr is the terminal's again */
    fflush(stderr);
    dup2(terminal_fd, STDERR_FILENO);
    close(terminal_fd);
    terminal_fd = -1;
  }
  if (file) {
    char *format = g_strdup_printf("quit %%H:%%M:%%S, pid %d", (int)getpid());
    write_mark(format);
    g_free(format);
    file_fd = -1;
    fclose(file);
    file = NULL;
  }
  g_mutex_unlock(&lock);
}
