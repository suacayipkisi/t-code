/*
 * Moving a window by its title bar on Windows, the way Windows does it (see win32-snap.h).
 */
#include "platform/win32-snap.h"

#ifdef G_OS_WIN32
#include <gdk/win32/gdkwin32.h>
#include <windows.h>
#include <commctrl.h>

#define SUBCLASS_ID 0x74636f64 /* "tcod" */
#define HOOKED "tcode-snap"

static UINT move_message; /* posted to the window: Windows' move starts from its own message loop */
static HWND styled;       /* the window that has the styles of the move, until Windows has snapped it */
static LONG_PTR added;    /* which */
static gboolean moving;

#define UNSTYLE_TIMER 0x7463
#define UNSTYLE_AFTER 1000 /* ms: no snap comes that late */
#ifndef SWP_STATECHANGED   /* undocumented: maximized, minimized or restored (GDK uses it too) */
#define SWP_STATECHANGED 0x8000
#endif

static void unstyle(void)
{
  if (!styled)
    return;
  KillTimer(styled, UNSTYLE_TIMER);
  SetWindowLongPtr(styled, GWL_STYLE, GetWindowLongPtr(styled, GWL_STYLE) & ~added);
  styled = NULL;
}

/* Windows snaps only a window it may resize and maximize: GTK's windows say neither (they draw their
 * own frame), so for the move they do, as GTK does for the window menu. Windows snaps once its move is
 * over: the styles stay until it has (the window's size or state changes) or a second has passed, or a
 * maximized window would only be made as large as the screen. With them Windows would also give the
 * window a frame of its own: meanwhile the whole window stays client area. GTK never sees the button let
 * go inside Windows' move: it gets one afterwards, so it holds no grab. */
static LRESULT CALLBACK frame_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id,
                                   DWORD_PTR data G_GNUC_UNUSED)
{
  LRESULT result;

  if (message == move_message) {
    POINT at;
    int button = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;

    if (!(GetAsyncKeyState(button) & 0x8000)) /* let go already */
      return 0;
    unstyle();
    GetCursorPos(&at);
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    added = (WS_THICKFRAME | WS_MAXIMIZEBOX) & ~style;
    styled = hwnd;
    ReleaseCapture();
    SetWindowLongPtr(hwnd, GWL_STYLE, style | added);
    moving = TRUE;
    DefSubclassProc(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, MAKELPARAM((short)at.x, (short)at.y));
    moving = FALSE;
    SetTimer(hwnd, UNSTYLE_TIMER, UNSTYLE_AFTER, NULL);
    GetCursorPos(&at);
    ScreenToClient(hwnd, &at);
    PostMessage(hwnd, WM_LBUTTONUP, 0, MAKELPARAM((short)at.x, (short)at.y));
    return 0;
  }
  if (hwnd == styled) {
    switch (message) {
      case WM_NCCALCSIZE:
        if (wparam)
          return 0; /* no frame: the client area is the window */
        break;
      case WM_GETMINMAXINFO: /* maximized as a window with a frame: (0, 0) is the work area's corner */
        result = DefSubclassProc(hwnd, message, wparam, lparam);
        ((MINMAXINFO *)lparam)->ptMaxPosition.x = ((MINMAXINFO *)lparam)->ptMaxPosition.y = 0;
        return result;
      case WM_WINDOWPOSCHANGED: /* snapped: GTK sees it, then the styles go */
        result = DefSubclassProc(hwnd, message, wparam, lparam);
        if (!moving &&
            (((WINDOWPOS *)lparam)->flags & SWP_STATECHANGED || !(((WINDOWPOS *)lparam)->flags & SWP_NOSIZE)))
          unstyle();
        return result;
      case WM_TIMER:
        if (wparam == UNSTYLE_TIMER) {
          unstyle();
          return 0;
        }
        break;
      case WM_NCDESTROY: styled = NULL; break;
    }
  }
  if (message == WM_NCDESTROY)
    RemoveWindowSubclass(hwnd, frame_proc, id);
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

/* GTK's own move, for any other button (gtkwindowhandle.c does the same). */
static void gtk_move(GtkWidget *handle, GtkGestureDrag *drag, GdkSurface *surface)
{
  GtkNative *native = gtk_widget_get_native(handle);
  double x, y, native_x, native_y;
  graphene_point_t p;

  gtk_gesture_drag_get_start_point(drag, &x, &y);
  if (!gtk_widget_compute_point(handle, GTK_WIDGET(native), &GRAPHENE_POINT_INIT((float)x, (float)y), &p))
    graphene_point_init(&p, (float)x, (float)y);
  gtk_native_get_surface_transform(native, &native_x, &native_y);
  gdk_toplevel_begin_move(GDK_TOPLEVEL(surface), gtk_gesture_get_device(GTK_GESTURE(drag)),
                          (int)gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(drag)), p.x + native_x,
                          p.y + native_y, gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(drag)));
}

