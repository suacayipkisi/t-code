/*
 * Tests for drawing on the graphics card on Windows (src/platform/win32-gpu.c): GTK's private shadow flag
 * is found and cleared in the GTK this is built with, and a window it decorates itself then has no
 * transparent strip around it (Direct Composition shows one black). A GTK update that moves the flag fails
 * here, not on the user's screen. Nothing to test elsewhere.
 */
#include <gtk/gtk.h>

#ifdef G_OS_WIN32
#include "platform/win32-gpu.h"
#include "platform/win32-snap.c" /* for its static functions */

#include <gdk/win32/gdkwin32.h>
#include <windows.h>
#include <dwmapi.h>

static gboolean quit_soon(gpointer loop)
{
  g_main_loop_quit(loop);
  return G_SOURCE_REMOVE;
}

static void run_for(int ms)
{
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_timeout_add(ms, quit_soon, loop);
  g_main_loop_run(loop);
  g_main_loop_unref(loop);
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
  RECT rect; /* resized by Windows from just inside its edges, nowhere else */
  GetWindowRect(hwnd, &rect);
  int middle = (rect.top + rect.bottom) / 2;
  g_assert_cmpint(SendMessage(hwnd, WM_NCHITTEST, 0, MAKELPARAM(rect.left + 1, middle)), ==, HTLEFT);
  g_assert_cmpint(SendMessage(hwnd, WM_NCHITTEST, 0, MAKELPARAM(rect.right - 2, rect.bottom - 2)), ==, HTBOTTOMRIGHT);
  g_assert_cmpint(SendMessage(hwnd, WM_NCHITTEST, 0, MAKELPARAM((rect.left + rect.right) / 2, middle)), ==, HTCLIENT);
  DWORD corners = 0;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, 33, &corners, sizeof corners))) { /* Windows 11 */
    g_assert_cmpuint(corners, ==, 2);
    win32_gpu_set_corner_radius(0);
    DwmGetWindowAttribute(hwnd, 33, &corners, sizeof corners);
    g_assert_cmpuint(corners, ==, 1);
    win32_gpu_set_corner_radius(4);
    DwmGetWindowAttribute(hwnd, 33, &corners, sizeof corners);
    g_assert_cmpuint(corners, ==, 3);
    win32_gpu_set_corner_radius(10);
    gtk_window_maximize(GTK_WINDOW(window)); /* square: no window behind at the screen's corners */
    run_for(300);
    DwmGetWindowAttribute(hwnd, 33, &corners, sizeof corners);
    g_assert_cmpuint(corners, ==, 1);
    gtk_window_unmaximize(GTK_WINDOW(window));
    run_for(300);
    DwmGetWindowAttribute(hwnd, 33, &corners, sizeof corners);
    g_assert_cmpuint(corners, ==, 2);
  }
  g_main_loop_unref(loop);
  gtk_window_destroy(GTK_WINDOW(window));
}

/* Snapped to the top, a window that only fills the work area is maximized, and comes back to where it
 * was before the move. */
static void test_snap_maximize(void)
{
  win32_snap_init();
  GtkWidget *window = gtk_window_new();
  gtk_window_set_titlebar(GTK_WINDOW(window), gtk_header_bar_new());
  gtk_window_set_default_size(GTK_WINDOW(window), 400, 300);
  gtk_window_present(GTK_WINDOW(window));
  run_for(300);
  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
  MONITORINFO monitor = { .cbSize = sizeof monitor };
  GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
  GetWindowRect(hwnd, &before);
  SetWindowSubclass(hwnd, frame_proc, SUBCLASS_ID, (DWORD_PTR)window);
  /* a few pixels in from the edges, as Windows may leave them */
  SetWindowPos(hwnd, NULL, monitor.rcWork.left + 7, monitor.rcWork.top, monitor.rcWork.right - monitor.rcWork.left - 14,
               monitor.rcWork.bottom - monitor.rcWork.top - 7, SWP_NOZORDER | SWP_NOACTIVATE);
  run_for(200);
  g_assert_true(filled_not_maximized(hwnd));
  g_assert_false(gtk_window_is_maximized(GTK_WINDOW(window)));
  PostMessage(hwnd, maximize_message, 0, 0);
  run_for(300);
  g_assert_true(IsZoomed(hwnd));
  g_assert_true(gtk_window_is_maximized(GTK_WINDOW(window)));
  RECT rect;
  GetWindowRect(hwnd, &rect);
  g_assert_true(EqualRect(&rect, &monitor.rcWork));
  gtk_window_unmaximize(GTK_WINDOW(window));
  run_for(300);
  g_assert_false(gtk_window_is_maximized(GTK_WINDOW(window)));
  GetWindowRect(hwnd, &rect);
  g_assert_cmpint(rect.left, ==, before.left);
  g_assert_cmpint(rect.top, ==, before.top);
  g_assert_cmpint(rect.right - rect.left, ==, before.right - before.left);
  g_assert_cmpint(rect.bottom - rect.top, ==, before.bottom - before.top);
  gtk_window_destroy(GTK_WINDOW(window));
}

