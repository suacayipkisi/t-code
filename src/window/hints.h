/*
 * The status bar's key hints in Insane Minimal mode: the shortcuts most likely wanted right now, side by
 * side, for where the keyboard is (the code, a selection, a problem, the completion list, Files, a
 * terminal, the picker, the find bar) and for a program being debugged.
 */
#pragma once

#include "app.h"

/* Creates the hints' label (the status bar's slot "hints" holds it). */
GtkWidget *hints_label(App *t);

/* The hints follow the keyboard focus of window. */
void hints_follow(App *t, GtkWindow *window);

/* What they depend on may have changed: they are worked out again soon, once for a burst of changes. */
void hints_changed(App *t);
