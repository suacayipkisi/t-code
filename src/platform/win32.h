/*
 * What t-code's POSIX code needs on Windows. The Makefile puts this header before every source file
 * on Windows (-include), so the code calling kill() or naming SIGTERM builds unchanged; it does
 * nothing elsewhere. It does not include <windows.h>, whose macros (ERROR, DELETE, near, ...) would
 * clash with t-code's names: win32.c does.
 *
 * Signals become what Windows has: SIGINT, SIGTERM, SIGHUP and SIGKILL end the process and the ones
 * it started (a tree: Windows has no process groups); signal 0 asks whether it still runs. A
 * negative pid means the same tree, as a process group would.
 */
#pragma once

#ifdef _WIN32

#include <signal.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SIGHUP
#define SIGHUP 1
#endif
#ifndef SIGQUIT
#define SIGQUIT 3
#endif
#ifndef SIGKILL
#define SIGKILL 9
#endif
#ifndef SIGUSR1
#define SIGUSR1 10
#endif
#ifndef SIGUSR2
#define SIGUSR2 12
#endif
#ifndef SIGPIPE
#define SIGPIPE 13
#endif
#ifndef SIGALRM
#define SIGALRM 14
#endif
#ifndef SIGCHLD
#define SIGCHLD 17
#endif
#ifndef SIGCONT
#define SIGCONT 18
#endif
#ifndef SIGSTOP
#define SIGSTOP 19
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0 /* Windows' handles are not inherited unless asked for */
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_NOCTTY
#define O_NOCTTY 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif

#ifndef SIGBUS
#define SIGBUS 7
#endif
#define SA_NODEFER 0x40000000
#define SA_RESTART 0x10000000

#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define F_DUPFD_CLOEXEC 1030
#define FD_CLOEXEC 1

#ifndef S_ISLNK
#define S_ISLNK(m) 0
#endif
#ifndef S_ISSOCK
#define S_ISSOCK(m) 0
#endif
#ifndef S_IFLNK
#define S_IFLNK 0
#endif

typedef short uid_t; /* like struct stat's st_uid here */
typedef int sigset_t_win32;
struct sigaction {
  void (*sa_handler)(int);
  sigset_t_win32 sa_mask;
  int sa_flags;
};

int win32_sigaction(int sig, const struct sigaction *act, struct sigaction *old);
int win32_flock(int fd, int op);
long long win32_pwrite(int fd, const void *buf, size_t n, long long offset);
int win32_dprintf(int fd, const char *format, ...) __attribute__((format(gnu_printf, 2, 3)));
int win32_fcntl(int fd, int cmd, ...);
char *win32_realpath(const char *path, char *resolved);
/* path as realpath gives it (absolute, 8.3 names spelled out, '/'), or a copy of it when it does not exist
 * (g_free). */
char *win32_long_path(const char *path);

#define sigaction(sig, act, old) win32_sigaction((sig), (act), (old))
static inline int sigemptyset(sigset_t_win32 *set)
{
  *set = 0;
  return 0;
}
#define flock(fd, op) win32_flock((fd), (op))
#define pwrite(fd, buf, n, off) win32_pwrite((fd), (buf), (n), (off))
#define dprintf win32_dprintf
#define fcntl win32_fcntl
#define realpath(path, resolved) win32_realpath((path), (resolved))
/* No symbolic links, FIFOs or controlling terminals here: these fail as POSIX says they may. */
#define lstat(path, st) stat((path), (st))
static inline int symlink(const char *target, const char *path)
{
  (void)target;
  (void)path;
  return -1;
}
static inline int mkfifo(const char *path, int mode)
{
  (void)path;
  (void)mode;
  return -1;
}
static inline int tcgetpgrp(int fd)
{
  (void)fd;
  return -1;
}
static inline char *ptsname(int fd)
{
  (void)fd;
  return 0;
}
#define TIOCSCTTY 0x540E
static inline int ioctl(int fd, unsigned long request, ...)
{
  (void)fd;
  (void)request;
  return -1;
}

#define _SC_CLK_TCK 2
#define _SC_PAGESIZE 30
static inline long sysconf(int name)
{
  return name == _SC_CLK_TCK ? 100 : name == _SC_PAGESIZE ? 4096 : -1;
}

/* GLib has these only on Unix; t-code passes them terminals (a tty's path), which Windows has none of:
 * the program keeps the streams it would have had. */
#define g_subprocess_launcher_set_stdin_file_path(launcher, path) ((void)(launcher), (void)(path))
#define g_subprocess_launcher_set_stdout_file_path(launcher, path) ((void)(launcher), (void)(path))
#define g_subprocess_launcher_set_stderr_file_path(launcher, path) ((void)(launcher), (void)(path))

