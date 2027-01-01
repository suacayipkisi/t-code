/*
 * Moving a window by its title bar on Windows, the way Windows does it (see win32-snap.h).
 */
#include "platform/win32-snap.h"

#ifdef G_OS_WIN32
#include "platform/win32-gpu.h"
#include <gdk/win32/gdkwin32.h>
#include <windows.h>
#include <commctrl.h>
#include <string.h>

#define SUBCLASS_ID 0x74636f64 /* "tcod" */
#define HOOKED "tcode-snap"

static UINT move_message;     /* posted to the window: Windows' move starts from its own message loop */
static UINT maximize_message; /* posted: the window filled the screen without being maximized */
static RECT before;           /* the window's place when its move began: a maximized one goes back there */
static gboolean restoring;    /* a maximized window being given its size back by GTK, for the move to start */
static double grab_x;         /* where in it the pointer held the maximized window: a share of its width */
static int grab_y;            /* and pixels from its top */
static gboolean moving;

/* Snapped to the top, the window fills the work area but Windows does not maximize it (GTK's windows
 * cannot be, for Windows: they have no frame of its own): then GTK keeps its border and padding, and a
 * drag does not bring its size back. Windows may leave out what it takes for the invisible part of a
 * frame: up to 16 px (at 100 %) on each side. */
