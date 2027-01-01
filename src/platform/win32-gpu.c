/*
 * Drawing on the graphics card on Windows, GTK's side of it (see win32-gpu.h).
 */
#include "platform/win32-gpu.h"

#ifdef G_OS_WIN32
#include <gdk/win32/gdkwin32.h>
#include <windows.h>
#include <dwmapi.h>

#include "platform/win32.h"

/* The first words of GTK 4.24's GdkDisplayPrivate: gl_context and gl_error, then with EGL (MSYS2's
 * build has it) egl_display, egl_config and egl_config_high_depth, then the bits rgba, composited,
 * shadow_width and input_shapes. Both places are tried; a word is taken only when its four bits are
 * what the public getters say. */
#define SHADOW_BIT 4u

gboolean win32_gpu_no_client_shadow(GdkDisplay *display)
{
  static const int pointers_before[] = { 5, 2 };
  gpointer klass = g_type_class_ref(GDK_TYPE_DISPLAY);
  gint offset = g_type_class_get_instance_private_offset(klass);
  guint want = (gdk_display_is_rgba(display) ? 1u : 0u) | (gdk_display_is_composited(display) ? 2u : 0u) |
               (gdk_display_supports_shadow_width(display) ? SHADOW_BIT : 0u) |
               (gdk_display_supports_input_shapes(display) ? 8u : 0u);

  g_type_class_unref(klass);
  if (!(want & SHADOW_BIT))
    return TRUE;
  for (guint i = 0; i < G_N_ELEMENTS(pointers_before); i++) {
    guint *bits = (guint *)((char *)display + offset + pointers_before[i] * (int)sizeof(gpointer));
    if ((*bits & 0xf) != want)
      continue;
    *bits &= ~SHADOW_BIT;
    if (!gdk_display_supports_shadow_width(display) && gdk_display_is_rgba(display) == !!(want & 1) &&
        gdk_display_is_composited(display) == !!(want & 2))
      return TRUE;
    *bits |= SHADOW_BIT; /* not that bit after all */
  }
  return FALSE;
}

/* What Direct Composition would show black, gone: a window's shadow and rounded corners (Windows resizes
 * it from just inside its edges, platform/win32-snap.c: a 1 px border is all that shows), a menu's,
 * tooltip's or GtkSourceView's hover's and completion's (their margin for it too), the transparent part of what is dragged. The corners Windows rounds instead (set_corners). Above the user's theme. */
static const char *const css =
    "window.csd { box-shadow: none; border-radius: 0; margin: 0; padding: 0;"
    "  border: 1px solid var(--tc-border-strong); background: var(--tc-frame); }"
    "window.csd.maximized, window.csd.fullscreen { padding: 0; border: none; }"
    "popover > contents, popover.background > contents, GtkSourceAssistant > contents"
    "  { box-shadow: none; border-radius: 0; }"
    /* GtkSourceView's hover and completion: a margin round them for their shadow,
                                * and rounded inside it */
    "GtkSourceAssistant, GtkSourceAssistant.completion, GtkSourceAssistant.completion.above-line"
    "  { margin: 0; box-shadow: none; outline: none; border-radius: 0; }"
    "tooltip, tooltip.background { box-shadow: none; border-radius: 0; }"
    "dnd { background: var(--tc-raised); }";

static int radius = 10; /* the corner radius setting, 0 for the square theme */

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE /* Windows 11's, missing from older headers */
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#define DWMWCP_DONOTROUND 1
#define DWMWCP_ROUND 2
#define DWMWCP_ROUNDSMALL 3
#endif

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#define BORDER_NONE 0xFFFFFFFE    /* DWMWA_COLOR_NONE */
#define BORDER_DEFAULT 0xFFFFFFFF /* DWMWA_COLOR_DEFAULT */

/* Rounded corners drawn by Windows (11; earlier ones ignore it), which cuts the surface itself: nothing
 * transparent left. A window's as large as Windows' own, a menu's or tooltip's small; square for the
 * square theme. A maximized or full screen window square and without the thin border Windows draws round
 * a rounded one: it would show the window behind at the screen's edges and corners. */
