/*
 * The start-up screen (splash.h): a card in the color theme's panel color with t-code's icon, its name,
 * its version and a line that moves along a track, as long as t-code is starting.
 */
#include "window/splash.h"
#include "application/identity.h"
#include "window/palette.h"
#include "window/theme.h"

#ifndef TCODE_VERSION
#define TCODE_VERSION "unknown"
#endif

#define SPLASH "tcode-splash" /* object data on the screen's own GTK window */
#define WIDTH 440             /* its size, at 100% scale */
#define HEIGHT 260
#define ICON 64
#define PERIOD 1600 /* milliseconds the moving line takes to cross the track */

/* Where the moving line is ms after the screen came, its start and end in 0..1 of the track (either may be
 * past an end of it: the caller clips). Eased in and out, so it speeds up and slows down. */
static void line_at(gint64 ms, double *from, double *to)
{
  double x = (double)(ms % PERIOD) / PERIOD, length = 0.35;
  double eased = x < 0.5 ? 2 * x * x : 1 - (2 - 2 * x) * (2 - 2 * x) / 2;

  *from = -length + (1 + length) * eased;
  *to = *from + length;
}

static int radius_of(App *t)
{
  return t->settings.square ? 0 : t->settings.corner_radius;
}

#ifdef G_OS_WIN32
#include <dwmapi.h>
#include <windows.h>

static struct {
  HANDLE thread, ready; /* ready: the window is there (or could not be made) */
  HWND hwnd;
  HICON icon;
  HFONT title_font, version_font;
  COLORREF panel, title, dim, track, accent, border;
  int radius;
  wchar_t *title_text, *version_text;
  ULONGLONG start;
} win;

static COLORREF colorref(PalColor color)
{
  const GdkRGBA *c = palette_rgba(color);
  return RGB((int)(c->red * 255 + 0.5), (int)(c->green * 255 + 0.5), (int)(c->blue * 255 + 0.5));
}

static int CALLBACK font_found(const LOGFONTW *font G_GNUC_UNUSED, const TEXTMETRICW *metric G_GNUC_UNUSED,
                               DWORD type G_GNUC_UNUSED, LPARAM found)
{
  *(BOOL *)found = TRUE;
  return 0;
}

/* Windows 11's own type (Segoe UI Variable), or Windows 10's */
static HFONT make_font(HDC dc, int px, int weight)
{
  LOGFONTW wanted = { .lfCharSet = DEFAULT_CHARSET, .lfFaceName = L"Segoe UI Variable Display" };
  BOOL found = FALSE;

  EnumFontFamiliesExW(dc, &wanted, font_found, (LPARAM)&found, 0);
  return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                     found ? L"Segoe UI Variable Display" : L"Segoe UI");
}

static void fill(HDC dc, int x, int y, int w, int h, COLORREF color)
{
  RECT rect = { x, y, x + w, y + h };
  HBRUSH brush = CreateSolidBrush(color);
  FillRect(dc, &rect, brush);
  DeleteObject(brush);
}

/* Into a bitmap first, then at once: no flicker as the line moves. */
static void paint(HWND hwnd, HDC dc)
{
  RECT client;
  GetClientRect(hwnd, &client);
  int w = client.right, h = client.bottom, dpi = (int)GetDpiForWindow(hwnd);
#define S(px) MulDiv(px, dpi, 96)
  HDC mem = CreateCompatibleDC(dc);
  HBITMAP bitmap = CreateCompatibleBitmap(dc, w, h);
  HGDIOBJ old_bitmap = SelectObject(mem, bitmap);

  fill(mem, 0, 0, w, h, win.panel);
  if (win.icon)
    DrawIconEx(mem, (w - S(ICON)) / 2, S(48), win.icon, S(ICON), S(ICON), 0, NULL, DI_NORMAL);
  SetBkMode(mem, TRANSPARENT);
  HGDIOBJ old_font = SelectObject(mem, win.title_font);
  SetTextColor(mem, win.title);
  RECT line = { 0, S(126), w, S(162) };
  DrawTextW(mem, win.title_text, -1, &line, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
  SelectObject(mem, win.version_font);
  SetTextColor(mem, win.dim);
  line = (RECT){ 0, S(164), w, S(184) };
  DrawTextW(mem, win.version_text, -1, &line, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
  SelectObject(mem, old_font);

  int left = S(56), length = w - 2 * left, top = h - S(40), thick = MAX(S(2), 2);
  double from, to;
  line_at((gint64)(GetTickCount64() - win.start), &from, &to);
  fill(mem, left, top, length, thick, win.track);
  int a = left + (int)(CLAMP(from, 0, 1) * length), b = left + (int)(CLAMP(to, 0, 1) * length);
  if (b > a)
    fill(mem, a, top, b - a, thick, win.accent);
#undef S

  BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
  SelectObject(mem, old_bitmap);
  DeleteObject(bitmap);
  DeleteDC(mem);
}

#define TICK 1
#define GIVE_UP 2 /* t-code never showed a window: not on the screen for ever */

static LRESULT CALLBACK splash_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
  switch (message) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(hwnd, &ps);
      paint(hwnd, dc);
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
      if (wparam == GIVE_UP)
        DestroyWindow(hwnd);
      else
        InvalidateRect(hwnd, NULL, FALSE);
      return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE; /* a click on it changes nothing */
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    default: return DefWindowProcW(hwnd, message, wparam, lparam);
  }
}