/* In place of the title bar's own drag-update (gtkwindowhandle.c): once the pointer has moved far
 * enough, the move is Windows'. */
static void on_drag_update(GtkGestureDrag *drag, double dx, double dy, GtkWidget *handle)
{
  if (!gtk_drag_check_threshold(handle, 0, 0, (int)dx, (int)dy))
    return;
  gtk_gesture_set_state(GTK_GESTURE(drag), GTK_EVENT_SEQUENCE_CLAIMED);
  GtkNative *native = gtk_widget_get_native(handle);
  GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
  guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(drag));

  if (GTK_IS_WINDOW(native))
    gtk_window_unfullscreen(GTK_WINDOW(native));
  if (GDK_IS_TOPLEVEL(surface)) {
    if (button == GDK_BUTTON_PRIMARY && GDK_IS_WIN32_SURFACE(surface)) {
      HWND hwnd = gdk_win32_surface_get_handle(surface);
      SetWindowSubclass(hwnd, frame_proc, SUBCLASS_ID, 0);
      PostMessage(hwnd, move_message, 0, 0);
    } else
      gtk_move(handle, drag, surface);
  }
  /* the title bar's gestures done with this press, as GTK's handle leaves them */
  GListModel *controllers = gtk_widget_observe_controllers(handle);
  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GtkEventController *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE(controller))
      gtk_event_controller_reset(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
}

/* A title bar realized: its drag gesture's own handler blocked, this one in its place. Left as GTK's
 * when the handler is not found (a GTK that does it differently). */
static gboolean on_realize(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n, const GValue *values,
                           gpointer data G_GNUC_UNUSED)
{
  GObject *widget = n ? g_value_get_object(&values[0]) : NULL;

  if (!GTK_IS_WINDOW_HANDLE(widget) || g_object_get_data(widget, HOOKED))
    return TRUE;
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(widget));
  guint update = g_signal_lookup("drag-update", GTK_TYPE_GESTURE_DRAG);
  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_DRAG(controller) &&
        g_signal_handlers_block_matched(controller, G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DATA, update, 0, NULL, NULL,
                                        widget) > 0) {
      g_signal_connect(controller, "drag-update", G_CALLBACK(on_drag_update), widget);
      g_object_set_data(widget, HOOKED, GINT_TO_POINTER(TRUE));
    }
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  return TRUE; /* stay */
}

void win32_snap_init(void)
{
  if (move_message)
    return;
  move_message = RegisterWindowMessageW(L"TCodeSnapMove");
  g_signal_add_emission_hook(g_signal_lookup("realize", GTK_TYPE_WIDGET), 0, on_realize, NULL, NULL);
}

gboolean win32_snap_hooked(GtkWidget *handle)
{
  return g_object_get_data(G_OBJECT(handle), HOOKED) != NULL;
}

#endif /* G_OS_WIN32 */
