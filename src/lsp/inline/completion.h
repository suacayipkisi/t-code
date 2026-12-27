/*
 * Completion while typing: GtkSourceView shows the list when a word
 * is typed (or after ".", "->", "::"), and on Ctrl+Space; the language server fills it. Tab takes
 * the proposal, Enter starts a new line. A picked function comes in as a snippet: Tab goes from one
 * argument to the next.
 */
#pragma once

#include "app.h"

/* Adds completion to a new editor. */
void completion_attach(Tab *tab);

/* Files the language server does not take (Markdown, Makefiles, scripts): the words in the file
 * are offered instead. Once the file is loaded. */
void completion_use_words(Tab *tab);

/* t->settings.minimal turned on or off: in Insane Minimal mode typing opens no list. */
void completion_apply_setting(Tab *tab);

/* The list's popover (NULL before it was first shown), and whether it is open: closed with Escape,
 * GtkSourceCompletion does not say so ("hide" does not come). */
GtkWidget *completion_list(Tab *tab);
gboolean completion_list_open(Tab *tab);

/* Opens the list at the cursor (Ctrl+Space); in Insane Minimal mode in the corner (corner.h). */
void completion_show(Tab *tab);