static DWORD WINAPI splash_thread(LPVOID data G_GNUC_UNUSED)
{
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  HINSTANCE instance = GetModuleHandleW(NULL);
  WNDCLASSW class = { .style = CS_DROPSHADOW,
                      .lpfnWndProc = splash_proc,
                      .hInstance = instance,
                      .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_APPSTARTING),
                      .lpszClassName = L"TCodeSplash" };
  RegisterClassW(&class);

  /* on the screen with the pointer (where t-code was started from), first 1 px big to learn its scale */
  POINT pointer;
  GetCursorPos(&pointer);
  MONITORINFO monitor = { .cbSize = sizeof monitor };
  GetMonitorInfoW(MonitorFromPoint(pointer, MONITOR_DEFAULTTOPRIMARY), &monitor);
  RECT area = monitor.rcWork;
  win.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"TCodeSplash", win.title_text, WS_POPUP, area.left,
                             area.top, 1, 1, NULL, NULL, instance, NULL);
  if (!win.hwnd) {
    SetEvent(win.ready);
    return 0;
  }
  int dpi = (int)GetDpiForWindow(win.hwnd), w = MulDiv(WIDTH, dpi, 96), h = MulDiv(HEIGHT, dpi, 96);
  SetWindowPos(win.hwnd, NULL, (area.left + area.right - w) / 2, (area.top + area.bottom - h) / 2, w, h,
               SWP_NOZORDER | SWP_NOACTIVATE);

  /* Windows 11 rounds it by 8 or 4 px only (as t-code's windows: platform/win32-gpu.c) */
  DWORD corners = win.radius <= 0 ? DWMWCP_DONOTROUND : win.radius >= 6 ? DWMWCP_ROUND : DWMWCP_ROUNDSMALL;
  DwmSetWindowAttribute(win.hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
  DwmSetWindowAttribute(win.hwnd, DWMWA_BORDER_COLOR, &win.border, sizeof win.border);
  win.icon = LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, MulDiv(ICON, dpi, 96), MulDiv(ICON, dpi, 96), 0);
  HDC dc = GetDC(win.hwnd);
  win.title_font = make_font(dc, MulDiv(28, dpi, 96), FW_SEMIBOLD);
  win.version_font = make_font(dc, MulDiv(13, dpi, 96), FW_NORMAL);
  ReleaseDC(win.hwnd, dc);

  ShowWindow(win.hwnd, SW_SHOWNOACTIVATE);
  /* In front while t-code may still go there (what started it is): Windows lets only the program in front
   * bring up a window, and t-code's comes seconds later. Another window picked meanwhile stays in front. */
  SetForegroundWindow(win.hwnd);
  UpdateWindow(win.hwnd);
  SetEvent(win.ready);
  SetTimer(win.hwnd, TICK, 15, NULL);
  SetTimer(win.hwnd, GIVE_UP, 60000, NULL);
  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (win.icon)
    DestroyIcon(win.icon);
  DeleteObject(win.title_font);
  DeleteObject(win.version_font);
  return 0;
}

