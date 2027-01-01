/*
 * Processes on Windows (see win32.h): a process's tree read from a Toolhelp snapshot, ended with
 * TerminateProcess.
 */
#include <glib.h>
#ifdef G_OS_WIN32

#include "platform/win32.h"

#include <windows.h>
#include <tlhelp32.h>

/* When the process started; 0 when it cannot be read. */
static ULONGLONG start_time(HANDLE process)
{
  FILETIME created, exited, kernel, user;

  if (!process || !GetProcessTimes(process, &created, &exited, &kernel, &user))
    return 0;
  return ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
}

/* e's process, opened, when it is a child of pid, which started at since; else NULL. Windows gives an ended
 * process's pid to a new one, but its children keep naming it as their parent: those started before the new
 * one and are any program at all. A console host is left out: it ends with its console process, and the
 * shell keeps its own. */
static HANDLE open_child(const PROCESSENTRY32W *e, DWORD pid, ULONGLONG since, DWORD access)
{
  if (since == 0 || e->th32ParentProcessID != pid || e->th32ProcessID == pid ||
      _wcsicmp(e->szExeFile, L"conhost.exe") == 0)
    return NULL;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | access, FALSE, e->th32ProcessID);
  if (h && start_time(h) < since) {
    CloseHandle(h);
    h = NULL;
  }
  return h;
}

/* The descendants of pid, which started at since, children before their own children, in out: open handles,
 * so that no pid of theirs goes to another process meanwhile. */
static void add_descendants(HANDLE snap, DWORD pid, ULONGLONG since, GArray *out, int depth)
{
  PROCESSENTRY32W e = { .dwSize = sizeof e };

  if (depth > 64 || !Process32FirstW(snap, &e))
    return;
  GArray *children = g_array_new(FALSE, FALSE, sizeof(HANDLE));
  do {
    HANDLE h = open_child(&e, pid, since, PROCESS_TERMINATE);
    if (h)
      g_array_append_val(children, h);
  } while (Process32NextW(snap, &e));
  for (guint i = 0; i < children->len; i++) {
    HANDLE child = g_array_index(children, HANDLE, i);
    g_array_append_val(out, child);
    add_descendants(snap, GetProcessId(child), start_time(child), out, depth + 1);
  }
  g_array_unref(children);
}

static void kill_descendants(DWORD pid)
{
  HANDLE parent = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  HANDLE snap = parent ? CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) : INVALID_HANDLE_VALUE;

  if (snap != INVALID_HANDLE_VALUE) {
    GArray *all = g_array_new(FALSE, FALSE, sizeof(HANDLE));
    add_descendants(snap, pid, start_time(parent), all, 0);
    CloseHandle(snap);
    for (guint i = all->len; i-- > 0;) { /* the deepest first, so none starts a new one meanwhile */
      HANDLE h = g_array_index(all, HANDLE, i);
      TerminateProcess(h, 1);
      CloseHandle(h);
    }
    g_array_unref(all);
  }
  if (parent)
    CloseHandle(parent);
}

static void end_process(DWORD pid)
{
  HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);

  if (h) {
    TerminateProcess(h, 1);
    CloseHandle(h);
  }
}

/* Reading processes ------------------------------------------------------------------------------ */

#include <psapi.h>
#include <string.h>

typedef struct {
  DWORD ppid, threads;
  char *name;
} Entry;

static void entry_free(gpointer data)
{
  Entry *e = data;

  g_free(e->name);
  g_free(e);
}

/* Every process (pid -> Entry *) from one Toolhelp snapshot, taken again when it is over 200 ms old (or
 * fresh is set): the Process Monitor reads each process and its children, all from the same moment. */
static GHashTable *snapshot(gboolean fresh)
{
  /* one per thread: the Process Monitor reads its first look in a thread of its own */
  static thread_local GHashTable *table;
  static thread_local gint64 taken;
  gint64 now = g_get_monotonic_time();

  if (table && !fresh && now - taken < 200 * 1000)
    return table;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return table;
  g_clear_pointer(&table, g_hash_table_unref);
  table = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, entry_free);
  PROCESSENTRY32W pe = { .dwSize = sizeof pe };
  for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
    Entry *e = g_new(Entry, 1);
    e->ppid = pe.th32ParentProcessID;
    e->threads = pe.cntThreads;
    e->name = g_utf16_to_utf8((const gunichar2 *)pe.szExeFile, -1, NULL, NULL, NULL);
    if (e->name && strlen(e->name) > 4 && g_ascii_strcasecmp(e->name + strlen(e->name) - 4, ".exe") == 0)
      e->name[strlen(e->name) - 4] = '\0';
    g_hash_table_insert(table, GINT_TO_POINTER((int)pe.th32ProcessID), e);
  }
  CloseHandle(snap);
  taken = now;
  return table;
}

