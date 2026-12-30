/*
 * Tests for reading the processes t-code runs (src/application/processes.c), GLib-only: a child and
 * its own child are found under this process with their owner, the grandchild through its parent;
 * CPU is measured from the second sample on; the signal goes only to the process started then.
 */
#define _DEFAULT_SOURCE
#include "application/processes.h"
#include "util.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#endif

/* The busy child, the parent of a sleeping one, and the busy one's name and command's start. Windows'
 * are cmd's: an MSYS sh forks and execs through processes of its own. */
#ifdef G_OS_WIN32
static const char *busy_argv[] = { "cmd", "/c", "for /l %i in (0,0,1) do @rem", NULL };
static const char *parent_argv[] = { "cmd", "/c", "ping -n 30 127.0.0.1 >nul", NULL };
static const char *sleep_argv[] = { "ping", "-n", "30", "127.0.0.1", NULL };
#define BUSY_NAME "cmd"
#define BUSY_COMMAND "cmd /c"
#else
static const char *busy_argv[] = { "sh", "-c", "while :; do :; done; :", NULL };
static const char *parent_argv[] = { "sh", "-c", "sleep 30; :", NULL }; /* ": " keeps sh from exec'ing sleep */
static const char *sleep_argv[] = { "sleep", "30", NULL };
#define BUSY_NAME "sh"
#define BUSY_COMMAND "sh -c while"
#endif

/* A spawned child's pid (a handle on Windows), and waiting for it to end. */
static int pid_of(GPid child)
{
#ifdef G_OS_WIN32
  return (int)GetProcessId(child);
#else
  return child;
#endif
}

static void reap(GPid child)
{
#ifdef G_OS_WIN32
  WaitForSingleObject(child, 10000);
#else
  waitpid(child, NULL, 0);
#endif
}

static const Proc *find(GPtrArray *procs, int pid)
{
  for (guint i = 0; i < procs->len; i++)
    if (((Proc *)g_ptr_array_index(procs, i))->pid == pid)
      return g_ptr_array_index(procs, i);
  return NULL;
}

/* pid's first child, once it has one. */
static int grandchild_of(int pid)
{
#ifdef G_OS_WIN32
  int found = 0;

  for (int i = 0; i < 200 && !found; i++) {
    GArray *children = win32_proc_children(pid);
    if (children->len)
      found = g_array_index(children, int, 0);
    g_array_unref(children);
    if (!found)
      g_usleep(10000);
  }
  return found;
#else
  char *path = g_strdup_printf("/proc/%d/task/%d/children", pid, pid), *text = NULL;
  int found = 0;

  for (int i = 0; i < 200 && !found; i++) {
    g_free(text);
    text = NULL;
    if (g_file_get_contents(path, &text, NULL, NULL))
      found = atoi(text);
    if (!found)
      g_usleep(10000);
  }
  g_free(text);
  g_free(path);
  return found;
#endif
}

static void test_processes_sample(void)
{
  GPid handle;
  GError *error = NULL;

  g_assert_true(g_spawn_async(NULL, (char **)busy_argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL,
                              NULL, &handle, &error));
  g_assert_no_error(error);
  int child = pid_of(handle);
  GHashTable *owners = procs_owners_new();
  procs_own(owners, child, PROC_PLUGIN, "Plugin: Busy");
  procs_own(owners, child, PROC_SERVER, "ignored: the first owner stays");
  ProcSampler *s = procs_sampler_new();

  GPtrArray *procs = procs_sample(s, getpid(), owners);
  const Proc *self = g_ptr_array_index(procs, 0), *p = find(procs, child);
  g_assert_cmpint(self->pid, ==, getpid());
  g_assert_cmpint(self->depth, ==, 0);
  g_assert_cmpint(self->owner->kind, ==, PROC_TCODE);
  g_assert_cmpstr(self->owner->label, ==, "t-code");
  g_assert_cmpuint(self->memory, >, 0);
  g_assert_cmpuint(self->rss, >, 0); /* PSS splits shared pages: never more than RSS by much */
#ifndef G_OS_WIN32                   /* Windows' is the private bytes, which may be out of the working set */
  g_assert_cmpuint(self->memory, <=, self->rss + self->rss / 10);
#endif
  g_assert_cmpint(self->threads, >=, 1);
  g_assert_nonnull(p);
  g_assert_cmpint(p->depth, ==, 1);
#ifndef G_OS_WIN32 /* Windows': GLib's spawn helper, gone already */
  g_assert_cmpint(p->ppid, ==, getpid());
#endif
  g_assert_cmpstr(p->owner->label, ==, "Plugin: Busy");
  g_assert_cmpstr(p->name, ==, BUSY_NAME);
  g_assert_true(g_str_has_prefix(p->command, BUSY_COMMAND));
  g_assert_cmpfloat(p->cpu, ==, 0); /* no sample before */
  g_ptr_array_unref(procs);

  g_usleep(300000);
  procs = procs_sample(s, getpid(), owners);
  p = find(procs, child);
  g_assert_nonnull(p);
  g_assert_cmpfloat(p->cpu, >, 20); /* a busy loop: near 100% of a core */
  guint64 start = p->start;
  g_ptr_array_unref(procs);

  g_assert_false(procs_signal(child, start + 1, SIGTERM)); /* another process's start time */
  g_assert_true(procs_signal(child, start, SIGTERM));
  reap(handle);
  g_spawn_close_pid(handle);
  g_assert_false(procs_signal(child, start, SIGTERM)); /* gone */

  procs = procs_sample(s, getpid(), owners);
  g_assert_null(find(procs, child));
  g_ptr_array_unref(procs);
  procs_sampler_free(s);
  g_hash_table_unref(owners);
}

