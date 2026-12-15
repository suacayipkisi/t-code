/*
 * t-code: the application is in application/ (start, command line, end).
 */
#include "application/application.h"

int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
  /* GTK's OpenGL through WGL crashed in AMD's driver as the window was shown (Radeon 780M next to an
   * NVIDIA GPU). Without WGL, and with Direct Composition (off by default in GTK 4.24), GTK draws
   * with Vulkan, whose text is not as thin and grainy as Cairo's; without Vulkan it is Cairo.
   * GDK_DISABLE and GDK_DEBUG set by the user are kept. */
  g_setenv("GDK_DISABLE", "wgl", FALSE);
  g_setenv("GDK_DEBUG", "dcomp", FALSE);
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
  win32_job_init(); /* before anything starts a program: see platform/win32.h */
#endif
  return application_run(argc, argv);
}
