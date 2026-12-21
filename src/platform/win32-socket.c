/*
 * GLib's sockets kept from the programs t-code starts (see win32.h). A file of its own: win32.c is also
 * linked into tests without GIO.
 */
#include <gio/gio.h>
#ifdef G_OS_WIN32

#include <windows.h>

void win32_socket_own(GSocket *socket)
{
  if (!SetHandleInformation((HANDLE)(gintptr)g_socket_get_fd(socket), HANDLE_FLAG_INHERIT, 0))
    g_warning("a socket stays inheritable: error %lu", GetLastError());
}

static void on_listener_event(GSocketListener *listener G_GNUC_UNUSED, GSocketListenerEvent event, GSocket *socket,
                              gpointer data G_GNUC_UNUSED)
{
  if (event == G_SOCKET_LISTENER_BINDING)
    win32_socket_own(socket);
}

void win32_listener_own(GSocketListener *listener)
{
  g_signal_connect(listener, "event", G_CALLBACK(on_listener_event), NULL);
}

#endif /* G_OS_WIN32 */
