/*
 * Insane Minimal mode's corner: the completion list, the hover and the parameter hint show at the
 * bottom right of the editor, off the text being written; at its top right while the cursor is under them.
 */
#pragma once

#include "app.h"

/* The place (in the view's coordinates) of a box width x height in the corner. */
void corner_place(Tab *tab, int width, int height, GdkRectangle *place);

/* Keeps one of GtkSourceView's popovers on tab's view in the corner while the mode is on, at the text
 * when it is off. Calling it again for the same one is fine. */
void corner_keep(Tab *tab, GtkWidget *popover);

/* The parameter hint showed, went or changed its size: the completion list makes room for it. */
void corner_changed(Tab *tab);