/* GLib runs no child setup function on Windows (there is no fork): the call is left out. */
#define g_subprocess_launcher_set_child_setup(launcher, func, data, destroy)                                           \
  ((void)(launcher), (void)(func), (void)(data), (void)(destroy))

int win32_kill(intptr_t pid, int sig);
/* Ends pid and every process it started. */
void win32_kill_tree(int pid);
/* Ends the processes pid started, not pid itself (Ctrl+C in a shell). */
void win32_kill_children(int pid);
/* A process as the Process Monitor and the end of a terminal's programs need it. Times are in
 * hundredths of a second (sysconf(_SC_CLK_TCK) here): start since 1601, used of CPU. */
typedef struct {
  int pid, ppid, threads;
  unsigned long long start, used;
  unsigned long long rss, private_bytes; /* bytes: working set, and memory only it uses */
  char *name;                            /* "clangd" (without .exe); free it */
} Win32Proc;

/* FALSE when pid does not run (or cannot be read). */
int win32_proc_read(int pid, Win32Proc *out);
/* Puts t-code in a job object that the processes it starts join too: GLib starts them through a
 * helper process that exits at once, so their parent is gone, but the job still tells them as
 * t-code's. Nothing ends with the job. */
void win32_job_init(void);
/* The processes pid started that still run (console hosts left out), as ints in a GArray. */
struct _GArray *win32_proc_children(int pid);
/* pid's command line, NULL when it cannot be read. */
char *win32_proc_command(int pid);
/* The processes this user runs in this session (console hosts left out), as ints in a GArray. */
struct _GArray *win32_proc_mine(void);
/* pid's program file ("C:/x/y.exe"), NULL when it cannot be read. */
char *win32_proc_exe(int pid);

/* A process pid started that still runs (not its console host), 0 when there is none. */
int win32_first_child(int pid);
/* The shell behind pid: Git for Windows' bin/bash.exe only starts usr/bin/bash.exe and waits for it. pid itself
 * for any other program. */
int win32_shell_behind(int pid);
/* The program running in the shell pid (or behind it), 0 at its prompt: also one an MSYS2 or Git shell started,
 * which is no child of it (its parent was a copy of the shell that is gone), one in the background included. */
int win32_shell_program(int pid);

/* pid may be an int or a GPid holding a process id */
#define kill(pid, sig) win32_kill((intptr_t)(pid), (sig))
static inline int setsid(void)
{
  return -1;
}
static inline int setpgid(int pid, int pgid)
{
  (void)pid;
  (void)pgid;
  return 0;
}
static inline uid_t getuid(void)
{
  return 0;
}
static inline uid_t geteuid(void)
{
  return 0;
}

#ifdef __cplusplus
}
#endif

/* Paths: t-code's code joins and splits paths at '/'. On Windows its paths are written that way too
 * (C:/dev/project/main.c), which Windows and the tools t-code runs take as well: the GLib calls a
 * path comes from give it with '/' between its parts. GLib's own headers come first, so these
 * macros do not touch its declarations. */
#include <glib.h>
#include <gio/gio.h>

char *win32_slashes(char *path);
const char *win32_dir_slashes(const char *dir); /* a copy kept for good, for GLib's const dirs */

/* Watches root (the project's folder; NULL: none) with all that is in it, through one handle; the monitors made
 * in it from then on hear from that (see win32-watch.c). To be called before they are made. */
void win32_watch_project(const char *root);
/* g_file_monitor_directory() (folder) or g_file_monitor_file(). */
GFileMonitor *win32_file_monitor(GFile *file, GFileMonitorFlags flags, gboolean folder, GError **error);
#define g_file_monitor_directory(file, flags, cancel, error) win32_file_monitor((file), (flags), TRUE, (error))
#define g_file_monitor_file(file, flags, cancel, error) win32_file_monitor((file), (flags), FALSE, (error))

#define g_file_get_path(file) win32_slashes(g_file_get_path(file))
#define g_build_filename(...) win32_slashes(g_build_filename(__VA_ARGS__))
#define g_build_filenamev(parts) win32_slashes(g_build_filenamev(parts))
#define g_build_path(...) win32_slashes(g_build_path(__VA_ARGS__))
#define g_canonicalize_filename(name, base) win32_slashes(g_canonicalize_filename((name), (base)))
#define g_filename_from_uri(uri, host, error) win32_slashes(g_filename_from_uri((uri), (host), (error)))
#define g_get_current_dir() win32_slashes(g_get_current_dir())
#define g_find_program_in_path(name) win32_slashes(g_find_program_in_path(name))
#define g_dir_make_tmp(tmpl, error) win32_slashes(g_dir_make_tmp((tmpl), (error)))
#define g_get_home_dir() win32_dir_slashes(g_get_home_dir())
#define g_get_tmp_dir() win32_dir_slashes(g_get_tmp_dir())
#define g_get_user_config_dir() win32_dir_slashes(g_get_user_config_dir())
#define g_get_user_data_dir() win32_dir_slashes(g_get_user_data_dir())
#define g_get_user_cache_dir() win32_dir_slashes(g_get_user_cache_dir())
#define g_get_user_state_dir() win32_dir_slashes(g_get_user_state_dir())
#define g_get_user_runtime_dir() win32_dir_slashes(g_get_user_runtime_dir())