void splash_start(App *t)
{
  if (win.thread)
    return;
  palette_select(t->settings.color_theme ? t->settings.color_theme : DEFAULT_COLOR_THEME);
  win.panel = colorref(PAL_PANEL);
  win.title = colorref(PAL_FG_BRIGHT);
  win.dim = colorref(PAL_FG_DIM);
  win.track = colorref(PAL_BORDER);
  win.accent = colorref(PAL_ACCENT);
  win.border = colorref(PAL_BORDER_STRONG);
  win.radius = radius_of(t);
  win.title_text = g_utf8_to_utf16(TCODE_DISPLAY_NAME, -1, NULL, NULL, NULL);
  win.version_text = g_utf8_to_utf16(TCODE_VERSION, -1, NULL, NULL, NULL);
  win.start = GetTickCount64();
  win.ready = CreateEventW(NULL, TRUE, FALSE, NULL);
  win.thread = CreateThread(NULL, 0, splash_thread, NULL, 0, NULL);
  if (!win.thread)
    CloseHandle(win.ready);
}

static void close_screen(void)
{
  if (!win.thread)
    return;
  WaitForSingleObject(win.ready, 2000);
  if (win.hwnd)
    PostMessageW(win.hwnd, WM_CLOSE, 0, 0);
  WaitForSingleObject(win.thread, 2000);
  CloseHandle(win.thread);
  CloseHandle(win.ready);
  g_clear_pointer(&win.title_text, g_free);
  g_clear_pointer(&win.version_text, g_free);
  win.thread = NULL;
  win.hwnd = NULL;
}

static void show_gtk_screen(App *t G_GNUC_UNUSED)
{
}

#else /* GTK's window */

static GtkWidget *screen;
static GtkCssProvider *screen_css;

void splash_start(App *t G_GNUC_UNUSED)
{
}

static void draw_line(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data G_GNUC_UNUSED)
{
  static gint64 start;
  gint64 now = gdk_frame_clock_get_frame_time(gtk_widget_get_frame_clock(GTK_WIDGET(area)));
  double from, to;

  if (!start)
    start = now;
  line_at((now - start) / 1000, &from, &to);
  gdk_cairo_set_source_rgba(cr, palette_rgba(PAL_BORDER));
  cairo_rectangle(cr, 0, 0, w, h);
  cairo_fill(cr);
  from = CLAMP(from, 0, 1) * w;
  to = CLAMP(to, 0, 1) * w;
  if (to > from) {
    gdk_cairo_set_source_rgba(cr, palette_rgba(PAL_ACCENT));
    cairo_rectangle(cr, from, 0, to - from, h);
    cairo_fill(cr);
  }
}

static gboolean move_line(GtkWidget *area, GdkFrameClock *clock G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  gtk_widget_queue_draw(area);
  return G_SOURCE_CONTINUE;
}

static void on_drawn(GdkFrameClock *clock, gboolean *drawn)
{
  *drawn = TRUE;
  g_signal_handlers_disconnect_by_func(clock, on_drawn, drawn);
}

static gboolean stop_waiting(gpointer data)
{
  *(gboolean *)data = TRUE;
  return G_SOURCE_REMOVE;
}