static void set_corners(GtkNative *native)
{
  GdkSurface *surface = gtk_native_get_surface(native);
  gboolean whole = GTK_IS_WINDOW(native) &&
                   (gtk_window_is_maximized(GTK_WINDOW(native)) || gtk_window_is_fullscreen(GTK_WINDOW(native)));
  /* Windows rounds by 8 px or 4 px only: the nearer of them to what the setting gives the panels (windows)
   * or menus (half as much: popups) */
  DWORD corners = radius <= 0 || whole                   ? DWMWCP_DONOTROUND
                  : GTK_IS_WINDOW(native) && radius >= 6 ? DWMWCP_ROUND
                                                         : DWMWCP_ROUNDSMALL;
  DWORD border = whole ? BORDER_NONE : BORDER_DEFAULT;

  if (!surface || !GDK_IS_WIN32_SURFACE(surface))
    return;
  HWND hwnd = gdk_win32_surface_get_handle(surface);
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
  DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof border);
}

static void on_window_state(GObject *window, GParamSpec *pspec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  if (gtk_widget_get_mapped(GTK_WIDGET(window)))
    set_corners(GTK_NATIVE(window));
}

static gboolean on_map(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n, const GValue *values,
                       gpointer data G_GNUC_UNUSED)
{
  GObject *widget = n ? g_value_get_object(&values[0]) : NULL;

  if (!GTK_IS_NATIVE(widget))
    return TRUE;
  set_corners(GTK_NATIVE(widget));
  if (GTK_IS_WINDOW(widget) && !g_object_get_data(widget, "tcode-corners")) {
    g_object_set_data(widget, "tcode-corners", GINT_TO_POINTER(TRUE));
    g_signal_connect(widget, "notify::maximized", G_CALLBACK(on_window_state), NULL);
    g_signal_connect(widget, "notify::fullscreened", G_CALLBACK(on_window_state), NULL);
  }
  return TRUE; /* stay */
}

/* A popover's arrow sits in a transparent corner of its surface: none. */
static gboolean no_arrow(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n, const GValue *values,
                         gpointer data G_GNUC_UNUSED)
{
  GObject *widget = n ? g_value_get_object(&values[0]) : NULL;

  if (GTK_IS_POPOVER(widget) && gtk_popover_get_has_arrow(GTK_POPOVER(widget)))
    gtk_popover_set_has_arrow(GTK_POPOVER(widget), FALSE);
  return TRUE; /* stay */
}

/* GTK tells OpenGL which rectangles of a frame changed (GL_WIN_swap_hint). NVIDIA's driver shows them one after
 * the other: for a frame the top of a window was new and its bottom still the old one. */
#define SWAP_HINT "glAddSwapHintRectWIN"

typedef PROC(WINAPI *GetAddress)(LPCSTR name);
static GetAddress gl_address;
static const char *(WINAPI *gl_string)(unsigned int name);

gboolean win32_gpu_hides(const char *function, const char *vendor)
{
  return strcmp(function, SWAP_HINT) == 0 && vendor && g_str_has_prefix(vendor, "NVIDIA");
}

static PROC WINAPI address_for_gtk(LPCSTR name)
{
  return win32_gpu_hides(name, gl_string(0x1F00)) ? NULL : gl_address(name); /* GL_VENDOR */
}

/* GTK looks that function up through libepoxy's public pointer to wglGetProcAddress, and does without it when
 * there is none: a frame is then shown whole. What changed is still all that is drawn. libepoxy writes its
 * pointers anew when the current context changes for the first time: that is made to happen before. */
static void show_frames_whole(GdkDisplay *display)
{
  HMODULE gl = GetModuleHandleW(L"opengl32.dll"), epoxy = GetModuleHandleW(L"libepoxy-0.dll");
  GetAddress *looked_up = epoxy ? (GetAddress *)(void *)GetProcAddress(epoxy, "epoxy_wglGetProcAddress") : NULL;
  void (*changed)(void) =
      epoxy ? (void (*)(void))(void *)GetProcAddress(epoxy, "epoxy_handle_external_wglMakeCurrent") : NULL;

  gl_address = gl ? (GetAddress)(void *)GetProcAddress(gl, "wglGetProcAddress") : NULL;
  gl_string = gl ? (const char *(WINAPI *)(unsigned int))(void *)GetProcAddress(gl, "glGetString") : NULL;
  if (!looked_up || !changed || !gl_address || !gl_string || !gdk_display_prepare_gl(display, NULL))
    return;
  gdk_gl_context_clear_current();
  changed();
  *looked_up = address_for_gtk;
}

