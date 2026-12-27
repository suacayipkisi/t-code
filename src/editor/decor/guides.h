/*
 * Indent guides and indent dots, drawn under the text: a line at each indentation level, and the one of
 * the bracket pair around the cursor in its bracket pair color, and the ruler (Settings). The editor's view is a GtkSourceView
 * with that one more layer.
 */
#pragma once

#include "app.h"

/* The editor's view on buffer, drawing the guides when the setting is on, and wrapping at the ruler when
 * that one is. */
GtkSourceView *guides_view_new(Tab *tab, GtkSourceBuffer *buffer);

/* The settings changed: wraps tab's text at the ruler, or no longer. */
void guides_apply_settings(Tab *tab);
