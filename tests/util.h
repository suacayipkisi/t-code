/*
 * What the tests share: turning the main loop for a while or until something is true, and writing a
 * file with its folders. Each test is a program of its own: these are static inline.
 */
#pragma once

#include <glib.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

/* One turn of the main loop that sleeps until something happens, at most a few milliseconds: what a test waits
 * for may be a file or a process, which wakes no loop. Spinning instead kept a core busy, and on a machine with
 * few of them took the time from the programs the test waited for (the display server, shells, git). */
static inline gboolean loop_tick(gpointer data G_GNUC_UNUSED)
{
  return G_SOURCE_CONTINUE;
}

static inline void loop_turn(void)
{
  guint tick = g_timeout_add_full(G_PRIORITY_LOW + 100, 2, loop_tick, NULL, NULL);

  g_main_context_iteration(NULL, TRUE);
  g_source_remove(tick);
}

/* Runs the main loop for ms milliseconds. */
static inline void run_for(int ms)
{
  gint64 end = g_get_monotonic_time() + ms * 1000;

  while (g_get_monotonic_time() < end)
    loop_turn();
}

/* $TEST_TIME_SCALE (at least 1): how many times slower everything runs under a sanitizer (make
 * test-asan-gtk). Time limits in tests are multiplied by it. */
static inline int time_scale(void)
{
  const char *scale = g_getenv("TEST_TIME_SCALE");

  return MAX(scale ? atoi(scale) : 1, 1);
}

/* Runs the main loop until done(data) is true or 15 seconds pass (times time_scale()): long, as
 * only a failure waits for all of it, and a busy machine may need more than 5. */
static inline void run_until(gboolean (*done)(gconstpointer), gconstpointer data)
{
  gint64 end = g_get_monotonic_time() + time_scale() * 15 * G_USEC_PER_SEC;

  while (!done(data) && g_get_monotonic_time() < end)
    loop_turn();
}

/* run_until(), and the test fails here when it did not come true: going on without it failed later, somewhere else. */
#define assert_soon(done, data)                                                                                        \
  do {                                                                                                                 \
    run_until(done, data);                                                                                             \
    g_assert_true((done)(data));                                                                                       \
  } while (0)

/* Writes text (len bytes; -1: up to its end) to dir/name, making the folders on the way; mode 0
 * keeps the default permissions. Returns the path (free it). */
static inline char *write_at(const char *dir, const char *name, const char *text, gssize len, int mode)
{
  char *path = g_build_filename(dir, name, NULL), *folder = g_path_get_dirname(path);

  g_mkdir_with_parents(folder, 0755);
  g_assert_true(g_file_set_contents(path, text, len, NULL));
  if (mode)
    g_chmod(path, mode);
  g_free(folder);
  return path;
}

/* git, as the code under test runs it, is a script in dir/.git-calls that writes each call's arguments to
 * a log, one line each: git_calls_start() puts it first on PATH, git_calls_end() puts PATH back and
 * returns the log (free it). */
static inline void git_calls_start(const char *dir)
{
  char *real = g_find_program_in_path("git"), *bin = g_build_filename(dir, ".git-calls", NULL);
  char *log = g_build_filename(bin, "log", NULL);
#ifdef G_OS_WIN32 /* no #! there: a batch file, found before git.exe as it comes first on PATH */
  char *script = g_strdup_printf("@echo %%*>> \"%s\"\r\n@\"%s\" %%*\r\n", log, real);
  const char *wrapper_name = "git.bat";
#else
  char *script = g_strdup_printf("#!/bin/sh\necho \"$*\" >> '%s'\nexec '%s' \"$@\"\n", log, real);
  const char *wrapper_name = "git";
#endif
  char *path = g_strconcat(bin, G_SEARCHPATH_SEPARATOR_S, g_getenv("PATH"), NULL);

  g_free(write_at(bin, wrapper_name, script, -1, 0755));
  g_free(write_at(bin, "log", "", -1, 0));
  g_setenv("TCODE_TEST_OLD_PATH", g_getenv("PATH"), TRUE);
  g_setenv("PATH", path, TRUE);
  g_free(path);
  g_free(script);
  g_free(log);
  g_free(bin);
  g_free(real);
}

static inline char *git_calls_end(const char *dir)
{
  char *bin = g_build_filename(dir, ".git-calls", NULL), *log = g_build_filename(bin, "log", NULL);
#ifdef G_OS_WIN32
  char *wrapper = g_build_filename(bin, "git.bat", NULL), *calls = NULL;
#else
  char *wrapper = g_build_filename(bin, "git", NULL), *calls = NULL;
#endif

  g_setenv("PATH", g_getenv("TCODE_TEST_OLD_PATH"), TRUE);
  g_unsetenv("TCODE_TEST_OLD_PATH");
  g_assert_true(g_file_get_contents(log, &calls, NULL, NULL));
  g_unlink(log);
  g_unlink(wrapper);
  g_rmdir(bin);
  g_free(wrapper);
  g_free(log);
  g_free(bin);
  return calls;
}

/* Every git status in calls (git_calls_end) runs with --no-optional-locks, and there is one at least. */
static inline void assert_status_without_locks(const char *calls)
{
  char **lines = g_strsplit(calls, "\n", -1);
  int statuses = 0;

  for (char **line = lines; *line; line++)
    if (strstr(*line, " status ")) {
      statuses++;
      g_assert_nonnull(strstr(*line, "--no-optional-locks"));
    }
  g_assert_cmpint(statuses, >, 0);
  g_strfreev(lines);
}