/* /proc/self/exe, which t-code reads to find itself and the files installed next to it, is the
 * running program's path here too. */
char *win32_read_link(const char *path, GError **error);
#define g_file_read_link(path, error) win32_read_link((path), (error))

/* A folder t-code starts in when nothing chose one, which is no project: Windows' own and those in it
 * (a shortcut without a working folder starts it in System32) and the program's own folder (a
 * double-click on t-code.exe in Explorer). */
gboolean win32_start_folder(const char *dir);

/* Programs Unix has in known places. sh and bash: PATH's, else MSYS2's or Git for Windows'. python3
 * and python: the py launcher, else a python.exe that is not the Microsoft Store's stand-in. perl:
 * PATH's, else MSYS2's or Git's. Anything else: PATH's; else the PATH the registry has now (set after t-code's
 * environment was made), LLVM's folder or MSYS2's ucrt64 and clang64 (installed off PATH). NULL when it
 * is nowhere. */
char *win32_find_program(const char *name);
/* Windows runs no script by its "#!" line: for a file that has one, the program it names (found as
 * above; "/usr/bin/env python3" is python3) and that line's arguments, as the argv to put before
 * the file (free it with g_strfreev). NULL when the file has no "#!" line or its program is not
 * here. */
char **win32_script_argv(const char *path);
/* Whether the file starts with "#!". */
gboolean win32_is_script(const char *path);
/* When PATH has no sh but MSYS2 or Git for Windows is installed, adds its usr/bin to the end of
 * PATH: the sh scripts plugins and builds run also want cat, tee, sed and the rest from there.
 * Without git on PATH, an installed Windows git's folder comes before it (Git for Windows' cmd,
 * MSYS2's ucrt64/bin), not usr/bin's MSYS git; Git for Windows goes before an MSYS git found on PATH.
 * Without gcc on PATH, MSYS2's compiler folder comes before usr/bin too: make looks gcc up on PATH, gcc
 * its own DLLs, and so do the programs it builds. */
void win32_path_add_unix_tools(void);
/* t-code.exe is a GUI program (no console window opens with it). With --version, --help, --send,
 * --find-program or --cargo-program it writes to the console it was started from (or the pipe it was
 * given); otherwise it takes a console nobody sees, which the console programs it starts (git, clangd,
 * compilers) share instead of each opening a window: GLib starts them through a helper that would
 * give each one its own. */
void win32_console_init(int argc, char **argv);
/* What GTK and GLib read as they start, each unless the user set it:
 * - drawing on the graphics card: GTK 4.24 draws with OpenGL on Windows only through Direct Composition,
 *   which it still keeps behind GDK_DEBUG=dcomp. Without it OpenGL fails, GTK falls back to Vulkan, which
 *   crashed as the window was shown (AMD Radeon 780M), and with Vulkan off it draws with Cairo, on the
 *   CPU. So GDK_DEBUG=dcomp and GDK_DISABLE=vulkan.
 * - no D-Bus: GApplication looks for a session bus, which on Windows means starting gdbus.exe to run one
 *   and waiting for it, at every start (more after an install, the new gdbus.exe being looked through
 *   first). t-code uses none (its own socket finds a running t-code): DBUS_SESSION_BUS_ADDRESS=disabled:,
 *   which fails at once, and GApplication goes on without a bus.
 * - the language: Windows' display language, unless LANGUAGE, LC_ALL, LC_MESSAGES or LANG names one. */
void win32_gtk_env_init(void);
/* Once GTK has read them: the ones win32_gtk_env_init set go, so the programs t-code starts (a GTK
 * program run in the terminal) do not get them. */
void win32_gtk_env_restore(void);
/* Whether GTK draws through Direct Composition (GDK_DEBUG has dcomp, from win32_gtk_env_init or the user):
 * then nothing it draws may be transparent (platform/win32-gpu.h). */
gboolean win32_gpu_drawing(void);

/* GLib's sockets are inheritable on Windows: every program started meanwhile holds a copy, and the other
 * end does not see the connection close until the last of them ends. These keep a socket, and the ones a
 * listener makes from now on (call it before adding addresses), t-code's own. */
void win32_socket_own(GSocket *socket);
void win32_listener_own(GSocketListener *listener);

#endif /* _WIN32 */