static unsigned long long hundredths(FILETIME t)
{
  return (((unsigned long long)t.dwHighDateTime << 32) | t.dwLowDateTime) / 100000;
}

int win32_proc_read(int pid, Win32Proc *out)
{
  HANDLE h = pid > 0 ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid) : NULL;
  FILETIME created, exited, kernel, user;
  DWORD code = 0;

  if (!h)
    return FALSE;
  gboolean ok = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  GHashTable *table = ok ? snapshot(FALSE) : NULL;
  Entry *e = table ? g_hash_table_lookup(table, GINT_TO_POINTER(pid)) : NULL;
  /* started since the snapshot (a terminal's program, read as it starts, 200 ms after another): its
   * Children were never made, and t-code left it running as it closed */
  if (ok && !e && (table = snapshot(TRUE)))
    e = g_hash_table_lookup(table, GINT_TO_POINTER(pid));
  ok = ok && e && GetProcessTimes(h, &created, &exited, &kernel, &user);
  if (ok) {
    PROCESS_MEMORY_COUNTERS_EX mem = { .cb = sizeof mem };
    out->pid = pid;
    out->ppid = (int)e->ppid;
    out->threads = (int)e->threads;
    out->start = hundredths(created);
    out->used = hundredths(kernel) + hundredths(user);
    gboolean counted = K32GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS *)&mem, sizeof mem);
    out->rss = counted ? mem.WorkingSetSize : 0;
    out->private_bytes = counted ? mem.PrivateUsage : 0;
    out->name = g_strdup(e->name ? e->name : "?");
  }
  CloseHandle(h);
  return ok;
}

static HANDLE job;

void win32_job_init(void)
{
  job = CreateJobObjectW(NULL, NULL);
  if (job && !AssignProcessToJobObject(job, GetCurrentProcess())) {
    CloseHandle(job);
    job = NULL;
  }
}

/* The pids in t-code's job (t-code among them), NULL without one. */
static GHashTable *job_members(void)
{
  if (!job)
    return NULL;
  DWORD room = 1024;
  JOBOBJECT_BASIC_PROCESS_ID_LIST *list = NULL;
  for (int tries = 0; tries < 4; tries++, room *= 4) {
    DWORD size = sizeof *list + room * sizeof(ULONG_PTR);
    g_free(list);
    list = g_malloc0(size);
    if (QueryInformationJobObject(job, JobObjectBasicProcessIdList, list, size, NULL) ||
        GetLastError() != ERROR_MORE_DATA)
      break;
  }
  GHashTable *members = g_hash_table_new(g_direct_hash, g_direct_equal);
  for (DWORD i = 0; i < list->NumberOfProcessIdsInList; i++)
    g_hash_table_add(members, GINT_TO_POINTER((int)list->ProcessIdList[i]));
  g_free(list);
  return members;
}

/* GLib's spawn helper (gspawn-win64-helper, -console): it starts the program and exits at once. */
static gboolean is_spawn_helper(const Entry *e)
{
  return e && e->name && g_ascii_strncasecmp(e->name, "gspawn-win", 10) == 0;
}

/* A process whose parent's pid was taken by a newer process is not that one's child: it started
 * before it. What GLib started is the child of GLib's spawn helper: while the helper runs it is left out
 * and its children are pid's (it may be gone before the caller asks for them); once it is gone, they are
 * those in t-code's job whose parent is not. */