static void show_gtk_screen(App *t)
{
  palette_select(t->settings.color_theme ? t->settings.color_theme : DEFAULT_COLOR_THEME);
  char *css = g_strdup_printf("window." SPLASH " { background: %s; border: 1px solid %s; border-radius: %dpx; }"
                              "window." SPLASH " .title { font-size: 28px; font-weight: 600; color: %s; }"
                              "window." SPLASH " .version { font-size: 13px; color: %s; }",
                              palette_hex(PAL_PANEL), palette_hex(PAL_BORDER_STRONG), radius_of(t),
                              palette_hex(PAL_FG_BRIGHT), palette_hex(PAL_FG_DIM));
  screen_css = gtk_css_provider_new();
  gtk_css_provider_load_from_string(screen_css, css);
  g_free(css);
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(screen_css),
                                             GTK_STYLE_PROVIDER_PRIORITY_USER);

  screen = gtk_window_new();
  g_object_set_data(G_OBJECT(screen), SPLASH, GINT_TO_POINTER(TRUE));
  gtk_widget_add_css_class(screen, SPLASH);
  gtk_window_set_title(GTK_WINDOW(screen), TCODE_DISPLAY_NAME);
  gtk_window_set_decorated(GTK_WINDOW(screen), FALSE);
  gtk_window_set_resizable(GTK_WINDOW(screen), FALSE);
  gtk_window_set_default_size(GTK_WINDOW(screen), WIDTH, HEIGHT);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_margin_top(box, 48);
  gtk_widget_set_margin_start(box, 56);
  gtk_widget_set_margin_end(box, 56);
  /* t-code's own copy of its icon (the system has it only once t-code is installed) */
  GFile *file = g_file_new_for_uri("resource://" TCODE_ICONS_RESOURCE "/scalable/apps/tcode-logo.svg");
  GtkIconPaintable *logo = gtk_icon_paintable_new_for_file(file, ICON, gtk_widget_get_scale_factor(screen));
  GtkWidget *icon = gtk_image_new_from_paintable(GDK_PAINTABLE(logo));
  gtk_image_set_pixel_size(GTK_IMAGE(icon), ICON);
  g_object_unref(logo);
  g_object_unref(file);
  gtk_box_append(GTK_BOX(box), icon);
  GtkWidget *title = gtk_label_new(TCODE_DISPLAY_NAME);
  gtk_widget_add_css_class(title, "title");
  gtk_widget_set_margin_top(title, 12);
  gtk_box_append(GTK_BOX(box), title);
  GtkWidget *version = gtk_label_new(TCODE_VERSION);
  gtk_widget_add_css_class(version, "version");
  gtk_box_append(GTK_BOX(box), version);
  GtkWidget *line = gtk_drawing_area_new();
  gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(line), 2);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(line), draw_line, NULL, NULL);
  gtk_widget_set_vexpand(line, TRUE);
  gtk_widget_set_valign(line, GTK_ALIGN_END);
  gtk_widget_set_margin_bottom(line, 38);
  gtk_widget_add_tick_callback(line, move_line, NULL, NULL);
  gtk_box_append(GTK_BOX(box), line);
  gtk_window_set_child(GTK_WINDOW(screen), box);

  /* on the screen before t-code goes on to build its window, which keeps the main loop busy */
  gboolean drawn = FALSE, late = FALSE;
  gtk_window_present(GTK_WINDOW(screen));
  GdkFrameClock *clock = gtk_widget_get_frame_clock(screen);
  if (clock)
    g_signal_connect(clock, "after-paint", G_CALLBACK(on_drawn), &drawn);
  guint timeout = g_timeout_add(500, stop_waiting, &late);
  while (clock && !drawn && !late)
    g_main_context_iteration(NULL, TRUE);
  if (!late)
    g_source_remove(timeout);
  if (clock && !drawn)
    g_signal_handlers_disconnect_by_func(clock, on_drawn, &drawn);
}

static void close_screen(void)
{
  if (screen)
    gtk_window_destroy(GTK_WINDOW(screen));
  screen = NULL;
  if (screen_css)
    gtk_style_context_remove_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(screen_css));
  g_clear_object(&screen_css);
}

#endif

void splash_close(void)
{
  close_screen();
}

/* t-code's window has drawn itself: the screen goes, a frame later (that frame is on the screen by then) */
static gboolean close_later(gpointer data G_GNUC_UNUSED)
{
  splash_close();
  return G_SOURCE_REMOVE;
}

static void on_window_drawn(GdkFrameClock *clock, gpointer data G_GNUC_UNUSED)
{
  g_signal_handlers_disconnect_by_func(clock, on_window_drawn, NULL);
  g_timeout_add(30, close_later, NULL);
}

static gboolean on_map(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n, const GValue *values,
                       gpointer data G_GNUC_UNUSED)
{
  GObject *widget = n ? g_value_get_object(&values[0]) : NULL;
  GdkFrameClock *clock;

  if (!GTK_IS_WINDOW(widget) || g_object_get_data(widget, SPLASH) ||
      !(clock = gtk_widget_get_frame_clock(GTK_WIDGET(widget))))
    return TRUE; /* not yet */
  g_signal_connect(clock, "after-paint", G_CALLBACK(on_window_drawn), NULL);
  return FALSE; /* the first one is enough */
}

void splash_gtk_up(App *t)
{
  show_gtk_screen(t);
  g_type_ensure(GTK_TYPE_WINDOW);
  g_type_class_unref(g_type_class_ref(GTK_TYPE_WIDGET)); /* "map" exists once the class is made */
  g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0, on_map, NULL, NULL);
}
