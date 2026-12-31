/*
 * Starting programs without holding up the window. On Windows GLib starts every program through a helper of
 * its own (gspawn-win64-helper.exe) and waits for it: about 36 ms each time, in which the window stands
 * still (1 ms on Linux). GSubprocess calls the function below instead of GLib's; it starts the program
 * itself, which takes about 5 ms. What it does not know, and what fails, still goes to GLib's.
 *
 * GSubprocess has no way to be told how to start a program, so its call is replaced where GIO imports it
 * from GLib. Without that import (another GLib) nothing changes.
 */
#include <glib.h>
#ifdef G_OS_WIN32

#include "platform/win32.h"

#include <fcntl.h>
#include <io.h>
#include <string.h>
#include <windows.h>

typedef gboolean (*SpawnFunc)(const char *dir, const char *const *argv, const char *const *envp, GSpawnFlags flags,
                              GSpawnChildSetupFunc setup, gpointer data, int in_fd, int out_fd, int err_fd,
                              const int *source_fds, const int *target_fds, gsize n_fds, GPid *pid, int *in_pipe,
                              int *out_pipe, int *err_pipe, GError **error);

static SpawnFunc glib_spawn;

/* arg as the C runtime of the started program takes it apart again. */
static void append_arg(GString *line, const char *arg)
{
  if (*arg && !strpbrk(arg, " \t\n\v\"")) {
    g_string_append(line, arg);
    return;
  }
  g_string_append_c(line, '"');
  for (const char *p = arg;; p++) {
    gsize slashes = 0;
    for (; *p == '\\'; p++)
      slashes++;
    if (!*p || *p == '"') /* backslashes before a quote are doubled, the quote gets one more */
      slashes *= 2;
    for (gsize i = 0; i < slashes; i++)
      g_string_append_c(line, '\\');
    if (!*p)
      break;
    if (*p == '"')
      g_string_append_c(line, '\\');
    g_string_append_c(line, *p);
  }
  g_string_append_c(line, '"');
}

/* envp as CreateProcess wants it: each ended by a NUL, one more at the end. NULL when one is not UTF-8. */
static wchar_t *env_block(const char *const *envp)
{
  GArray *block = g_array_new(FALSE, FALSE, sizeof(wchar_t));

  for (int i = 0; envp[i]; i++) {
    glong length = 0;
    wchar_t *wide = g_utf8_to_utf16(envp[i], -1, NULL, &length, NULL);
    if (!wide) {
      g_array_unref(block);
      return NULL;
    }
    g_array_append_vals(block, wide, (guint)length + 1);
    g_free(wide);
  }
  g_array_append_vals(block, L"\0", 2);
  return (wchar_t *)(void *)g_array_free(block, FALSE);
}

/* A git command that only reads: it runs no hook and asks for no password. */
static gboolean git_reads(const char *const *argv)
{
  static const char *const reads[] = {
    "blame", "for-each-ref", "log", "ls-files", "rev-parse", "show", "status", NULL
  };
  int i = 1;

  while (argv[i] && argv[i][0] == '-')
    i += strcmp(argv[i], "-C") == 0 && argv[i + 1] ? 2 : 1;
  return argv[i] && g_strv_contains(reads, argv[i]);
}

/* Git for Windows puts a git.exe on PATH (Git/cmd) that only starts the real one: twice the wait. The real
 * one, or NULL. The other one also sets up what hooks and password questions need: it stays for those. */
static char *real_git(const char *program)
{
  static const char *const folders[] = { "ucrt64", "mingw64", "clangarm64" };

  if (!g_str_has_suffix(program, "/cmd/git.exe"))
    return NULL;
  char *top = g_strndup(program, strlen(program) - strlen("/cmd/git.exe")), *found = NULL;
  for (gsize i = 0; i < G_N_ELEMENTS(folders) && !found; i++) {
    found = g_build_filename(top, folders[i], "bin", "git.exe", NULL);
    if (!g_file_test(found, G_FILE_TEST_IS_REGULAR))
      g_clear_pointer(&found, g_free);
  }
  g_free(top);
  return found;
}

/* Where PATH has name, folder by folder, in each with the endings the C runtime tries: a git.bat in an earlier
 * folder comes before git.exe (g_find_program_in_path() takes any .exe first). NULL: nowhere. */
static char *search_path(const char *name)
{
  static const char *const endings[] = { ".com", ".exe", ".bat", ".cmd" };
  gboolean ended = strchr(name, '.') != NULL;
  char **folders = g_strsplit(g_getenv("PATH") ? g_getenv("PATH") : "", ";", -1), *found = NULL;

  for (int i = 0; folders[i] && !found; i++) {
    g_strdelimit(folders[i], "\"", ' ');
    g_strstrip(folders[i]);
    for (gsize k = 0; *folders[i] && k < (ended ? 1 : G_N_ELEMENTS(endings)) && !found; k++) {
      char *file = g_strconcat(name, ended ? "" : endings[k], NULL);
      found = g_build_filename(folders[i], file, NULL);
      if (!g_file_test(found, G_FILE_TEST_IS_REGULAR))
        g_clear_pointer(&found, g_free);
      g_free(file);
    }
  }
  g_strfreev(folders);
  return found;
}