GArray *win32_proc_children(int pid)
{
  GArray *pids = g_array_new(FALSE, FALSE, sizeof(int));
  GHashTable *table = snapshot(FALSE);
  Win32Proc parent = { 0 };
  GHashTableIter iter;
  gpointer key, value;

  if (!table)
    return pids;
  g_hash_table_ref(table); /* reading a process may take a new snapshot, which frees the last one */
  if (!win32_proc_read(pid, &parent)) {
    g_hash_table_unref(table);
    return pids;
  }
  g_free(parent.name);
  GHashTable *members = pid == (int)GetCurrentProcessId() ? job_members() : NULL;
  g_hash_table_iter_init(&iter, table);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    Entry *e = value;
    int child = GPOINTER_TO_INT(key);
    Win32Proc c = { 0 };
    gboolean orphan = members && g_hash_table_contains(members, key) &&
                      !g_hash_table_contains(members, GINT_TO_POINTER((int)e->ppid));
    Entry *from = g_hash_table_lookup(table, GINT_TO_POINTER((int)e->ppid));
    gboolean spawned = is_spawn_helper(from) && (int)from->ppid == pid;
    if (((int)e->ppid != pid && !orphan && !spawned) || child == pid || is_spawn_helper(e) ||
        (e->name && g_ascii_strcasecmp(e->name, "conhost") == 0))
      continue;
    if (win32_proc_read(child, &c) && c.start >= parent.start)
      g_array_append_val(pids, child);
    g_free(c.name);
  }
  if (members)
    g_hash_table_unref(members);
  g_hash_table_unref(table);
  return pids;
}

typedef struct {
  USHORT Length, MaximumLength;
  PWSTR Buffer;
} UNICODE_STRING_LIKE;

/* The command line through NtQueryInformationProcess (ProcessCommandLineInformation, Windows 8.1 and
 * later), which needs no more access than reading the process's times. */
char *win32_proc_command(int pid)
{
  typedef LONG(NTAPI * Query)(HANDLE, ULONG, PVOID, ULONG, PULONG);
  static Query query;
  static gboolean looked;

  if (!looked) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    query = ntdll ? (Query)(void *)GetProcAddress(ntdll, "NtQueryInformationProcess") : NULL;
    looked = TRUE;
  }
  HANDLE h = query ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid) : NULL;
  if (!h)
    return NULL;
  ULONG size = 0;
  char *text = NULL;
  query(h, 60, NULL, 0, &size);
  if (size > 0 && size < 1024 * 1024) {
    guint8 *buf = g_malloc0(size);
    if (query(h, 60, buf, size, &size) >= 0) {
      /* a UNICODE_STRING: its length in bytes, then a pointer to the text right after it */
      const UNICODE_STRING_LIKE *us = (const UNICODE_STRING_LIKE *)buf;
      if (us->Buffer && us->Length > 0)
        text = g_utf16_to_utf8((const gunichar2 *)us->Buffer, us->Length / 2, NULL, NULL, NULL);
    }
    g_free(buf);
  }
  CloseHandle(h);
  return text;
}

/* The user a process runs as (its token's SID), copied; NULL when its token cannot be read. */
static PSID process_user(HANDLE process)
{
  HANDLE token;
  PSID sid = NULL;

  if (!OpenProcessToken(process, TOKEN_QUERY, &token))
    return NULL;
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, NULL, 0, &size);
  TOKEN_USER *user = size ? g_malloc(size) : NULL;
  if (user && GetTokenInformation(token, TokenUser, user, size, &size)) {
    DWORD length = GetLengthSid(user->User.Sid);
    sid = g_malloc(length);
    CopySid(length, sid, user->User.Sid);
  }
  g_free(user);
  CloseHandle(token);
  return sid;
}

GArray *win32_proc_mine(void)
{
  GArray *pids = g_array_new(FALSE, FALSE, sizeof(int));
  GHashTable *table = snapshot(FALSE);
  PSID me = process_user(GetCurrentProcess());
  DWORD session = 0;
  GHashTableIter iter;
  gpointer key, value;

  if (!table || !me) {
    g_free(me);
    return pids;
  }
  ProcessIdToSessionId(GetCurrentProcessId(), &session);
  g_hash_table_iter_init(&iter, table);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    int pid = GPOINTER_TO_INT(key);
    Entry *e = value;
    DWORD its = 0;
    if (pid <= 4 || (e->name && g_ascii_strcasecmp(e->name, "conhost") == 0) ||
        !ProcessIdToSessionId((DWORD)pid, &its) || its != session)
      continue;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    PSID sid = h ? process_user(h) : NULL;
    if (sid && EqualSid(sid, me))
      g_array_append_val(pids, pid);
    g_free(sid);
    if (h)
      CloseHandle(h);
  }
  g_free(me);
  return pids;
}