static gboolean filled_not_maximized(HWND hwnd)
{
  RECT rect, work;
  MONITORINFO monitor = { .cbSize = sizeof monitor };
  int slack = MulDiv(16, (int)GetDpiForWindow(hwnd), 96);

  if (IsZoomed(hwnd) || !GetWindowRect(hwnd, &rect) ||
      !GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
    return FALSE;
  work = monitor.rcWork;
  return rect.left >= work.left && rect.top >= work.top && rect.right <= work.right && rect.bottom <= work.bottom &&
         rect.left - work.left <= slack && rect.top - work.top <= slack && work.right - rect.right <= slack &&
         work.bottom - rect.bottom <= slack;
}

/* The place to come back to, in workspace coordinates (the primary monitor's work area's corner is 0, 0). */
static RECT to_workspace(RECT rect, int sign)
{
  MONITORINFO primary = { .cbSize = sizeof primary };

  if (GetMonitorInfo(MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &primary))
    OffsetRect(&rect, sign * (primary.rcMonitor.left - primary.rcWork.left),
               sign * (primary.rcMonitor.top - primary.rcWork.top));
  return rect;
}

/* ... so GTK maximizes it, as for a double click on the title bar (maximized by Windows alone, it is
 * given GTK's size again at once), and once it is, it gets the place it had before the move to come back
 * to. */
static gboolean remember_before; /* maximized by GTK at a snap: still to be told where it comes back to */

static void maximize(HWND hwnd, GtkWindow *window)
{
  if (!window || !filled_not_maximized(hwnd))
    return;
  remember_before = TRUE;
  gtk_window_maximize(window);
}

static void set_before(HWND hwnd)
{
  WINDOWPLACEMENT place = { .length = sizeof place };

  remember_before = FALSE;
  if (!IsZoomed(hwnd) || !GetWindowPlacement(hwnd, &place))
    return;
  place.rcNormalPosition = to_workspace(before, 1);
  place.showCmd = SW_SHOWMAXIMIZED;
  place.flags = 0;
  SetWindowPlacement(hwnd, &place);
}

/* Where a move left the window last, when Windows snapped it to a side: dragged away again, it gets its
 * size from before back before the move here starts, at its old place, no longer under the pointer. */
static HWND snapped;
static RECT snapped_rect;

/* ... so it comes under the pointer, held where it was held in its snapped place: as much of its width
 * in, as far down. Snapped some other way (Win+arrow), it is held in the middle of its title bar. */
static void under_pointer(HWND hwnd, POINT at, RECT *rect)
{
  int width = rect->right - rect->left, height = rect->bottom - rect->top;
  double share = 0.5;
  int down = MulDiv(16, (int)GetDpiForWindow(hwnd), 96);

  if (hwnd == snapped && snapped_rect.right > snapped_rect.left) {
    share = CLAMP((double)(at.x - snapped_rect.left) / (snapped_rect.right - snapped_rect.left), 0.0, 1.0);
    down = CLAMP(at.y - snapped_rect.top, 0, height - 1);
  }
  rect->left = at.x - (int)(share * width);
  rect->top = at.y - down;
  rect->right = rect->left + width;
  rect->bottom = rect->top + height;
  SetWindowPos(hwnd, NULL, rect->left, rect->top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static gboolean button_down(void)
{
  return GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000;
}

/* Windows' own move, with Snap; GTK never sees the button let go inside it, so it gets one afterwards
 * and holds no grab. Windows snaps only a window it may resize and maximize, as it sees it when the move
 * starts: GTK's windows say neither (they draw their own frame), so they do then, as GDK does for the
 * window menu. GDK puts its own styles back as soon as GTK lays the window out again, the move goes on
 * snapping. Meanwhile they would give the window a frame of Windows': it stays all client area. A maximized window Windows does not move (it has no frame of Windows'): GTK gives it
 * its size back first, and it comes under the pointer where it was held, as Windows does. */
static void move(HWND hwnd, GtkWindow *window, gboolean restored)
{
  POINT at;
  RECT rect;

  if (!button_down()) /* let go already */
    return;
  GetCursorPos(&at);
  GetWindowRect(hwnd, &rect);
  if (IsZoomed(hwnd)) {
    if (!window)
      return;
    grab_x = (double)(at.x - rect.left) / MAX(rect.right - rect.left, 1);
    grab_y = at.y - rect.top;
    restoring = TRUE;
    gtk_window_unmaximize(window);
    return;
  }
  if (restored) {
    int width = rect.right - rect.left;
    OffsetRect(&rect, at.x - (int)(grab_x * width) - rect.left, at.y - grab_y - rect.top);
    SetWindowPos(hwnd, NULL, rect.left, rect.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  } else if (!PtInRect(&rect, at))
    under_pointer(hwnd, at, &rect);
  before = rect;
  ReleaseCapture();
  LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE), added = (WS_THICKFRAME | WS_MAXIMIZEBOX) & ~style;
  SetWindowLongPtr(hwnd, GWL_STYLE, style | added);
  moving = TRUE;
  DefSubclassProc(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, MAKELPARAM((short)at.x, (short)at.y));
  moving = FALSE;
  snapped = NULL;
  if (GetWindowRect(hwnd, &rect) && !EqualRect(&rect, &before) &&
      (rect.right - rect.left != before.right - before.left || rect.bottom - rect.top != before.bottom - before.top)) {
    snapped = hwnd; /* its size changed in the move: Windows snapped it */
    snapped_rect = rect;
  }
  SetWindowLongPtr(hwnd, GWL_STYLE, GetWindowLongPtr(hwnd, GWL_STYLE) & ~added);
  if (filled_not_maximized(hwnd))
    PostMessage(hwnd, maximize_message, 0, 0);
  GetCursorPos(&at);
  ScreenToClient(hwnd, &at);
  PostMessage(hwnd, WM_LBUTTONUP, 0, MAKELPARAM((short)at.x, (short)at.y));
}

/* Resized from its edges by Windows, as its own windows are: within a few pixels inside the window
 * (GTK's own resize strip would have to show, as padding round it), corners a little wider. Only when GTK
 * leaves no strip outside the window for that (drawing on the graphics card: platform/win32-gpu.h); none
 * while maximized or full screen, or when the window may not be resized. */
static LRESULT edge_hit(HWND hwnd, GtkWindow *window, LPARAM lparam)
{
  POINT at = { (short)LOWORD(lparam), (short)HIWORD(lparam) };
  RECT rect;

  if (!window || gdk_display_supports_shadow_width(gtk_widget_get_display(GTK_WIDGET(window))) ||
      !gtk_window_get_resizable(window) || IsZoomed(hwnd) || gtk_window_is_fullscreen(window) ||
      !GetWindowRect(hwnd, &rect) || !PtInRect(&rect, at))
    return HTNOWHERE;
  int dpi = (int)GetDpiForWindow(hwnd), edge = MulDiv(5, dpi, 96), corner = MulDiv(14, dpi, 96);
  gboolean left = at.x < rect.left + edge, right = at.x >= rect.right - edge;
  gboolean top = at.y < rect.top + edge, bottom = at.y >= rect.bottom - edge;
  gboolean near_left = at.x < rect.left + corner, near_right = at.x >= rect.right - corner;
  gboolean near_top = at.y < rect.top + corner, near_bottom = at.y >= rect.bottom - corner;

  if ((top && near_left) || (left && near_top))
    return HTTOPLEFT;
  if ((top && near_right) || (right && near_top))
    return HTTOPRIGHT;
  if ((bottom && near_left) || (left && near_bottom))
    return HTBOTTOMLEFT;
  if ((bottom && near_right) || (right && near_bottom))
    return HTBOTTOMRIGHT;
  return left ? HTLEFT : right ? HTRIGHT : top ? HTTOP : bottom ? HTBOTTOM : HTNOWHERE;
}

#define SNAP_STYLES (WS_THICKFRAME | WS_MAXIMIZEBOX)

/* A window GTK maximized and Windows gave its size back (Win+Down, Win+Left, the taskbar's menu): GDK still
 * holds on to the maximized size, and wrote it over every other one from then on. GTK gives the size back too,
 * and the window goes where Windows had put it. One Windows maximized (Win+Up) got its old size again from
 * GTK, which maximizes it too now. */
static UINT settle_message;
static RECT settled;
static gboolean settling;

static void settle(HWND hwnd, GtkWindow *window)
{
  GdkSurface *surface = window ? gtk_native_get_surface(GTK_NATIVE(window)) : NULL;

  /* back from the taskbar, GTK may not know it yet: asked for anything now, it minimizes the window again */
  if (!surface || IsIconic(hwnd) || (gdk_toplevel_get_state(GDK_TOPLEVEL(surface)) & GDK_TOPLEVEL_STATE_MINIMIZED))
    return;
  settling = TRUE;
  if (IsZoomed(hwnd)) {
    gtk_window_maximize(window);
  } else {
    gtk_window_unmaximize(window);
    SetWindowPos(hwnd, NULL, settled.left, settled.top, settled.right - settled.left, settled.bottom - settled.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
  }
  settling = FALSE;
}

/* While the Windows key is held, the window says it may be resized and maximized, as in move(): Win+arrow
 * snaps only such windows. */
static UINT hold_message;
static HWND held;

static void hold(HWND hwnd, gboolean on)
{
  LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);

  held = on ? hwnd : NULL;
  SetWindowLongPtr(hwnd, GWL_STYLE, on ? style | SNAP_STYLES : style & ~SNAP_STYLES);
}

/* GDK reckons with the frame a window with those styles has, and this one has none (WM_NCCALCSIZE): what it
 * adds for it as it sets a size is taken off again, and its taking the styles away changes no size. */
static void without_frame(HWND hwnd, WINDOWPOS *pos)
{
  LONG style = GetWindowLong(hwnd, GWL_STYLE), exstyle = GetWindowLong(hwnd, GWL_EXSTYLE);
  RECT frame = { 0 };

  if ((pos->flags & (SWP_FRAMECHANGED | SWP_NOREPOSITION)) == (SWP_FRAMECHANGED | SWP_NOREPOSITION)) {
    pos->flags |= SWP_NOSIZE | SWP_NOMOVE; /* _gdk_win32_surface_update_style_bits() */
  } else if ((style & WS_THICKFRAME) && pos->flags == (SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER) &&
             AdjustWindowRectEx(&frame, style, FALSE, exstyle)) { /* gdk_win32_surface_resize() */
    pos->cx -= frame.right - frame.left;
    pos->cy -= frame.bottom - frame.top;
  }
}

/* GTK 4.24 scales by whole numbers here: at 125, 150 or 175 % everything stayed as at 100 %, small beside
 * the other programs. The text grows by what GTK leaves out, and the rows with it; the icons stay. One
 * setting for all windows: the last one to change screens decides. The user's own gtk-xft-dpi stays. */
static int text_dpi(int dpi)
{
  return dpi * 1024 / MAX(dpi / 96, 1);
}

static void scale_text(int dpi)
{
  static int ours; /* what was set here last */
  GtkSettings *settings = gtk_settings_get_default();
  int now = 0;

  if (!settings || dpi <= 0)
    return;
  g_object_get(settings, "gtk-xft-dpi", &now, NULL);
  if (now > 0 && now != 96 * 1024 && now != ours)
    return;
  ours = text_dpi(dpi);
  if (ours != now)
    g_object_set(settings, "gtk-xft-dpi", ours, NULL);
}

/* Resized from an edge, each step is drawn before the next. GDK runs the main loop ten times at a step for
 * that, but whatever else is ready goes before the frame, which came many steps later: the edge moved without
 * its content, unevenly. The frame clock's source is first now, and due at once unless the screen could not
 * show it yet. Without it (another GTK, nothing to draw) all is as GDK does it. */
static gboolean sizing;

static void draw_now(GtkWindow *window, gint64 drawn)
{
  static gint64 last; /* when a frame was last asked for here, in µs */
  GdkFrameClock *clock = gtk_widget_get_frame_clock(GTK_WIDGET(window));
  GSource *frame;

  if (!clock || gdk_frame_clock_get_frame_counter(clock) != drawn) /* drawn already */
    return;
  frame = g_main_context_find_source_by_funcs_user_data(NULL, &g_timeout_funcs, clock);
  if (!frame)
    return;
  gint64 now = g_get_monotonic_time(), interval = 0;
  gdk_frame_clock_get_refresh_info(clock, 0, &interval, NULL);
  g_source_set_priority(frame, G_PRIORITY_HIGH);
  if (now - last >= interval)
    g_source_set_ready_time(frame, 0);
  last = now;
  g_main_context_iteration(NULL, FALSE);
}

static LRESULT CALLBACK frame_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data)
{
  GtkWindow *window = GTK_IS_WINDOW((gpointer)data) ? GTK_WINDOW((gpointer)data) : NULL;
  LRESULT result;

  if (message == move_message) {
    move(hwnd, window, wparam != 0);
    return 0;
  }
  if (message == maximize_message) {
    if (wparam)
      set_before(hwnd);
    else
      maximize(hwnd, window);
    return 0;
  }
  if (message == settle_message) {
    settle(hwnd, window);
    return 0;
  }
  if (message == WM_WINDOWPOSCHANGED)
    win32_gpu_follow_screen(hwnd); /* before GDK draws its new size */
  if (message == WM_WINDOWPOSCHANGED && !restoring && !moving && !settling) {
    gboolean zoomed = IsZoomed(hwnd), was = window && gtk_window_is_maximized(window);
    if (window && was != zoomed && !IsIconic(hwnd) && !gtk_window_is_fullscreen(window)) {
      GetWindowRect(hwnd, &settled);
      PostMessage(hwnd, settle_message, 0, 0);
    }
  }
  if (message == WM_WINDOWPOSCHANGED && (remember_before || restoring)) {
    result = DefSubclassProc(hwnd, message, wparam, lparam); /* GTK sees it first */
    if (remember_before && IsZoomed(hwnd)) {
      remember_before = FALSE;
      PostMessage(hwnd, maximize_message, 1, 0);
    } else if (restoring && !IsZoomed(hwnd)) {
      restoring = FALSE;
      PostMessage(hwnd, move_message, 1, 0);
    }
    return result;
  }
  if (message == WM_DPICHANGED) {
    result = DefSubclassProc(hwnd, message, wparam, lparam);
    scale_text(LOWORD(wparam));
    return result;
  }
  if (message == WM_WINDOWPOSCHANGED && sizing && window && !(((WINDOWPOS *)lparam)->flags & SWP_NOSIZE)) {
    GdkFrameClock *clock = gtk_widget_get_frame_clock(GTK_WIDGET(window));
    gint64 drawn = clock ? gdk_frame_clock_get_frame_counter(clock) : 0;
    result = DefSubclassProc(hwnd, message, wparam, lparam);
    draw_now(window, drawn);
    return result;
  }
  if (message == WM_NCHITTEST) {
    LRESULT hit = edge_hit(hwnd, window, lparam);
    if (hit != HTNOWHERE)
      return hit;
  }
  if (message == WM_NCLBUTTONDOWN && wparam >= HTLEFT && wparam <= HTBOTTOMRIGHT) {
    /* Windows resizes only a window it may resize: for the size loop, as for the move (see move()) */
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE), added = WS_THICKFRAME & ~style;
    SetWindowLongPtr(hwnd, GWL_STYLE, style | added);
    moving = sizing = TRUE;
    result = DefSubclassProc(hwnd, message, wparam, lparam);
    moving = sizing = FALSE;
    SetWindowLongPtr(hwnd, GWL_STYLE, GetWindowLongPtr(hwnd, GWL_STYLE) & ~added);
    return result;
  }
  if (message == WM_KEYDOWN && (wparam == VK_LWIN || wparam == VK_RWIN) && held != hwnd && window &&
      gtk_window_get_resizable(window) && !gtk_window_is_fullscreen(window))
    hold(hwnd, TRUE);
  if (held == hwnd && ((message == WM_KEYUP && (wparam == VK_LWIN || wparam == VK_RWIN)) || message == WM_KILLFOCUS))
    SetTimer(hwnd, SUBCLASS_ID, 500, NULL); /* the shell snaps a moment after the keys */
  if (message == WM_TIMER && wparam == SUBCLASS_ID) {
    if (GetAsyncKeyState(VK_LWIN) >= 0 && GetAsyncKeyState(VK_RWIN) >= 0) { /* else it looks again */
      KillTimer(hwnd, SUBCLASS_ID);
      if (held == hwnd)
        hold(hwnd, FALSE);
    }
    return 0;
  }
  if (held == hwnd && message == WM_STYLECHANGED && (int)wparam == GWL_STYLE &&
      !(((STYLESTRUCT *)lparam)->styleNew & WS_THICKFRAME))
    PostMessage(hwnd, hold_message, 0, 0); /* GDK takes them away at every layout */
  if (message == hold_message) {
    if (held == hwnd)
      hold(hwnd, TRUE);
    return 0;
  }
  if ((moving || held == hwnd) && message == WM_WINDOWPOSCHANGING)
    without_frame(hwnd, (WINDOWPOS *)lparam);
  if (message == WM_NCCALCSIZE && wparam && (moving || held == hwnd))
    return 0; /* no frame: the client area is the window */
  if (message == WM_NCDESTROY) {
    if (held == hwnd)
      held = NULL;
    RemoveWindowSubclass(hwnd, frame_proc, id);
  }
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
      SetWindowSubclass(hwnd, frame_proc, SUBCLASS_ID, (DWORD_PTR)native);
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

/* A tooltip lets the mouse through to what is under it. On Linux its surface takes no input; on Windows it
 * did: one above the pointer is 4 px from it, so the mouse moving up a little was on the tooltip and off the
 * row it belongs to, which hid it, which put the mouse on the row again: it flickered. */
static LRESULT CALLBACK tooltip_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id,
                                     DWORD_PTR data G_GNUC_UNUSED)
{
  if (message == WM_NCHITTEST)
    return HTTRANSPARENT;
  if (message == WM_NCDESTROY)
    RemoveWindowSubclass(hwnd, tooltip_proc, id);
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

/* GTK makes the window it draws in with the first frame, after the last message about the window's place. */
static void on_drawn(GdkFrameClock *clock G_GNUC_UNUSED, GtkWidget *window)
{
  GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));

  if (surface && GDK_IS_WIN32_SURFACE(surface))
    win32_gpu_follow_screen(gdk_win32_surface_get_handle(surface));
}

