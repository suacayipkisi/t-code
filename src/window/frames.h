/*
 * Frame timing, for measuring how t-code feels (the internal "_frames" socket command; tools and
 * tests only, not part of tapi_1). While recording, each frame of the window's frame clock gives:
 *   work      the main thread's time from the frame's start (before-paint) to its end (after-paint):
 *             animations, layout, snapshot and handing the frame to the renderer
 *   interval  the time since the previous frame started, counted only while frames follow each
 *             other (under 100 ms apart: scrolling, typing, animations), not across idle gaps
 *   key       a key press (seen before any widget) to the end of the next frame; a key that changes
 *             nothing on screen is paired with whatever frame comes next
 * Popovers and dialogs have frame clocks of their own and are not counted.
 */
#pragma once

#include <gtk/gtk.h>

/* Starts recording window's frames, dropping what an earlier recording kept. FALSE when the
 * window has no frame clock yet (not realized). */
gboolean frames_start(GtkWindow *window);

/* Stops recording and returns its numbers on one line (g_free it), in milliseconds:
 * "frames=N work_p50=… work_p95=… work_p99=… work_max=… intervals=N interval_p50=… … keys=N key_p50=… …".
 * NULL when window was not recording. */
char *frames_stop(GtkWindow *window);
