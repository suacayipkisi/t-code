/*
 * t-code: the application is in application/ (start, command line, end).
 */
#include "application/application.h"

int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
  /* GTK's OpenGL through WGL crashed in AMD's driver as the window was shown (Radeon 780M next to an
   * NVIDIA GPU): without WGL GTK draws with Cairo. GDK_DISABLE set by the user is kept. */
  g_setenv("GDK_DISABLE", "wgl", FALSE);
#endif
  return application_run(argc, argv);
}