static void mouse_through(HWND hwnd)
{
  SetWindowSubclass(hwnd, tooltip_proc, SUBCLASS_ID, 0);
}

/* A title bar realized: its drag gesture's own handler blocked, this one in its place. Left as GTK's
 * when the handler is not found (a GTK that does it differently). */
static gboolean on_realize(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n, const GValue *values,
                           gpointer data G_GNUC_UNUSED)
{
  GObject *widget = n ? g_value_get_object(&values[0]) : NULL;

  if (GTK_IS_WINDOW(widget) && gtk_window_get_titlebar(GTK_WINDOW(widget))) { /* decorated by GTK */
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(widget));
    if (GDK_IS_WIN32_SURFACE(surface)) {
      HWND hwnd = gdk_win32_surface_get_handle(surface);
      SetWindowSubclass(hwnd, frame_proc, SUBCLASS_ID, (DWORD_PTR)widget);
      scale_text((int)GetDpiForWindow(hwnd));
      g_signal_connect_object(gdk_surface_get_frame_clock(surface), "after-paint", G_CALLBACK(on_drawn), widget, 0);
    }
    return TRUE;
  }
  if (GTK_IS_NATIVE(widget) && strcmp(G_OBJECT_TYPE_NAME(widget), "GtkTooltipWindow") == 0) { /* a private type */
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(widget));
    if (GDK_IS_WIN32_SURFACE(surface))
      mouse_through(gdk_win32_surface_get_handle(surface));
    return TRUE;
  }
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
  maximize_message = RegisterWindowMessageW(L"TCodeSnapMaximize");
  settle_message = RegisterWindowMessageW(L"TCodeSnapSettle");
  hold_message = RegisterWindowMessageW(L"TCodeSnapHold");
  scale_text((int)GetDpiForSystem()); /* the main screen's; each window says its own once it is there */
  g_signal_add_emission_hook(g_signal_lookup("realize", GTK_TYPE_WIDGET), 0, on_realize, NULL, NULL);
}

gboolean win32_snap_hooked(GtkWidget *handle)
{
  return g_object_get_data(G_OBJECT(handle), HOOKED) != NULL;
}

#endif /* G_OS_WIN32 */
