/*
 * Tests for ending the programs t-code started (src/application/children.c), GLib-only: a session
 * leader's helpers the way MATLAB has them (one in its own process group, one in a new session, one
 * orphaned) all end, while an unrelated process with the same name survives.
 */
#define _DEFAULT_SOURCE
#include "application/children.h"
#include "util.h"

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

/* A ping that never runs (suspended), as a child of parent (NULL: this program). */
static HANDLE sleeper(HANDLE parent)
{
  STARTUPINFOEXW si = { .StartupInfo.cb = sizeof si };
  PROCESS_INFORMATION pi;
  wchar_t line[] = L"ping -n 300 127.0.0.1";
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

static void end_sleeper(HANDLE process)
{
  TerminateProcess(process, 1);
  WaitForSingleObject(process, 10000);
  CloseHandle(process);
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
#endif
  return g_test_run();
}