char *win32_proc_exe(int pid)
{
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
  wchar_t path[MAX_PATH * 4];
  DWORD length = G_N_ELEMENTS(path);
  char *exe = NULL;

  if (!h)
    return NULL;
  if (QueryFullProcessImageNameW(h, 0, path, &length))
    exe = g_utf16_to_utf8((const gunichar2 *)path, length, NULL, NULL, NULL);
  CloseHandle(h);
  return exe ? g_strdelimit(exe, "\\", '/') : NULL;
}

int win32_first_child(int pid)
{
  HANDLE parent = pid > 0 ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid) : NULL;
  HANDLE snap = parent ? CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) : INVALID_HANDLE_VALUE;
  PROCESSENTRY32W e = { .dwSize = sizeof e };
  int found = 0;

  if (snap != INVALID_HANDLE_VALUE) {
    ULONGLONG since = start_time(parent);
    for (BOOL more = Process32FirstW(snap, &e); more && !found; more = Process32NextW(snap, &e)) {
      HANDLE h = open_child(&e, (DWORD)pid, since, 0);
      if (h) {
        found = (int)e.th32ProcessID;
        CloseHandle(h);
      }
    }
    CloseHandle(snap);
  }
  if (parent)
    CloseHandle(parent);
  return found;
}

int win32_shell_behind(int pid)
{
  char *exe = win32_proc_exe(pid), *bin = exe ? strrchr(exe, '/') : NULL;
  int child = bin && bin - exe >= 4 && g_ascii_strncasecmp(bin - 4, "/bin", 4) == 0 ? win32_first_child(pid) : 0;
  char *behind = child ? win32_proc_exe(child) : NULL;
  char *real = behind ? g_strdup_printf("%.*s/usr/bin%s", (int)(bin - 4 - exe), exe, bin) : NULL;
  gboolean starter = real && g_ascii_strcasecmp(real, behind) == 0;

  g_free(real);
  g_free(behind);
  g_free(exe);
  return starter ? child : pid;
}

/* The console host of the process (NtQueryInformationProcess, ProcessConsoleHostProcess), 0 without one. */
static ULONG_PTR console_host(int pid)
{
  typedef LONG(WINAPI * Query)(HANDLE, int, void *, ULONG, ULONG *);
  static Query query;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
  ULONG_PTR host = 0;

  if (!query) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    query = ntdll ? (Query)(void *)GetProcAddress(ntdll, "NtQueryInformationProcess") : NULL;
  }
  if (h && (!query || query(h, 49, &host, sizeof host, NULL) < 0))
    host = 0;
  if (h)
    CloseHandle(h);
  return host & ~(ULONG_PTR)3; /* the low bits are flags */
}

/* A process in the shell's console besides it and pid. Not ssh-agent or gpg-agent: they stay when it closes. */
static int in_console_of(int shell, int pid)
{
  GHashTable *table = snapshot(FALSE);
  ULONG_PTR host = table ? console_host(shell) : 0;
  GHashTableIter iter;
  gpointer key, value;

  if (!host)
    return 0;
  g_hash_table_iter_init(&iter, table);
  while (g_hash_table_iter_next(&iter, &key, &value)) {
    int other = GPOINTER_TO_INT(key);
    Entry *e = value;
    if (other > 4 && other != shell && other != pid && other != (int)GetCurrentProcessId() && e->name &&
        g_ascii_strcasecmp(e->name, "conhost") != 0 && !g_str_has_suffix(e->name, "-agent") &&
        console_host(other) == host)
      return other;
  }
  return 0;
}