static void assert_place(HWND hwnd, RECT expected)
{
  RECT rect;

  GetWindowRect(hwnd, &rect);
  g_assert_cmpint(rect.left, ==, expected.left);
  g_assert_cmpint(rect.top, ==, expected.top);
  g_assert_cmpint(rect.right - rect.left, ==, expected.right - expected.left);
  g_assert_cmpint(rect.bottom - rect.top, ==, expected.bottom - expected.top);
}

/* Maximized and given its size back by Windows alone (Win+Up, Win+Down), with the Windows key held and
 * without: the window has the size Windows gave it, GTK knows, and another size holds afterwards. */
static void test_windows_sizes(gconstpointer key_held)
{
  win32_snap_init();
  GtkWidget *window = gtk_window_new();
  gtk_window_set_titlebar(GTK_WINDOW(window), gtk_header_bar_new());
  gtk_window_set_default_size(GTK_WINDOW(window), 400, 300);
  gtk_window_present(GTK_WINDOW(window));
  run_for(300);
  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
  MONITORINFO monitor = { .cbSize = sizeof monitor };
  RECT normal = { 60, 50, 560, 450 }, other = { 80, 70, 680, 520 };
  GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
  SetWindowPos(hwnd, NULL, 60, 50, 500, 400, SWP_NOZORDER | SWP_NOACTIVATE);
  run_for(200);
  assert_place(hwnd, normal);
  if (key_held) {
    hold(hwnd, TRUE);
    run_for(100);
    assert_place(hwnd, normal);
    g_assert_true(GetWindowLongPtr(hwnd, GWL_STYLE) & WS_THICKFRAME);
  }
  ShowWindow(hwnd, SW_MAXIMIZE);
  run_for(300);
  g_assert_true(gtk_window_is_maximized(GTK_WINDOW(window)));
  assert_place(hwnd, monitor.rcWork);
  ShowWindow(hwnd, SW_RESTORE);
  run_for(300);
  g_assert_false(gtk_window_is_maximized(GTK_WINDOW(window)));
  assert_place(hwnd, normal);
  if (key_held) {
    hold(hwnd, FALSE);
    run_for(100);
    assert_place(hwnd, normal);
    g_assert_false(GetWindowLongPtr(hwnd, GWL_STYLE) & WS_THICKFRAME);
  }
  gtk_window_maximize(GTK_WINDOW(window)); /* by GTK, given back by Windows */
  run_for(300);
  assert_place(hwnd, monitor.rcWork);
  ShowWindow(hwnd, SW_RESTORE);
  run_for(300);
  assert_place(hwnd, normal);
  SetWindowPos(hwnd, NULL, 80, 70, 600, 450, SWP_NOZORDER | SWP_NOACTIVATE);
  run_for(200);
  assert_place(hwnd, other);
  gtk_window_destroy(GTK_WINDOW(window));
}

/* What GTK's whole-number scale leaves out goes to the text; a size the user set stays. */
static void test_text_scale(void)
{
  GtkSettings *settings = gtk_settings_get_default();
  int before = 0, dpi = 0;

  g_assert_cmpint(text_dpi(96), ==, 96 * 1024);
  g_assert_cmpint(text_dpi(120), ==, 120 * 1024);
  g_assert_cmpint(text_dpi(168), ==, 168 * 1024);
  g_assert_cmpint(text_dpi(192), ==, 96 * 1024);
  g_assert_cmpint(text_dpi(240), ==, 120 * 1024);

  g_object_get(settings, "gtk-xft-dpi", &before, NULL);
  g_object_set(settings, "gtk-xft-dpi", 96 * 1024, NULL);
  scale_text(120);
  g_object_get(settings, "gtk-xft-dpi", &dpi, NULL);
  g_assert_cmpint(dpi, ==, 120 * 1024);
  scale_text(96); /* back on a 100 % screen */
  g_object_get(settings, "gtk-xft-dpi", &dpi, NULL);
  g_assert_cmpint(dpi, ==, 96 * 1024);
  g_object_set(settings, "gtk-xft-dpi", 110 * 1024, NULL);
  scale_text(144);
  g_object_get(settings, "gtk-xft-dpi", &dpi, NULL);
  g_assert_cmpint(dpi, ==, 110 * 1024);
  g_object_set(settings, "gtk-xft-dpi", before, NULL);
}

