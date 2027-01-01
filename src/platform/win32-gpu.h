/*
 * Drawing on the graphics card on Windows, GTK's side of it (win32_gtk_env_init in win32.h turns it on).
 * GTK draws there through Direct Composition, which shows what GTK leaves transparent as black: the shadow
 * strip around a window, a menu's shadow and rounded corners, its arrow. Nothing transparent is left.
 */
#pragma once

#include <gtk/gtk.h>

#ifdef G_OS_WIN32
#include <windows.h>

/* GTK leaves a transparent strip of at least 12 px around a window it decorates itself, for its shadow and
 * to be resized from, whenever the display says it can draw shadows, which on Windows it always says, and
 * no public call says otherwise. This clears that private flag, only once the public getters agree it is
 * the right bit; TRUE when the display no longer claims shadows. GTK then resizes a window from its own
 * CSS border and padding instead. Before any window is realized. */
gboolean win32_gpu_no_client_shadow(GdkDisplay *display);

/* When drawing is on the graphics card: the above, CSS without shadows, CSS rounded corners or a resize
 * strip outside the window, corners Windows rounds instead, and menus without arrows. Before the first window. */
void win32_gpu_look(GdkDisplay *display);

/* The corners Windows 11 draws on windows, menus and tooltips, after the corner radius setting (0: square,
 * also for the square theme). It has only two sizes: windows are rounded by 8 px from 6 up, by 4 px under
 * it; menus by 4 px. Windows already open change too. */
void win32_gpu_set_corner_radius(int px);

/* The hidden window GTK draws hwnd's content in goes to the screen hwnd is on, or only the part of it that
 * would be on the main screen is drawn. After hwnd moved or changed size, and once GTK has made it. */
void win32_gpu_follow_screen(HWND hwnd);

/* Whether GTK is not to find an OpenGL function with that vendor's driver. */
gboolean win32_gpu_hides(const char *function, const char *vendor);

/* That hidden window; NULL before the first frame, and without OpenGL. */
HWND win32_gpu_drawn_in(HWND hwnd);

/* Where it goes for a window at that place: the corner of the first of the screens all of it fits on, or, on
 * none, where the window is. */
POINT win32_gpu_place(const RECT *screens, int n, const RECT *window);
#endif