int win32_shell_program(int pid)
{
  int shell = win32_shell_behind(pid), child = win32_first_child(shell);
  char *exe = win32_proc_exe(shell), *child_exe = child ? win32_proc_exe(child) : NULL;

  if (!child && exe) {
    char *dir = g_path_get_dirname(exe);
    if (g_str_has_suffix(dir, "/usr/bin"))
      child = in_console_of(shell, pid);
    g_free(dir);
  } else if (g_strcmp0(exe, child_exe) == 0) { /* the copy of the shell that waits for a Windows program */
    int program = win32_first_child(child);
    child = program ? program : child;
  }
  g_free(child_exe);
  g_free(exe);
  return child;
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

  if (sig == 0) { /* is it there: ESRCH when not, as callers test */
    if (id != 0 && (id == GetCurrentProcessId() || running(id)))
      return 0;
    errno = ESRCH;
    return -1;
  }
  if (id == 0 || id == GetCurrentProcessId())
    return -1;
  if (sig == SIGCONT || sig == SIGSTOP || sig == SIGCHLD || sig == SIGUSR1 || sig == SIGUSR2)
    return 0;
  if (!running(id))
    return -1;
  win32_kill_tree((int)id);
  return 0;
}

/* Paths ------------------------------------------------------------------------------------------ */

/* Also the drive in capitals: language servers write file:///c:/..., Windows itself C:\... */
char *win32_slashes(char *path)
{
  if (path && g_ascii_isalpha(path[0]) && path[1] == ':')
    path[0] = g_ascii_toupper(path[0]);
  for (char *p = path; p && *p; p++)
    if (*p == '\\')
      *p = '/';
  return path;
}

#undef g_file_read_link
char *win32_read_link(const char *path, GError **error)
{
  if (g_strcmp0(path, "/proc/self/exe") == 0) {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(NULL, buf, G_N_ELEMENTS(buf));
    char *exe = n > 0 && n < G_N_ELEMENTS(buf) ? g_utf16_to_utf8((const gunichar2 *)buf, n, NULL, NULL, NULL) : NULL;
    if (!exe)
      g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_NOENT, "cannot find the program's own path");
    return win32_slashes(exe);
  }
  return win32_slashes(g_file_read_link(path, error));
}

/* dir is base or a folder inside it, both with '/' (Windows' names: letters in any case) */
static gboolean folder_within(const char *dir, const char *base)
{
  size_t n = strlen(base);
  while (n > 0 && base[n - 1] == '/')
    n--;
  return n > 0 && g_ascii_strncasecmp(dir, base, n) == 0 && (dir[n] == '\0' || dir[n] == '/');
}

