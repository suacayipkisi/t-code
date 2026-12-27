/*
 * Moving a window by its title bar on Windows, the way Windows does it: with Snap (dragged to a screen
 * edge it fills that half, to the top it is maximized) and its layouts. GTK 4.24 moves a window it decorates
 * itself on its own, with SetWindowPos, so Windows never sees a move and never snaps it. Win+arrow snaps it
 * too, and a size Windows gives it that way stays. Tooltips let the mouse through, too, as elsewhere, and the
 * text follows the screen's scale between 100 and 200 %, which GTK leaves out.
 */
#pragma once

#include <gtk/gtk.h>

#ifdef G_OS_WIN32
/* From then on every title bar (GtkWindowHandle) hands a drag with the left button to Windows' own move,
 * and tooltips let the mouse through. Before the first window. */
void win32_snap_init(void);

/* Whether the title bar's drag is Windows' own (win32_snap_init, once the handle is realized). */
gboolean win32_snap_hooked(GtkWidget *handle);
#endif