/* The same, remembered for a while: looking through a long PATH takes as long as starting the program. */
static char *on_path(const char *name)
{
  static GMutex lock; /* programs are started on other threads too */
  static GHashTable *known;
  static char *known_path;
  static gint64 since;
  const char *path = g_getenv("PATH");
  gint64 now = g_get_monotonic_time();

  g_mutex_lock(&lock);
  if (!known || g_strcmp0(path, known_path) != 0 || now - since > G_USEC_PER_SEC * 60) {
    g_clear_pointer(&known, g_hash_table_unref);
    known = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_set_str(&known_path, path);
    since = now;
  }
  char *found = g_strdup(g_hash_table_lookup(known, name));
  if (!found || !g_file_test(found, G_FILE_TEST_IS_REGULAR)) {
    g_free(found);
    if ((found = search_path(name)))
      g_hash_table_insert(known, g_strdup(name), g_strdup(found));
  }
  g_mutex_unlock(&lock);
  return found;
}

/* The .exe argv starts, or NULL: GLib's way knows the rest (.bat and .cmd files, names from the folder). */
static char *program_of(const char *const *argv, GSpawnFlags flags)
{
  char *found = NULL;

  if (g_path_is_absolute(argv[0]))
    found = g_strdup(argv[0]);
  else if ((flags & G_SPAWN_SEARCH_PATH) && !strpbrk(argv[0], "/\\"))
    found = on_path(argv[0]);
  if (!found || strlen(found) < 4 || g_ascii_strcasecmp(found + strlen(found) - 4, ".exe") != 0) {
    g_free(found);
    return NULL;
  }
  char *git = git_reads(argv) ? real_git(found) : NULL;
  if (git) {
    g_free(found);
    return git;
  }
  return found;
}

/* A copy of handle the program may inherit. */
static HANDLE inheritable(HANDLE handle)
{
  HANDLE copy = NULL, self = GetCurrentProcess();

  if (!handle || handle == INVALID_HANDLE_VALUE ||
      !DuplicateHandle(self, handle, self, &copy, 0, TRUE, DUPLICATE_SAME_ACCESS))
    return NULL;
  return copy;
}

/* One of the program's three streams: a new pipe (t-code's end in *pipe_fd), fd, t-code's own one, or
 * nothing (NUL). */
static HANDLE stream(int *pipe_fd, int fd, DWORD own, gboolean silent, gboolean reads)
{
  HANDLE handle = NULL;

  if (pipe_fd) {
    int ends[2];
    if (_pipe(ends, 64 * 1024, _O_BINARY | _O_NOINHERIT) != 0)
      return NULL;
    handle = inheritable((HANDLE)_get_osfhandle(ends[reads ? 0 : 1]));
    _close(ends[reads ? 0 : 1]);
    *pipe_fd = ends[reads ? 1 : 0];
    return handle;
  }
  if (fd >= 0)
    return inheritable((HANDLE)_get_osfhandle(fd));
  if (!silent)
    handle = inheritable(GetStdHandle(own));
  if (!handle) {
    SECURITY_ATTRIBUTES inherit = { .nLength = sizeof inherit, .bInheritHandle = TRUE };
    handle = CreateFileW(L"NUL", reads ? GENERIC_READ : GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                         OPEN_EXISTING, 0, NULL);
    if (handle == INVALID_HANDLE_VALUE)
      handle = NULL;
  }
  return handle;
}

/* Starts program with only the three streams inherited; its process handle, or NULL. */
static HANDLE start(const char *program, const char *const *argv, const char *dir, const char *const *envp,
                    HANDLE streams[3])
{
  GString *line = g_string_new(NULL);
  STARTUPINFOEXW si = { .StartupInfo = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES } };
  PROCESS_INFORMATION pi = { 0 };
  SIZE_T size = 0;
  gboolean ok = FALSE;

  for (int i = 0; argv[i]; i++) {
    if (i)
      g_string_append_c(line, ' ');
    append_arg(line, argv[i]);
  }
  wchar_t *wprogram = g_utf8_to_utf16(program, -1, NULL, NULL, NULL);
  wchar_t *wline = g_utf8_to_utf16(line->str, -1, NULL, NULL, NULL);
  wchar_t *wdir = dir ? g_utf8_to_utf16(dir, -1, NULL, NULL, NULL) : NULL;
  wchar_t *wenv = envp ? env_block(envp) : NULL;
  si.StartupInfo.hStdInput = streams[0];
  si.StartupInfo.hStdOutput = streams[1];
  si.StartupInfo.hStdError = streams[2];
  InitializeProcThreadAttributeList(NULL, 1, 0, &size);
  si.lpAttributeList = g_malloc(size);
  if (wprogram && wline && (wdir || !dir) && (wenv || !envp) &&
      InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
    ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, streams,
                                   3 * sizeof *streams, NULL, NULL) &&
         CreateProcessW(wprogram, wline, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                        wenv, wdir, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
  }
  if (ok)
    CloseHandle(pi.hThread);
  g_free(si.lpAttributeList);
  g_free(wenv);
  g_free(wdir);
  g_free(wline);
  g_free(wprogram);
  g_string_free(line, TRUE);
  return ok ? pi.hProcess : NULL;
}