gboolean win32_start_folder(const char *dir)
{
  wchar_t buf[MAX_PATH * 4];
  gboolean found = FALSE;
  if (!dir)
    return FALSE;
  char *own = g_strdup(dir);
  win32_slashes(own);
  UINT n = GetSystemWindowsDirectoryW(buf, G_N_ELEMENTS(buf));
  char *windows = n > 0 && n < G_N_ELEMENTS(buf) ? g_utf16_to_utf8((const gunichar2 *)buf, n, NULL, NULL, NULL) : NULL;
  if (windows)
    found = folder_within(own, win32_slashes(windows));
  char *exe = found ? NULL : win32_read_link("/proc/self/exe", NULL);
  if (exe) {
    char *bin = g_path_get_dirname(exe);
    found = g_ascii_strcasecmp(own, win32_slashes(bin)) == 0;
    g_free(bin);
  }
  g_free(exe);
  g_free(windows);
  g_free(own);
  return found;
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
#include <glib/gstdio.h>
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

/* The absolute path of a file that exists, its 8.3 short names spelled out, with / between its parts like
 * the rest of t-code's paths. */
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
  /* 8.3 names (C:/Users/UFUKDE~1) spelled out, as realpath gives a file's one name */
  n = GetLongPathNameW(full, full, G_N_ELEMENTS(full));
  if (n == 0 || n >= G_N_ELEMENTS(full)) {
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

char *win32_long_path(const char *path)
{
  char *real = win32_realpath(path, NULL), *out = g_strdup(real ? real : path);

  free(real);
  return out;
}

/* Programs and scripts ------------------------------------------------------------------------------ */

static char *first_existing(const char *const *paths)
{
  for (int i = 0; paths[i]; i++)
    if (g_file_test(paths[i], G_FILE_TEST_IS_EXECUTABLE))
      return g_strdup(paths[i]);
  return NULL;
}

/* A Path value of the registry's (REG_EXPAND_SZ: expanded), or NULL. */
static char *registry_path(HKEY root, const wchar_t *key)
{
  DWORD size = 0;
  char *path = NULL;

  if (RegGetValueW(root, key, L"Path", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, NULL, &size) != ERROR_SUCCESS ||
      !size)
    return NULL;
  wchar_t *value = g_malloc(size);
  if (RegGetValueW(root, key, L"Path", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, value, &size) == ERROR_SUCCESS)
    path = g_utf16_to_utf8(value, -1, NULL, NULL, NULL);
  g_free(value);
  return path;
}

/* An installer's folder as the registry gives it (its key's default value), with sub after it. */
static char *registry_folder(const wchar_t *key, const char *sub)
{
  wchar_t value[MAX_PATH];
  DWORD size = sizeof value;

  if (RegGetValueW(HKEY_LOCAL_MACHINE, key, NULL, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, value, &size) !=
      ERROR_SUCCESS)
    return NULL;
  char *dir = g_utf16_to_utf8(value, -1, NULL, NULL, NULL);
  char *folder = dir ? g_build_filename(dir, sub, NULL) : NULL;
  g_free(dir);
  return folder;
}

/* Not on t-code's PATH, a program may still be installed:
 * - in a folder put on PATH after t-code's environment was made (Explorer, which starts it, keeps the one
 *   of when the user logged in): the registry has the Path as it is now;
 * - where an installer leaves it off PATH unless asked: LLVM's clangd (its installer's default), MSYS2's
 *   clang tools. */
static char *find_installed(const char *name)
{
  char *now = NULL, *user = registry_path(HKEY_CURRENT_USER, L"Environment");
  char *machine =
      registry_path(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment");
  char *found = NULL;

  now = g_strjoin(";", machine ? machine : "", user ? user : "", NULL);
  char **dirs = g_strsplit(now, ";", -1);
  static const char *const extensions[] = { ".exe", ".cmd", ".bat", ".com" }; /* as PATHEXT has them */
  gboolean has_extension = strchr(name, '.') != NULL;
  for (char **dir = dirs; *dir && !found; dir++) {
    if (!**dir)
      continue;
    for (size_t e = 0; e < G_N_ELEMENTS(extensions) && !found; e++) {
      char *candidate = g_strconcat(*dir, "/", name, has_extension ? "" : extensions[e], NULL);
      if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR))
        found = g_steal_pointer(&candidate);
      g_free(candidate);
    }
  }
  g_strfreev(dirs);
  g_free(now);
  g_free(user);
  g_free(machine);
  if (found)
    return found;

  const char *program_files = g_getenv("ProgramFiles"), *program_files_x86 = g_getenv("ProgramFiles(x86)");
  char *folders[] = {
    registry_folder(L"SOFTWARE\\LLVM\\LLVM", "bin"),
    program_files ? g_build_filename(program_files, "LLVM", "bin", NULL) : NULL,
    program_files_x86 ? g_build_filename(program_files_x86, "LLVM", "bin", NULL) : NULL,
    g_strdup("C:/msys64/ucrt64/bin"),
    g_strdup("C:/msys64/clang64/bin"),
  };
  char *file = g_str_has_suffix(name, ".exe") ? g_strdup(name) : g_strconcat(name, ".exe", NULL);
  for (size_t i = 0; i < G_N_ELEMENTS(folders); i++) {
    char *candidate = folders[i] ? g_build_filename(folders[i], file, NULL) : NULL;
    if (!found && candidate && g_file_test(candidate, G_FILE_TEST_IS_EXECUTABLE))
      found = g_steal_pointer(&candidate);
    g_free(candidate);
    g_free(folders[i]);
  }
  g_free(file);
  return found;
}

char *win32_find_program(const char *name)
{
  static const char *const sh[] = { "C:/msys64/usr/bin/sh.exe", "C:/Program Files/Git/usr/bin/sh.exe",
                                    "C:/Program Files/Git/bin/sh.exe", NULL };
  static const char *const bash[] = { "C:/msys64/usr/bin/bash.exe", "C:/Program Files/Git/bin/bash.exe",
                                      "C:/Program Files/Git/usr/bin/bash.exe", NULL };
  static const char *const perl[] = { "C:/msys64/usr/bin/perl.exe", "C:/Program Files/Git/usr/bin/perl.exe", NULL };
  char *found;

  if (g_str_equal(name, "python3") || g_str_equal(name, "python")) {
    if ((found = g_find_program_in_path("py")))
      return found;
    found = g_find_program_in_path("python");
    if (found && strstr(found, "/WindowsApps/")) /* opens the Store when Python is not installed */
      g_clear_pointer(&found, g_free);
    return found;
  }
  if ((found = g_find_program_in_path(name)))
    return found;
  if (g_str_equal(name, "sh"))
    return first_existing(sh);
  if (g_str_equal(name, "bash"))
    return first_existing(bash);
  if (g_str_equal(name, "perl"))
    return first_existing(perl);
  return find_installed(name);
}

/* The output of a command line answer (--version) goes to the console t-code was started from, unless
 * it is redirected already. */
static void use_parent_console(void)
{
  if (!AttachConsole(ATTACH_PARENT_PROCESS))
    return;
  if (!GetStdHandle(STD_OUTPUT_HANDLE) || GetStdHandle(STD_OUTPUT_HANDLE) == INVALID_HANDLE_VALUE)
    (void)!freopen("CONOUT$", "w", stdout);
  if (!GetStdHandle(STD_ERROR_HANDLE) || GetStdHandle(STD_ERROR_HANDLE) == INVALID_HANDLE_VALUE)
    (void)!freopen("CONOUT$", "w", stderr);
}

/* AllocConsoleWithOptions (Windows 11 24H2 and later) and what it takes, declared here for older SDKs. */
typedef struct {
  int mode; /* 2: ALLOC_CONSOLE_MODE_NO_WINDOW */
  BOOL use_show_window;
  WORD show_window;
} AllocOptions;
typedef HRESULT(WINAPI *AllocConsoleWithOptionsFunc)(AllocOptions *options, int *result);

void win32_console_init(int argc, char **argv)
{
  for (int i = 1; i < argc; i++)
    if (g_str_equal(argv[i], "--version") || g_str_equal(argv[i], "-v") || g_str_has_prefix(argv[i], "--help") ||
        g_str_equal(argv[i], "-h") || g_str_equal(argv[i], "-?") || g_str_equal(argv[i], "--send") ||
        g_str_equal(argv[i], "--find-program") || g_str_equal(argv[i], "--cargo-program") ||
        g_str_equal(argv[i], "--test-helper")) {
      use_parent_console();
      return;
    }
  if (GetConsoleWindow()) /* one was given (a console build, or a parent's) */
    return;
  AllocConsoleWithOptionsFunc alloc_with_options =
      (AllocConsoleWithOptionsFunc)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "AllocConsoleWithOptions");
  AllocOptions options = { .mode = 2 };
  int result = 0;
  if (alloc_with_options && SUCCEEDED(alloc_with_options(&options, &result)))
    return;
  /* older Windows: a console window, hidden at once */
  if (AllocConsole()) {
    HWND window = GetConsoleWindow();
    if (window)
      ShowWindow(window, SW_HIDE);
  }
}

