/*
 * Tests for ending the programs t-code started (src/application/children.c), GLib-only: a session
 * leader's helpers the way MATLAB has them (one in its own process group, one in a new session, one
 * orphaned) all end, while an unrelated process with the same name survives.
 */
#define _DEFAULT_SOURCE
#include "application/children.h"
#include "util.h"

#include <glib/gstdio.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#ifdef G_OS_WIN32
/* Windows has no sessions, process groups or fork: a leader's tree ends, its orphan included, while
 * an unrelated process with the same name survives. */
#include <windows.h>

static GPid start(const char *const *argv)
{
  GPid handle = NULL;
  GError *error = NULL;

  g_assert_true(g_spawn_async(NULL, (char **)argv, NULL,
                              G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL,
                              &handle, &error));
  g_assert_no_error(error);
  return handle;
}

static gboolean running(int pid)
{
  return kill(pid, 0) == 0;
}

static void wait_count(Children *c, int want)
{
  for (int i = 0; i < 200 && children_signal(c, 0) != want; i++)
    g_usleep(20000);
  g_assert_cmpint(children_signal(c, 0), ==, want);
}

static void test_children_end(void)
{
  const char *leader_argv[] = { "cmd", "/c", "ping -n 300 127.0.0.1 >nul", NULL };
  const char *stranger_argv[] = { "ping", "-n", "300", "127.0.0.1", NULL };
  GPid stranger = start(stranger_argv), leader = start(leader_argv);
  int leader_pid = (int)GetProcessId(leader), stranger_pid = (int)GetProcessId(stranger);

  Children *c = children_new(leader_pid);
  g_assert_nonnull(c);
  wait_count(c, 2); /* cmd and its ping, not the stranger */
  GArray *kids = win32_proc_children(leader_pid);
  g_assert_cmpuint(kids->len, ==, 1);
  int helper = g_array_index(kids, int, 0);
  g_array_unref(kids);

  /* the leader goes first: its orphaned ping is still known */
  TerminateProcess(leader, 1);
  WaitForSingleObject(leader, 10000);
  wait_count(c, 1);

  children_signal(c, SIGTERM);
  for (int tries = 0; tries < 200 && running(helper); tries++)
    g_usleep(20000);
  g_assert_false(running(helper));
  g_assert_cmpint(children_signal(c, 0), ==, 0);
  g_assert_true(running(stranger_pid));

  TerminateProcess(stranger, 1);
  WaitForSingleObject(stranger, 10000);
  g_spawn_close_pid(leader);
  g_spawn_close_pid(stranger);
  children_free(c);
}

static void test_children_none(void)
{
  const char *argv[] = { "cmd", "/c", "exit", NULL };
  GPid gone = start(argv);
  int pid = (int)GetProcessId(gone);

  WaitForSingleObject(gone, 10000);
  g_assert_null(children_new(0));
  g_assert_null(children_new(pid));
  g_spawn_close_pid(gone);
  children_free(NULL);
}

/* A program that never runs (suspended), as a child of parent (NULL: this program). */
static HANDLE sleeper_of(wchar_t *line, HANDLE parent)
{
  STARTUPINFOEXW si = { .StartupInfo.cb = sizeof si };
  PROCESS_INFORMATION pi;
  SIZE_T size = 0;

  InitializeProcThreadAttributeList(NULL, 1, 0, &size);
  si.lpAttributeList = g_malloc(size);
  g_assert_true(InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size));
  if (parent)
    g_assert_true(UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &parent,
                                            sizeof parent, NULL, NULL));
  g_assert_true(CreateProcessW(NULL, line, NULL, NULL, FALSE,
                               CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
                               &si.StartupInfo, &pi));
  DeleteProcThreadAttributeList(si.lpAttributeList);
  g_free(si.lpAttributeList);
  CloseHandle(pi.hThread);
  return pi.hProcess;
}

static HANDLE sleeper(HANDLE parent)
{
  wchar_t line[] = L"ping -n 300 127.0.0.1";

  return sleeper_of(line, parent);
}

static void end_sleeper(HANDLE process)
{
  TerminateProcess(process, 1);
  WaitForSingleObject(process, 10000);
  CloseHandle(process);
}

/* A copy of ping named root/sub/bash.exe, started suspended. */
static HANDLE bash_sleeper(const char *root, const char *sub, HANDLE parent)
{
  char *dir = g_build_filename(root, sub, NULL), *exe = g_build_filename(dir, "bash.exe", NULL);
  char *ping = g_build_filename(g_getenv("SYSTEMROOT"), "System32", "PING.EXE", NULL), *bytes;
  char *line = g_strdup_printf("\"%s\"", exe);
  gsize length;

  g_mkdir_with_parents(dir, 0755);
  if (!g_file_test(exe, G_FILE_TEST_EXISTS)) {
    g_assert_true(g_file_get_contents(ping, &bytes, &length, NULL));
    g_assert_true(g_file_set_contents(exe, bytes, (gssize)length, NULL));
    g_free(bytes);
  }
  wchar_t *wide = g_utf8_to_utf16(line, -1, NULL, NULL, NULL);
  HANDLE process = sleeper_of(wide, parent);
  g_free(wide);
  g_free(line);
  g_free(ping);
  g_free(exe);
  g_free(dir);
  return process;
}