/* g_spawn_async_with_pipes_and_fds() as GSubprocess calls it. */
static gboolean spawn(const char *dir, const char *const *argv, const char *const *envp, GSpawnFlags flags,
                      GSpawnChildSetupFunc setup, gpointer data, int in_fd, int out_fd, int err_fd,
                      const int *source_fds, const int *target_fds, gsize n_fds, GPid *pid, int *in_pipe, int *out_pipe,
                      int *err_pipe, GError **error)
{
  const GSpawnFlags known = G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                            G_SPAWN_STDERR_TO_DEV_NULL | G_SPAWN_CHILD_INHERITS_STDIN | G_SPAWN_CLOEXEC_PIPES |
                            G_SPAWN_LEAVE_DESCRIPTORS_OPEN;
  char *program =
      !(flags & ~known) && (flags & G_SPAWN_DO_NOT_REAP_CHILD) && pid && n_fds == 0 ? program_of(argv, flags) : NULL;
  int fds[3] = { -1, -1, -1 };
  HANDLE process = NULL;

  if (program) {
    HANDLE streams[3] = {
      stream(in_pipe ? &fds[0] : NULL, in_fd, STD_INPUT_HANDLE, !(flags & G_SPAWN_CHILD_INHERITS_STDIN), TRUE),
      stream(out_pipe ? &fds[1] : NULL, out_fd, STD_OUTPUT_HANDLE, (flags & G_SPAWN_STDOUT_TO_DEV_NULL) != 0, FALSE),
      stream(err_pipe ? &fds[2] : NULL, err_fd, STD_ERROR_HANDLE, (flags & G_SPAWN_STDERR_TO_DEV_NULL) != 0, FALSE)
    };
    if (streams[0] && streams[1] && streams[2])
      process = start(program, argv, dir, envp, streams);
    for (int i = 0; i < 3; i++)
      if (streams[i])
        CloseHandle(streams[i]);
    g_free(program);
  }
  if (!process) { /* GLib's way, which also has the words for what is wrong */
    for (int i = 0; i < 3; i++)
      if (fds[i] >= 0)
        _close(fds[i]);
    return glib_spawn(dir, argv, envp, flags, setup, data, in_fd, out_fd, err_fd, source_fds, target_fds, n_fds, pid,
                      in_pipe, out_pipe, err_pipe, error);
  }
  *pid = process;
  if (in_pipe)
    *in_pipe = fds[0];
  if (out_pipe)
    *out_pipe = fds[1];
  if (err_pipe)
    *err_pipe = fds[2];
  return TRUE;
}

/* Where module keeps the address of the function name it imports, or NULL. */
static void **import_of(HMODULE module, const char *name)
{
  char *base = (char *)module;
  const IMAGE_NT_HEADERS *nt = (void *)(base + ((IMAGE_DOS_HEADER *)module)->e_lfanew);
  const IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];

  if (!dir->VirtualAddress)
    return NULL;
  for (const IMAGE_IMPORT_DESCRIPTOR *dll = (void *)(base + dir->VirtualAddress); dll->Name; dll++) {
    if (!dll->OriginalFirstThunk)
      continue;
    const IMAGE_THUNK_DATA *names = (void *)(base + dll->OriginalFirstThunk);
    IMAGE_THUNK_DATA *addresses = (void *)(base + dll->FirstThunk);
    for (; names->u1.AddressOfData; names++, addresses++)
      if (!IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) &&
          strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(void *)(base + names->u1.AddressOfData))->Name, name) == 0)
        return (void **)&addresses->u1.Function;
  }
  return NULL;
}

/* Before main(), so that every program built with this file (the tests too) starts programs this way. */
__attribute__((constructor)) static void replace_glib_spawn(void)
{
  HMODULE gio = GetModuleHandleW(L"libgio-2.0-0.dll");
  void **import = gio ? import_of(gio, "g_spawn_async_with_pipes_and_fds") : NULL;
  DWORD old;

  if (!import || !VirtualProtect(import, sizeof *import, PAGE_READWRITE, &old))
    return;
  glib_spawn = (SpawnFunc)*import;
  *import = (void *)spawn;
  VirtualProtect(import, sizeof *import, old, &old);
}

#endif