/* PATH gets the folder of the first of programs that exists, at its end, or first of all. */
static void path_add_folder_of(const char *const *programs, gboolean first)
{
  char *program = first_existing(programs);

  if (program) {
    char *dir = g_path_get_dirname(program);
    const char *path = g_getenv("PATH");
    char *longer = !path || !*path ? g_strdup(dir)
                   : first         ? g_strconcat(dir, ";", path, NULL)
                                   : g_strconcat(path, ";", dir, NULL);
    g_setenv("PATH", longer, TRUE);
    g_free(longer);
    g_free(dir);
    g_free(program);
  }
}

/* Whether program is one of MSYS2's own (msys-2.0.dll beside it), whose paths are /c/... */
static gboolean is_msys(const char *program)
{
  char *dir = g_path_get_dirname(program), *dll = g_build_filename(dir, "msys-2.0.dll", NULL);
  gboolean msys = g_file_test(dll, G_FILE_TEST_EXISTS);

  g_free(dll);
  g_free(dir);
  return msys;
}

void win32_path_add_unix_tools(void)
{
  /* a Windows git first: MSYS2's usr/bin has a git of its own, whose paths (/c/...) Windows
   * programs, t-code too, cannot use */
  static const char *const git[] = { "C:/Program Files/Git/cmd/git.exe", "C:/msys64/ucrt64/bin/git.exe",
                                     "C:/msys64/mingw64/bin/git.exe", "C:/msys64/clang64/bin/git.exe", NULL };
  static const char *const sh[] = { "C:/msys64/usr/bin/sh.exe", "C:/Program Files/Git/usr/bin/sh.exe", NULL };
  static const char *const gcc[] = { "C:/msys64/ucrt64/bin/gcc.exe", "C:/msys64/clang64/bin/clang.exe", NULL };
  char *found_git = g_find_program_in_path("git");
  char *found_sh = g_find_program_in_path("sh");

  if (!found_git)
    path_add_folder_of(git, FALSE);
  else if (is_msys(found_git)) /* MSYS2's usr/bin before Git for Windows' folder, which has git and little else */
    path_add_folder_of((const char *const[]){ git[0], NULL }, TRUE);
  /* looked up now: git's folder may have brought it. Before usr/bin, whose gcc makes MSYS programs */
  char *found_gcc = g_find_program_in_path("gcc");
  if (!found_gcc)
    path_add_folder_of(gcc, FALSE);
  g_free(found_gcc);
  if (!found_sh)
    path_add_folder_of(sh, FALSE);
  g_free(found_git);
  g_free(found_sh);
}

