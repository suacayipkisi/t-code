/*
 * Tests for drawing on the graphics card on Windows (src/platform/win32-gpu.c): GTK's private shadow flag
 * is found and cleared in the GTK this is built with, and a window it decorates itself then has no
 * transparent strip around it (Direct Composition shows one black). A GTK update that moves the flag fails
 * here, not on the user's screen. Nothing to test elsewhere.
 */
#include <gtk/gtk.h>

#ifdef G_OS_WIN32
#include "platform/win32-gpu.h"
#include "platform/win32-snap.h"

#include <gdk/win32/gdkwin32.h>
#include <windows.h>
#include <dwmapi.h>

static gboolean quit_soon(gpointer loop)
{
  g_main_loop_quit(loop);
  return G_SOURCE_REMOVE;
}

/* The flag, then a window with a title bar of its own: its surface is the window, edge to edge. */
static void test_no_client_shadow(void)
{
  GdkDisplay *display = gdk_display_get_default();

  g_assert_true(gdk_display_supports_shadow_width(display)); /* what Windows' GDK says by itself */
  g_assert_true(win32_gpu_no_client_shadow(display));
  g_assert_false(gdk_display_supports_shadow_width(display));
  g_assert_true(gdk_display_is_composited(display)); /* its neighbours untouched */
  g_assert_true(win32_gpu_drawing());

  GtkWidget *window = gtk_window_new();
  gtk_window_set_titlebar(GTK_WINDOW(window), gtk_header_bar_new());
  gtk_window_set_default_size(GTK_WINDOW(window), 300, 200);
  gtk_window_present(GTK_WINDOW(window));
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_timeout_add(500, quit_soon, loop);
  g_main_loop_run(loop);
  g_main_loop_unref(loop);
  g_assert_true(gtk_widget_has_css_class(window, "csd")); /* composited: the class stays */
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
  g_assert_cmpint(gdk_surface_get_width(surface), ==, gtk_widget_get_width(window));
  g_assert_cmpint(gdk_surface_get_height(surface), ==, gtk_widget_get_height(window));
  gtk_window_destroy(GTK_WINDOW(window));
}

static GtkWidget *find_handle(GtkWidget *widget)
{
  if (GTK_IS_WINDOW_HANDLE(widget))
    return widget;
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
    GtkWidget *found = find_handle(child);
    if (found)
      return found;
  }
  return NULL;
}

/* A header bar's drag goes to Windows' own move (Snap), and Windows rounds the window's corners, or not
 * for the square theme. */
static void test_title_bar(void)
{
  win32_gpu_look(gdk_display_get_default());
  win32_snap_init();
  GtkWidget *window = gtk_window_new();
  gtk_window_set_titlebar(GTK_WINDOW(window), gtk_header_bar_new());
  gtk_window_present(GTK_WINDOW(window));
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_timeout_add(300, quit_soon, loop);
  g_main_loop_run(loop);
  GtkWidget *handle = find_handle(window);
  g_assert_nonnull(handle);
  g_assert_true(win32_snap_hooked(handle));

  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
  DWORD corners = 0;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, 33, &corners, sizeof corners))) { /* Windows 11 */
    g_assert_cmpuint(corners, ==, 2);
    win32_gpu_set_rounded(FALSE);
    DwmGetWindowAttribute(hwnd, 33, &corners, sizeof corners);
    g_assert_cmpuint(corners, ==, 1);
    win32_gpu_set_rounded(TRUE);
  }
  g_main_loop_unref(loop);
  gtk_window_destroy(GTK_WINDOW(window));
}
#endif

int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
  win32_gpu_env_init(); /* as t-code starts: Direct Composition, no Vulkan (which crashes without it) */
#endif
  gtk_test_init(&argc, &argv, NULL);
#ifdef G_OS_WIN32
  g_test_add_func("/gpu/no-client-shadow", test_no_client_shadow);
  g_test_add_func("/gpu/title-bar", test_title_bar);
#endif
  return g_test_run();
}
