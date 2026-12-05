/*
 * t-code's log file, ~/.local/state/t-code/t-code.log: a line for each start ("=== <date> t-code
 * <version>, pid <n>") and one for each clean quit ("=== quit <time>, pid <n>"), so a run without the second one
 * crashed or was killed; GLib's and GTK's warnings and worse, and t-code's notes (g_message: a
 * language server started, the login shell's PATH), in between, each with its time (debug and info
 * lines only with G_MESSAGES_DEBUG). For a t-code started from the desktop's menu, where no terminal shows
 * them, and for problems noticed only later. The last LOG_RUNS starts are kept, and fewer when they
 * hold over LOG_MAX_BYTES. Fatal signals (SIGSEGV, SIGABRT, ...) get a line in the file and one in the
 * terminal, then their usual handling. GLib-only.
 */
#pragma once

#include <glib.h>

#define LOG_RUNS 50
#define LOG_MAX_BYTES (4 * 1024 * 1024)

/* ~/.local/state/t-code/t-code.log (free it). */
char *log_default_path(void);

/* Drops the runs over the limits, writes this run's line, and from now on messages go to path (the
 * default one when NULL) instead of stderr or the journal (G_MESSAGES_DEBUG: to both). */
void log_start(const char *path);

/* Messages go to the file only from log_start() on (G_MESSAGES_DEBUG: also to stderr, as GLib's
 * default does); this also sends whatever else writes to stderr (the graphics drivers, programs t-code
 * starts) there, so the terminal t-code was started from stays clean. A fatal error or a crash says one
 * line in the terminal, naming the log. log_stop() gives stderr back. */
void log_capture_stderr(void);

/* The clean quit's line; the file is closed. */
void log_stop(void);

/* The file messages go to, or NULL before log_start(). */
const char *log_path(void);

/* hook(domain, message) runs after each warning or critical is written (from the thread that sent
 * it), to log what a warning alone does not tell; messages it sends itself do not call it again.
 * NULL: none. */
typedef void (*LogHook)(const char *domain, const char *message);
void log_set_hook(LogHook hook);