/* Git for Windows' bin/bash.exe starts usr/bin/bash.exe: that one is the shell, no program run in it. A bash
 * typed into a shell is a program. */
static void test_shell_behind(void)
{
  char *root = g_dir_make_tmp("t-code-shell-XXXXXX", NULL);
  HANDLE starter = bash_sleeper(root, "bin", NULL);
  int pid = (int)GetProcessId(starter);

  g_assert_cmpint(win32_shell_behind(pid), ==, pid); /* it has started nothing yet */
  HANDLE shell = bash_sleeper(root, "usr/bin", starter);
  int real = (int)GetProcessId(shell);
  g_assert_cmpint(win32_shell_behind(pid), ==, real);
  g_assert_cmpint(win32_first_child(real), ==, 0);
  HANDLE typed = bash_sleeper(root, "usr/bin", shell);
  g_assert_cmpint(win32_shell_behind(real), ==, real);
  g_assert_cmpint(win32_first_child(win32_shell_behind(pid)), ==, (int)GetProcessId(typed));

  end_sleeper(typed);
  end_sleeper(shell);
  end_sleeper(starter);
  const char *left[] = { "bin/bash.exe", "bin", "usr/bin/bash.exe", "usr/bin", "usr", "" };
  for (gsize i = 0; i < G_N_ELEMENTS(left); i++) {
    char *path = g_build_filename(root, left[i], NULL);
    g_assert_cmpint(g_remove(path), ==, 0);
    g_free(path);
  }
  g_free(root);
}

/* What bash started shows as the program it runs: a program of MSYS2's own, which is no child of it, and one of
 * Windows, which a copy of bash waits for. */
