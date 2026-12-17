/*
 * t-code: the application is in application/ (start, command line, end).
 */
#include "application/application.h"
#include "testing/helpers.h"

#include <string.h>

int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
  win32_console_init(argc, argv);
  /* the Testing panel's commands on Windows (testing/frameworks.c), before anything else starts */
  if (argc > 2 && strcmp(argv[1], "--test-helper") == 0) {
    char **args = g_win32_get_command_line(); /* UTF-8, unlike argv */
    int status = test_helper((int)g_strv_length(args) - 2, args + 2);
    g_strfreev(args);
    return status;
  }
  /* GTK's OpenGL through WGL crashed in AMD's driver as the window was shown (Radeon 780M next to an
   * NVIDIA GPU): without WGL GTK draws with Cairo. GDK_DISABLE set by the user is kept. */
  g_setenv("GDK_DISABLE", "wgl", FALSE);
  /* GLib's cache folder on Windows is Internet Explorer's (INetCache), and its runtime folder, where
   * the control sockets go, is that cache too: t-code's cache (with crash recovery) goes to
   * %LOCALAPPDATA%/cache instead and its sockets to %TEMP%. Its programs and plugins get the same. */
  const char *local = g_getenv("LOCALAPPDATA");
  if (local && *local && !g_getenv("XDG_CACHE_HOME")) {
    char *cache = g_build_filename(local, "cache", NULL);
    g_setenv("XDG_CACHE_HOME", cache, TRUE);
    g_free(cache);
  }
  g_setenv("XDG_RUNTIME_DIR", g_get_tmp_dir(), FALSE);
  win32_path_add_unix_tools();
  win32_job_init(); /* before anything starts a program: see platform/win32.h */
#endif
  return application_run(argc, argv);
}