/* The "#!" line, without "#!" and the line break; NULL when there is none. */
static char *shebang(const char *path)
{
  FILE *f = g_fopen(path, "rb");
  char line[512];

  if (!f)
    return NULL;
  gboolean ok = fgets(line, sizeof line, f) && line[0] == '#' && line[1] == '!';
  fclose(f);
  return ok ? g_strstrip(g_strdup(line + 2)) : NULL;
}

gboolean win32_is_script(const char *path)
{
  char *line = shebang(path);
  gboolean script = line != NULL;

  g_free(line);
  return script;
}

char **win32_script_argv(const char *path)
{
  char *line = shebang(path);
  char **words = line ? g_strsplit_set(line, " \t", -1) : NULL;
  GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
  int i = 0;

  g_free(line);
  while (words && words[i] && !*words[i])
    i++;
  if (!words || !words[i])
    goto fail;
  char *name = g_path_get_basename(words[i++]);
  if (g_str_equal(name, "env")) { /* #!/usr/bin/env [-S] program args */
    g_free(name);
    while (words[i] && (!*words[i] || g_str_equal(words[i], "-S")))
      i++;
    if (!words[i])
      goto fail;
    name = g_strdup(words[i++]);
  }
  char *program = win32_find_program(name);
  g_free(name);
  if (!program)
    goto fail;
  g_ptr_array_add(argv, program);
  for (; words[i]; i++)
    if (*words[i])
      g_ptr_array_add(argv, g_strdup(words[i]));
  g_ptr_array_add(argv, NULL);
  g_strfreev(words);
  return (char **)g_ptr_array_free(argv, FALSE);

fail:
  g_strfreev(words);
  g_ptr_array_unref(argv);
  return NULL;
}

/* What GTK and GLib read as they start (win32.h), each unless the user set it; whether win32_gtk_env_init
 * set it; whether Direct Composition is on. */
static struct {
  const char *name, *value;
  gboolean set;
} gtk_env[] = { { "GDK_DEBUG", "dcomp", FALSE },
                { "GDK_DISABLE", "vulkan", FALSE },
                { "DBUS_SESSION_BUS_ADDRESS", "disabled:", FALSE } };
static gboolean gpu_drawing;

void win32_gtk_env_init(void)
{
  /* GLib takes the language from the thread's locale, which starts as the region's formats: an English Windows
   * with Turkey's formats came up in Turkish. */
  SetThreadLocale(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT));
  for (guint i = 0; i < G_N_ELEMENTS(gtk_env); i++)
    if ((gtk_env[i].set = !g_getenv(gtk_env[i].name)))
      g_setenv(gtk_env[i].name, gtk_env[i].value, TRUE);
  const char *debug = g_getenv("GDK_DEBUG");
  gpu_drawing = debug && strstr(debug, "dcomp");
}

gboolean win32_gpu_drawing(void)
{
  return gpu_drawing;
}

void win32_gtk_env_restore(void)
{
  for (guint i = 0; i < G_N_ELEMENTS(gtk_env); i++)
    if (gtk_env[i].set) {
      g_unsetenv(gtk_env[i].name);
      gtk_env[i].set = FALSE;
    }
}

#endif /* G_OS_WIN32 */