/* GTK does without the swap hint on NVIDIA's driver only, and finds everything else. */
static void test_swap_hint(void)
{
  g_assert_true(win32_gpu_hides("glAddSwapHintRectWIN", "NVIDIA Corporation"));
  g_assert_false(win32_gpu_hides("glAddSwapHintRectWIN", "ATI Technologies Inc."));
  g_assert_false(win32_gpu_hides("glAddSwapHintRectWIN", NULL)); /* no context is current */
  g_assert_false(win32_gpu_hides("wglCreateContextAttribsARB", "NVIDIA Corporation"));
}

static void assert_point(POINT at, int x, int y)
{
  g_assert_cmpint(at.x, ==, x);
  g_assert_cmpint(at.y, ==, y);
}

/* The hidden window GTK draws in is on a screen with all of it: the window's own, or else another, or else it
 * is where the window is. */
static void test_drawn_on_screen(void)
{
  RECT screens[] = { { 1920, 0, 3840, 1200 }, { 0, 0, 1920, 1080 } };
  RECT high = { 1920, 0, 3840, 1152 }, small = { 100, 100, 900, 700 }, wide = { 50, 60, 3050, 760 };

  assert_point(win32_gpu_place(screens, 2, &high), 1920, 0);
  assert_point(win32_gpu_place(screens + 1, 1, &small), 0, 0);
  RECT main_first[] = { screens[1], screens[0] };
  assert_point(win32_gpu_place(main_first, 2, &high), 1920, 0); /* too high for the one it is on */
  assert_point(win32_gpu_place(screens, 2, &wide), 50, 60);

  win32_snap_init();
  GtkWidget *window = gtk_window_new();
  gtk_window_set_titlebar(GTK_WINDOW(window), gtk_header_bar_new());
  gtk_window_present(GTK_WINDOW(window));
  run_for(500);
  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
  HWND drawn = win32_gpu_drawn_in(hwnd);
  if (drawn) {
    MONITORINFO screen = { .cbSize = sizeof screen };
    RECT rect;
    GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &screen);
    SetWindowPos(drawn, NULL, -3000, -3000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(hwnd, NULL, screen.rcMonitor.left + 30, screen.rcMonitor.top + 40, 500, 400,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    run_for(200);
    GetWindowRect(drawn, &rect);
    assert_point((POINT){ rect.left, rect.top }, screen.rcMonitor.left, screen.rcMonitor.top);
  } else {
    g_test_message("no OpenGL here: only the reckoning was tested");
  }
  gtk_window_destroy(GTK_WINDOW(window));
}

static gboolean always_ready(gpointer data G_GNUC_UNUSED)
{
  return G_SOURCE_CONTINUE;
}

/* Resized from an edge, each new size is drawn before the next one comes, whatever else is waiting. */
static void test_resize_draws(void)
{
  win32_snap_init();
  GtkWidget *window = gtk_window_new();
  gtk_window_set_titlebar(GTK_WINDOW(window), gtk_header_bar_new());
  gtk_window_set_default_size(GTK_WINDOW(window), 400, 300);
  gtk_window_present(GTK_WINDOW(window));
  run_for(300);
  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
  GdkFrameClock *clock = gtk_widget_get_frame_clock(window);
  guint busy = g_idle_add_full(G_PRIORITY_DEFAULT, always_ready, NULL, NULL);

  sizing = TRUE;
  for (int i = 1; i <= 5; i++) {
    gint64 drawn = gdk_frame_clock_get_frame_counter(clock);
    g_usleep(30000); /* the screen has shown the last one */
    SetWindowPos(hwnd, NULL, 0, 0, 400 + 20 * i, 300 + 10 * i, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    g_assert_cmpint(gdk_frame_clock_get_frame_counter(clock), >, drawn);
    g_assert_cmpint(gdk_surface_get_width(gtk_native_get_surface(GTK_NATIVE(window))), ==, 400 + 20 * i);
  }
  sizing = FALSE;
  g_source_remove(busy);
  gtk_window_destroy(GTK_WINDOW(window));
}

/* Minimized while maximized, from the taskbar or by GTK, it comes back maximized, then gets its size back. */
static void test_minimized_maximized(gconstpointer by_gtk)
{
  win32_snap_init();
  GtkWidget *window = gtk_window_new();
  gtk_window_set_titlebar(GTK_WINDOW(window), gtk_header_bar_new());
  gtk_window_set_default_size(GTK_WINDOW(window), 400, 300);
  gtk_window_present(GTK_WINDOW(window));
  run_for(300);
  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
  MONITORINFO monitor = { .cbSize = sizeof monitor };
  RECT normal = { 60, 50, 560, 450 };
  GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
  SetWindowPos(hwnd, NULL, 60, 50, 500, 400, SWP_NOZORDER | SWP_NOACTIVATE);
  run_for(200);
  gtk_window_maximize(GTK_WINDOW(window));
  run_for(300);
  if (by_gtk)
    gtk_window_minimize(GTK_WINDOW(window));
  else
    ShowWindow(hwnd, SW_MINIMIZE);
  run_for(300);
  g_assert_true(IsIconic(hwnd));
  ShowWindow(hwnd, SW_RESTORE);
  run_for(300);
  g_assert_false(IsIconic(hwnd));
  g_assert_true(IsZoomed(hwnd));
  g_assert_true(gtk_window_is_maximized(GTK_WINDOW(window)));
  assert_place(hwnd, monitor.rcWork);
  gtk_window_unmaximize(GTK_WINDOW(window));
  run_for(300);
  assert_place(hwnd, normal);
  gtk_window_destroy(GTK_WINDOW(window));
}

/* The mouse over a window that lets it through (a tooltip) is on the one under it. */
static void test_mouse_through(void)
{
  GtkWidget *below = gtk_window_new(), *above = gtk_window_new();
  HWND hwnds[2];

  for (int i = 0; i < 2; i++) {
    GtkWindow *window = GTK_WINDOW(i ? above : below);
    gtk_window_set_decorated(window, FALSE);
    gtk_window_set_default_size(window, 200, 200);
    gtk_window_present(window);
    run_for(200);
    hwnds[i] = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
    SetWindowPos(hwnds[i], HWND_TOPMOST, 100, 100, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
  }
  g_assert_true(WindowFromPoint((POINT){ 150, 150 }) == hwnds[1]);
  mouse_through(hwnds[1]);
  g_assert_true(WindowFromPoint((POINT){ 150, 150 }) == hwnds[0]);
  gtk_window_destroy(GTK_WINDOW(above));
  gtk_window_destroy(GTK_WINDOW(below));
}
#endif

int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
  win32_gtk_env_init(); /* as t-code starts: Direct Composition, no Vulkan (which crashes without it) */
#endif
  gtk_test_init(&argc, &argv, NULL);
  g_type_class_ref(GTK_TYPE_WIDGET); /* its signals exist, for a test run by itself */
#ifdef G_OS_WIN32
  g_test_add_func("/gpu/no-client-shadow", test_no_client_shadow);
  g_test_add_func("/gpu/title-bar", test_title_bar);
  g_test_add_func("/gpu/snap-maximize", test_snap_maximize);
  g_test_add_data_func("/gpu/windows-sizes", NULL, test_windows_sizes);
  g_test_add_data_func("/gpu/windows-sizes-key-held", GINT_TO_POINTER(1), test_windows_sizes);
  g_test_add_data_func("/gpu/minimized-maximized", NULL, test_minimized_maximized);
  g_test_add_data_func("/gpu/minimized-maximized-gtk", GINT_TO_POINTER(1), test_minimized_maximized);
  g_test_add_func("/gpu/text-scale", test_text_scale);
  g_test_add_func("/gpu/swap-hint", test_swap_hint);
  g_test_add_func("/gpu/drawn-on-screen", test_drawn_on_screen);
  g_test_add_func("/gpu/resize-draws", test_resize_draws);
  g_test_add_func("/gpu/mouse-through", test_mouse_through);
#endif
  return g_test_run();
}