static void test_shell_program(gconstpointer data)
{
  const char *const *bashes =
      (const char *[]){ "C:/msys64/usr/bin/bash.exe", "C:/Program Files/Git/bin/bash.exe", NULL };
  const char *const *command = data; /* what it runs, and its name */
  int tried = 0;

  for (; *bashes; bashes++) {
    if (!g_file_test(*bashes, G_FILE_TEST_EXISTS))
      continue;
    char *text = g_strdup_printf("\"%s\" --noprofile --norc -c \"%s; true\"", *bashes, command[0]);
    wchar_t *wide = g_utf8_to_utf16(text, -1, NULL, NULL, NULL);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    Win32Proc found = { 0 };
    int program = 0;
    g_assert_true(CreateProcessW(NULL, wide, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi));
    for (int i = 0; i < 400 && g_strcmp0(found.name, command[1]) != 0; i++) {
      g_usleep(50000);
      g_clear_pointer(&found.name, g_free);
      program = win32_shell_program((int)pi.dwProcessId);
      if (program && !win32_proc_read(program, &found))
        found.name = NULL;
    }
    g_assert_cmpstr(found.name, ==, command[1]);
    g_free(found.name);
    kill(program, SIGTERM);
    g_assert_cmpint(WaitForSingleObject(pi.hProcess, 10000), ==, WAIT_OBJECT_0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    g_free(wide);
    g_free(text);
    tried++;
  }
  if (!tried)
    g_test_skip("no MSYS2 or Git bash here");
}

static DWORD WINAPI no_work(void *data G_GNUC_UNUSED)
{
  return 0;
}

enum { PARENTS = 32 };

static int index_of(const DWORD *pids, DWORD pid)
{
  for (int i = 0; i < PARENTS; i++)
    if (pids[i] == pid)
      return i;
  return -1;
}

/* An ended program's pid goes to a new process: what the ended one had started is not the new one's child,
 * and lives on when that one is ended. Threads take their ids from where processes take their pids, the
 * longest free first: short threads bring the ended programs' turn soon. */
static void test_children_reused_pid(void)
{
  HANDLE parents[PARENTS], orphans[PARENTS], new = NULL;
  DWORD pids[PARENTS];
  int hit = -1;

  for (int i = 0; i < PARENTS; i++) {
    parents[i] = sleeper(NULL);
    pids[i] = GetProcessId(parents[i]);
    orphans[i] = sleeper(parents[i]);
  }
  g_assert_cmpint(win32_first_child((int)pids[0]), ==, (int)GetProcessId(orphans[0]));
  for (int i = 0; i < PARENTS; i++)
    end_sleeper(parents[i]);

  gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (hit < 0 && g_get_monotonic_time() < end) {
    DWORD id = 0;
    HANDLE thread = CreateThread(NULL, 0, no_work, NULL, 0, &id);
    g_assert_nonnull(thread);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    if (index_of(pids, id) < 0)
      continue;
    new = sleeper(NULL);
    hit = index_of(pids, GetProcessId(new));
    if (hit < 0)
      end_sleeper(new);
  }
  int child = hit < 0 ? 0 : win32_first_child((int)pids[hit]);
  if (hit >= 0 && child == 0) { /* else not ended: another program's processes would go too */
    win32_kill_tree((int)pids[hit]);
    g_assert_cmpint(WaitForSingleObject(new, 10000), ==, WAIT_OBJECT_0);
    g_assert_cmpint(WaitForSingleObject(orphans[hit], 200), ==, WAIT_TIMEOUT);
  }
  if (new && hit >= 0)
    end_sleeper(new);
  for (int i = 0; i < PARENTS; i++)
    end_sleeper(orphans[i]);
  g_assert_cmpint(child, ==, 0);
  if (hit < 0)
    g_test_skip("Windows did not give a pid out again");
}
#else
#include <sys/wait.h>

static void sleep_forever(void)
{
  execlp("sleep", "sleep", "300", (char *)NULL);
  _exit(127);
}

/* The leader: a new session, then its helpers; it writes their pids to fd and becomes "sleep". */
static void leader_main(int fd)
{
  pid_t pids[3];

  setsid();
  if ((pids[0] = fork()) == 0) { /* its own process group, like MATLABWindow */
    setpgid(0, 0);
    sleep_forever();
  }
  if ((pids[1] = fork()) == 0) { /* a new session: found as a descendant */
    setsid();
    sleep_forever();
  }
  int pair[2];
  if (pipe(pair) != 0)
    _exit(1);
  if (fork() == 0) { /* exits at once: its child is orphaned, still in the session */
    pid_t orphan = fork();
    if (orphan == 0)
      sleep_forever();
    if (write(pair[1], &orphan, sizeof orphan) != sizeof orphan)
      _exit(1);
    _exit(0);
  }
  if (read(pair[0], &pids[2], sizeof pids[2]) != sizeof pids[2])
    _exit(1);
  wait(NULL);
  if (write(fd, pids, sizeof pids) != sizeof pids)
    _exit(1);
  close(fd);
  sleep_forever();
}

static gboolean running(pid_t pid)
{
  char path[64], *text = NULL;
  gboolean alive;

  snprintf(path, sizeof path, "/proc/%d/stat", pid);
  if (!g_file_get_contents(path, &text, NULL, NULL))
    return FALSE;
  alive = !strstr(text, ") Z ");
  g_free(text);
  return alive;
}

static void wait_count(Children *c, int want)
{
  for (int i = 0; i < 200 && children_signal(c, 0) != want; i++)
    g_usleep(20000);
  g_assert_cmpint(children_signal(c, 0), ==, want);
}

static void test_children_end(void)
{
  int pair[2];
  pid_t helpers[3], stranger, leader;

  g_assert_cmpint(pipe(pair), ==, 0);
  if ((stranger = fork()) == 0) {
    setsid();
    sleep_forever();
  }
  if ((leader = fork()) == 0)
    leader_main(pair[1]);
  close(pair[1]);
  g_assert_cmpint(read(pair[0], helpers, sizeof helpers), ==, sizeof helpers);
  close(pair[0]);

  Children *c = children_new(leader);
  g_assert_nonnull(c);
  wait_count(c, 4); /* the leader and its three helpers, not the stranger */

  /* the leader goes first: the helper that left the session is still known */
  kill(leader, SIGKILL);
  waitpid(leader, NULL, 0);
  wait_count(c, 3);

  children_signal(c, SIGTERM);
  for (int i = 0; i < 3; i++)
    for (int tries = 0; tries < 200 && running(helpers[i]); tries++)
      g_usleep(20000);
  for (int i = 0; i < 3; i++)
    g_assert_false(running(helpers[i]));
  g_assert_cmpint(children_signal(c, 0), ==, 0);
  g_assert_true(running(stranger));

  kill(stranger, SIGKILL);
  waitpid(stranger, NULL, 0);
  children_free(c);
}

/* Nothing to end: no process, or one that is not running. */
static void test_children_none(void)
{
  pid_t gone = fork();

  if (gone == 0)
    _exit(0);
  waitpid(gone, NULL, 0);
  g_assert_null(children_new(0));
  g_assert_null(children_new(gone));
  children_free(NULL);
}

#endif

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
#ifdef G_OS_WIN32
  win32_job_init(); /* as t-code does: what GLib's spawn helper started stays in reach */
#endif
  g_test_add_func("/children/end", test_children_end);
  g_test_add_func("/children/none", test_children_none);
#ifdef G_OS_WIN32
  g_test_add_func("/children/reused-pid", test_children_reused_pid);
  g_test_add_func("/children/shell-behind", test_shell_behind);
  static const char *const own[] = { "/usr/bin/sleep 300", "sleep" };
  static const char *const windows[] = { "ping -n 300 127.0.0.1", "PING" };
  g_test_add_data_func("/children/shell-program", own, test_shell_program);
  g_test_add_data_func("/children/shell-program-windows", windows, test_shell_program);
#endif
  return g_test_run();
}