/* A grandchild without an owner of its own belongs to its parent's; children of the root come by
 * owner kind, each followed by its descendants. */
static void test_processes_tree(void)
{
  GPid server_handle, plugin_handle;

  g_assert_true(g_spawn_async(NULL, (char **)sleep_argv, NULL,
                              G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL,
                              &server_handle, NULL));
  g_assert_true(g_spawn_async(NULL, (char **)parent_argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL,
                              NULL, &plugin_handle, NULL));
  int server = pid_of(server_handle), plugin = pid_of(plugin_handle);
  int helper = grandchild_of(plugin);
  g_assert_cmpint(helper, >, 0);
  GHashTable *owners = procs_owners_new();
  procs_own(owners, server, PROC_SERVER, "Language server: sleep");
  procs_own(owners, plugin, PROC_PLUGIN, "Plugin: Shell");
  ProcSampler *s = procs_sampler_new();
  GPtrArray *procs = procs_sample(s, getpid(), owners);

  const Proc *h = find(procs, helper);
  g_assert_nonnull(h);
  g_assert_cmpint(h->depth, ==, 2);
  g_assert_cmpstr(h->owner->label, ==, "Plugin: Shell");
  int at[3] = { -1, -1, -1 };
  for (guint i = 0; i < procs->len; i++) {
    int pid = ((Proc *)g_ptr_array_index(procs, i))->pid;
    if (pid == plugin)
      at[0] = (int)i;
    else if (pid == helper)
      at[1] = (int)i;
    else if (pid == server)
      at[2] = (int)i;
  }
  g_assert_cmpint(at[0], >, 0);
  g_assert_cmpint(at[1], ==, at[0] + 1); /* right under its parent */
  g_assert_cmpint(at[2], >, at[1]);      /* plugins before language servers */
  g_ptr_array_unref(procs);
  procs_sampler_free(s);
  g_hash_table_unref(owners);

  kill(helper, SIGKILL);
  kill(plugin, SIGKILL);
  kill(server, SIGKILL);
  reap(plugin_handle);
  reap(server_handle);
  g_spawn_close_pid(plugin_handle);
  g_spawn_close_pid(server_handle);
}

static void test_processes_format(void)
{
  char *text;

  text = procs_format_memory(512 * 1024);
  g_assert_cmpstr(text, ==, "512 KB");
  g_free(text);
  text = procs_format_memory(12 * 1024 * 1024 + 512 * 1024);
  g_assert_cmpstr(text, ==, "12.5 MB");
  g_free(text);
  text = procs_format_memory((guint64)3 * 1024 * 1024 * 1024);
  g_assert_cmpstr(text, ==, "3.00 GB");
  g_free(text);
}

#ifdef G_OS_WIN32
/* The folders a shortcut or Explorer starts t-code in are no project: Windows' own and those in it, and
 * the program's own folder (src/platform/win32.c) */
static void test_start_folder(void)
{
  const char *windows = g_getenv("SystemRoot");
  g_assert_nonnull(windows);
  char *system32 = g_build_filename(windows, "System32", NULL), *other = g_strconcat(windows, "Apps", NULL);
  char *backslashes = g_strdelimit(g_ascii_strup(system32, -1), "/", '\\');
  char *exe = g_file_read_link("/proc/self/exe", NULL), *bin = g_path_get_dirname(exe);
  char *below = g_build_filename(bin, "project", NULL);

  g_assert_true(win32_start_folder(windows));
  g_assert_true(win32_start_folder(system32));
  g_assert_true(win32_start_folder(backslashes)); /* C:\WINDOWS\SYSTEM32 */
  g_assert_true(win32_start_folder(bin));
  g_assert_false(win32_start_folder(other)); /* C:\WindowsApps: not inside C:\Windows */
  g_assert_false(win32_start_folder(below));
  g_assert_false(win32_start_folder(g_get_home_dir()));
  g_assert_false(win32_start_folder(NULL));
  g_free(system32);
  g_free(other);
  g_free(backslashes);
  g_free(exe);
  g_free(bin);
  g_free(below);
}

