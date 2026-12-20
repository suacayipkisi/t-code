/*
 * Drawing on the graphics card on Windows, GTK's side of it (win32_gpu_env_init in win32.h turns it on).
 * GTK draws there through Direct Composition, which shows what GTK leaves transparent as black: the shadow
 * strip around a window, a menu's shadow and rounded corners, its arrow. Nothing transparent is left.
 */
#pragma once

#include <gtk/gtk.h>

#ifdef G_OS_WIN32
/* GTK leaves a transparent strip of at least 12 px around a window it decorates itself, for its shadow and
 * to be resized from, whenever the display says it can draw shadows, which on Windows it always says, and
 * no public call says otherwise. This clears that private flag, only once the public getters agree it is
 * the right bit; TRUE when the display no longer claims shadows. GTK then resizes a window from its own
 * CSS border and padding instead. Before any window is realized. */
gboolean win32_gpu_no_client_shadow(GdkDisplay *display);

/* When drawing is on the graphics card: the above, CSS without shadows, CSS rounded corners or a resize
 * strip outside the window, corners Windows rounds instead, and menus without arrows. Before the first window. */
void win32_gpu_look(GdkDisplay *display);

/* Rounded corners (drawn by Windows 11) on windows, menus and tooltips, or square ones (the square theme).
 * Windows already open change too. */
void win32_gpu_set_rounded(gboolean rounded);
#endif
