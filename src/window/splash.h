/*
 * The start-up screen: t-code's icon, name and version, and a moving line, from soon after it is
 * started until its first window has drawn itself (GTK's start and the first frame take a second or
 * more, several the first time after an install). In the color theme's colors and the corner radius
 * setting's corners.
 *   On Windows it is a window of Windows' own, drawn on a thread of its own: it shows before GTK has
 *   started and keeps moving while the main thread builds the window.
 *   Elsewhere it is a GTK window, from when GTK has started; it stands still while the window is built.
 */
#pragma once

#include "app.h"

/* t-code really starts (not --version or --send): on Windows the screen shows. The settings are loaded. */
void splash_start(App *t);

/* GTK has started (the application's "startup"): elsewhere the screen shows now, drawn before this
 * returns. Everywhere, it goes once the next window t-code shows has drawn itself. */
void splash_gtk_up(App *t);

/* Gone now (t-code ends without a window); nothing when it is not showing. */
void splash_close(void);
