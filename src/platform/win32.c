/*
 * Processes on Windows (see win32.h): a process's tree read from a Toolhelp snapshot, ended with
 * TerminateProcess.
 */
#include <glib.h>
#ifdef G_OS_WIN32

#include "platform/win32.h"

#include <windows.h>
#include <tlhelp32.h>

/* pid's descendants, children before their own children, in out (pids). */
static void add_descendants(HANDLE snap, DWORD pid, GArray *out, int depth)
{
  PROCESSENTRY32W e = { .dwSize = sizeof e };

  if (depth > 64 || !Process32FirstW(snap, &e))
    return;
  GArray *children = g_array_new(FALSE, FALSE, sizeof(DWORD));
  do {
    /* a console host ends with its console process: the shell keeps its own */
    if (e.th32ParentProcessID == pid && e.th32ProcessID != pid && _wcsicmp(e.szExeFile, L"conhost.exe") != 0)
      g_array_append_val(children, e.th32ProcessID);
  } while (Process32NextW(snap, &e));
  for (guint i = 0; i < children->len; i++) {
    DWORD child = g_array_index(children, DWORD, i);
    g_array_append_val(out, child);
    add_descendants(snap, child, out, depth + 1);
  }
  g_array_unref(children);
}

static gboolean end_process(DWORD pid)
{
  HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
  if (!h)
    return FALSE;
  BOOL ok = TerminateProcess(h, 1);
  CloseHandle(h);
  return ok;
}

static void kill_descendants(DWORD pid)
{
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return;
  GArray *all = g_array_new(FALSE, FALSE, sizeof(DWORD));
  add_descendants(snap, pid, all, 0);
  CloseHandle(snap);
  for (guint i = all->len; i-- > 0;) /* the deepest first, so none starts a new one meanwhile */
    end_process(g_array_index(all, DWORD, i));
  g_array_unref(all);
}

int win32_first_child(int pid)
{
  HANDLE snap = pid > 0 ? CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) : INVALID_HANDLE_VALUE;
  PROCESSENTRY32W e = { .dwSize = sizeof e };
  int found = 0;

  if (snap == INVALID_HANDLE_VALUE)
    return 0;
  for (BOOL more = Process32FirstW(snap, &e); more && !found; more = Process32NextW(snap, &e))
    if (e.th32ParentProcessID == (DWORD)pid && _wcsicmp(e.szExeFile, L"conhost.exe") != 0)
      found = (int)e.th32ProcessID;
  CloseHandle(snap);
  return found;
}

void win32_kill_children(int pid)
{
  if (pid > 0)
    kill_descendants((DWORD)pid);
}

void win32_kill_tree(int pid)
{
  if (pid <= 0)
    return;
  kill_descendants((DWORD)pid);
  end_process((DWORD)pid);
}

static gboolean running(DWORD pid)
{
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  DWORD code = 0;
  gboolean alive = h && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  if (h)
    CloseHandle(h);
  return alive;
}

int win32_kill(intptr_t pid, int sig)
{
  DWORD id = (DWORD)(pid < 0 ? -pid : pid);

  if (id == 0 || id == GetCurrentProcessId())
    return -1;
  if (sig == 0)
    return running(id) ? 0 : -1;
  if (sig == SIGCONT || sig == SIGSTOP || sig == SIGCHLD || sig == SIGUSR1 || sig == SIGUSR2)
    return 0;
  if (!running(id))
    return -1;
  win32_kill_tree((int)id);
  return 0;
}

/* Paths ------------------------------------------------------------------------------------------ */

char *win32_slashes(char *path)
{
  for (char *p = path; p && *p; p++)
    if (*p == '\\')
      *p = '/';
  return path;
}

/* GLib's directories live for good and are asked for often: each gets one copy with '/'. */
const char *win32_dir_slashes(const char *dir)
{
  static GHashTable *copies;
  static GMutex lock;

  if (!dir)
    return NULL;
  g_mutex_lock(&lock);
  if (!copies)
    copies = g_hash_table_new(g_str_hash, g_str_equal);
  const char *copy = g_hash_table_lookup(copies, dir);
  if (!copy) {
    copy = win32_slashes(g_strdup(dir));
    g_hash_table_insert(copies, (gpointer)dir, (gpointer)copy);
  }
  g_mutex_unlock(&lock);
  return copy;
}

/* POSIX calls ------------------------------------------------------------------------------------ */

#undef sigaction
#undef flock
#undef pwrite
#undef dprintf
#undef fcntl
#undef realpath

#include <errno.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* signal() under sigaction's names: the flags are left out (a handler stays set, as SA_NODEFER
 * leaves it on Windows anyway). */
int win32_sigaction(int sig, const struct sigaction *act, struct sigaction *old)
{
  void (*previous)(int) = act ? signal(sig, act->sa_handler) : signal(sig, SIG_DFL);

  if (!act) /* only asked: put it back */
    signal(sig, previous);
  if (previous == SIG_ERR)
    return -1;
  if (old) {
    old->sa_handler = previous;
    old->sa_mask = 0;
    old->sa_flags = 0;
  }
  return 0;
}

int win32_flock(int fd, int op)
{
  HANDLE h = (HANDLE)_get_osfhandle(fd);
  OVERLAPPED at = { 0 };

  if (h == INVALID_HANDLE_VALUE)
    return -1;
  if (op & LOCK_UN)
    return UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &at) ? 0 : -1;
  DWORD flags = (op & LOCK_EX ? LOCKFILE_EXCLUSIVE_LOCK : 0) | (op & LOCK_NB ? LOCKFILE_FAIL_IMMEDIATELY : 0);
  return LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &at) ? 0 : -1;
}

/* Writes at offset and leaves the file's position where it was. */
long long win32_pwrite(int fd, const void *buf, size_t n, long long offset)
{
  long long here = _lseeki64(fd, 0, SEEK_CUR);

  if (here < 0 || _lseeki64(fd, offset, SEEK_SET) < 0)
    return -1;
  int done = _write(fd, buf, (unsigned)n);
  _lseeki64(fd, here, SEEK_SET);
  return done;
}

int win32_dprintf(int fd, const char *format, ...)
{
  va_list args;

  va_start(args, format);
  char *text = g_strdup_vprintf(format, args);
  va_end(args);
  int n = _write(fd, text, (unsigned)strlen(text));
  g_free(text);
  return n;
}

int win32_fcntl(int fd, int cmd, ...)
{
  if (cmd == F_DUPFD_CLOEXEC)
    return _dup(fd);
  return cmd == F_GETFD || cmd == F_SETFD || cmd == F_GETFL || cmd == F_SETFL ? 0 : -1;
}

/* The absolute path of a file that exists, with / between its parts like the rest of t-code's paths. */
char *win32_realpath(const char *path, char *resolved)
{
  wchar_t *wide = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
  wchar_t full[MAX_PATH * 4];
  DWORD n = wide ? GetFullPathNameW(wide, G_N_ELEMENTS(full), full, NULL) : 0;

  g_free(wide);
  if (n == 0 || n >= G_N_ELEMENTS(full) || GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) {
    errno = ENOENT;
    return NULL;
  }
  char *utf8 = g_utf16_to_utf8(full, -1, NULL, NULL, NULL);
  if (!utf8)
    return NULL;
  for (char *p = utf8; *p; p++)
    if (*p == '\\')
      *p = '/';
  if (resolved) {
    g_strlcpy(resolved, utf8, MAX_PATH);
    g_free(utf8);
    return resolved;
  }
  char *out = strdup(utf8); /* freed with free(), as realpath's is */
  g_free(utf8);
  return out;
}

#endif /* G_OS_WIN32 */