/* What GTK and GLib read as they start: GDK_DEBUG=dcomp, GDK_DISABLE=vulkan and no D-Bus, then gone again, so
 * the programs t-code starts do not get them; what the user set stays as it is, before and after. */
static void test_gpu_env(void)
{
  static const char *const names[] = { "GDK_DEBUG", "GDK_DISABLE", "DBUS_SESSION_BUS_ADDRESS" };

  for (guint i = 0; i < G_N_ELEMENTS(names); i++)
    g_unsetenv(names[i]);
  win32_gtk_env_init();
  g_assert_cmpstr(g_getenv("GDK_DEBUG"), ==, "dcomp");
  g_assert_cmpstr(g_getenv("GDK_DISABLE"), ==, "vulkan");
  g_assert_cmpstr(g_getenv("DBUS_SESSION_BUS_ADDRESS"), ==, "disabled:");
  win32_gtk_env_restore();
  for (guint i = 0; i < G_N_ELEMENTS(names); i++)
    g_assert_null(g_getenv(names[i]));

  g_setenv("GDK_DEBUG", "opengl", TRUE);
  g_setenv("GDK_DISABLE", "wgl", TRUE);
  g_setenv("DBUS_SESSION_BUS_ADDRESS", "tcp:host=localhost,port=1", TRUE);
  win32_gtk_env_init();
  win32_gtk_env_restore();
  g_assert_cmpstr(g_getenv("GDK_DEBUG"), ==, "opengl");
  g_assert_cmpstr(g_getenv("GDK_DISABLE"), ==, "wgl");
  g_assert_cmpstr(g_getenv("DBUS_SESSION_BUS_ADDRESS"), ==, "tcp:host=localhost,port=1");
  for (guint i = 0; i < G_N_ELEMENTS(names); i++)
    g_unsetenv(names[i]);
}
#endif

/* A process is as old as the time since it started; one that is gone has no age. */
static void test_age(void)
{
#ifdef G_OS_WIN32
  char *argv[] = { "ping", "-n", "30", "127.0.0.1", NULL };
#else
  char *argv[] = { "sleep", "30", NULL };
#endif
  GPid pid = 0;

  g_assert_true(
      g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, NULL));
  int id = pid_of(pid);
  g_assert_false(procs_older_than(id, 5));
  g_usleep(300000);
  g_assert_true(procs_older_than(id, 0.2));
  kill(id, SIGKILL);
  reap(pid);
  g_spawn_close_pid(pid);
  g_assert_false(procs_older_than(id, 0));
}

#ifdef G_OS_WIN32
/* A program is found as soon as it is started, while GLib's spawn helper may still be ending. */
static void test_just_started(void)
{
  for (int i = 0; i < 20; i++) {
    GPid handle;
    Win32Proc p = { 0 };
    gboolean found = FALSE;

    g_assert_true(g_spawn_async(NULL, (char **)sleep_argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL,
                                NULL, &handle, NULL));
    int child = pid_of(handle);
    g_assert_true(win32_proc_read(child, &p)); /* not in the last snapshot: takes a new one */
    g_free(p.name);
    GArray *children = win32_proc_children(getpid());
    for (guint c = 0; c < children->len; c++)
      found = found || g_array_index(children, int, c) == child;
    g_array_unref(children);
    TerminateProcess(handle, 1);
    reap(handle);
    g_spawn_close_pid(handle);
    g_assert_true(found);
  }
}
#endif

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
#ifdef G_OS_WIN32
  win32_job_init(); /* GLib's spawn helper exits at once: its children are found through the job, as in t-code */
#endif
  g_test_add_func("/processes/sample", test_processes_sample);
  g_test_add_func("/processes/tree", test_processes_tree);
  g_test_add_func("/processes/format", test_processes_format);
  g_test_add_func("/processes/age", test_age);
#ifdef G_OS_WIN32
  g_test_add_func("/processes/just-started", test_just_started);
  g_test_add_func("/processes/start-folder", test_start_folder);
  g_test_add_func("/processes/gpu-env", test_gpu_env);
#endif
  return g_test_run();
}
