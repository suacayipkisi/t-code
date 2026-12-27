/*
 * What shows when the pointer rests on code: the problems there (in their
 * colors) and what the language server says about the symbol (its type, signature, comment).
 */
#pragma once

#include "app.h"

/* Adds the hover to a new editor. */
void hover_attach(Tab *tab);

/* Shows the same for the cursor, without the mouse, until the cursor moves, the text changes, the editor
 * loses the keyboard or Escape. */
void hover_show(Tab *tab);