void win32_gpu_look(GdkDisplay *display)
{
  static gboolean done;

  if (done || !win32_gpu_drawing())
    return;
  done = TRUE;
  show_frames_whole(display);
  if (!win32_gpu_no_client_shadow(display))
    g_warning("GTK's shadow flag was not where it was looked for: windows may show a black edge (GTK %u.%u.%u)",
              gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version());
  GtkCssProvider *provider = gtk_css_provider_new();
  gtk_css_provider_load_from_string(provider, css);
  gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider),
                                             GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
  g_object_unref(provider);
  g_signal_add_emission_hook(g_signal_lookup("realize", GTK_TYPE_WIDGET), 0, no_arrow, NULL, NULL);
  g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0, on_map, NULL, NULL);
}

void win32_gpu_set_corner_radius(int px)
{
  radius = px;
  if (!win32_gpu_drawing())
    return;
  GList *windows = gtk_window_list_toplevels();
  for (GList *w = windows; w; w = w->next)
    if (gtk_widget_get_mapped(w->data))
      set_corners(GTK_NATIVE(w->data));
  g_list_free(windows);
}

/* The window GTK draws in -------------------------------------------------------------------- */

/* GTK 4.24 draws with OpenGL in a hidden window, owned by the one on the screen, and Direct Composition shows
 * its content there. It stays at 0, 0 of the main screen, and what of it is over no screen is not drawn: on a
 * second screen higher than the main one, a window's bottom was missing. */
#define DRAWN_IN L"GdkWin32GL"

static gboolean fits(const RECT *screen, int width, int height)
{
  return width <= screen->right - screen->left && height <= screen->bottom - screen->top;
}

POINT win32_gpu_place(const RECT *screens, int n, const RECT *window)
{
  int width = window->right - window->left, height = window->bottom - window->top;

  for (int i = 0; i < n; i++)
    if (fits(&screens[i], width, height))
      return (POINT){ screens[i].left, screens[i].top };
  return (POINT){ window->left, window->top };
}

typedef struct {
  RECT rects[16];
  int n;
} Screens;

static BOOL CALLBACK add_screen(HMONITOR monitor G_GNUC_UNUSED, HDC dc G_GNUC_UNUSED, LPRECT rect, LPARAM data)
{
  Screens *screens = (Screens *)data;

  screens->rects[screens->n++] = *rect;
  return screens->n < (int)G_N_ELEMENTS(screens->rects);
}

typedef struct {
  HWND owner, found;
} Drawn;

static BOOL CALLBACK find_drawn(HWND hwnd, LPARAM data)
{
  Drawn *drawn = (Drawn *)data;
  wchar_t name[32];

  if (GetWindow(hwnd, GW_OWNER) != drawn->owner || !GetClassNameW(hwnd, name, G_N_ELEMENTS(name)) ||
      wcscmp(name, DRAWN_IN) != 0)
    return TRUE;
  drawn->found = hwnd;
  return FALSE;
}

HWND win32_gpu_drawn_in(HWND hwnd)
{
  Drawn drawn = { .owner = hwnd };

  EnumThreadWindows(GetCurrentThreadId(), find_drawn, (LPARAM)&drawn);
  return drawn.found;
}

void win32_gpu_follow_screen(HWND hwnd)
{
  MONITORINFO own = { .cbSize = sizeof own };
  Screens screens = { .n = 1 }; /* the window's own first */
  RECT rect, now;
  HWND drawn;

  if (!win32_gpu_drawing() || IsIconic(hwnd) || !(drawn = win32_gpu_drawn_in(hwnd)) || !GetWindowRect(hwnd, &rect) ||
      !GetWindowRect(drawn, &now) || !GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &own))
    return;
  screens.rects[0] = own.rcMonitor;
  if (!fits(&own.rcMonitor, rect.right - rect.left, rect.bottom - rect.top))
    EnumDisplayMonitors(NULL, NULL, add_screen, (LPARAM)&screens);
  POINT place = win32_gpu_place(screens.rects, screens.n, &rect);
  if (place.x == now.left && place.y == now.top)
    return;
  SetWindowPos(drawn, NULL, place.x, place.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
  InvalidateRect(hwnd, NULL, FALSE); /* all of it drawn again, also what was over no screen */
}

#endif /* G_OS_WIN32 */
