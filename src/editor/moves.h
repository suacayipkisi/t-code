/*
 * Open files moved or renamed outside t-code (mv in the terminal, git mv, a file manager): when an
 * editor's file is gone, the same file is looked for in the project and the editor goes along.
 */
#pragma once

#include "app.h"

/* What tells the file at path from every other one, wherever it is moved to, until it is written again;
 * NULL when nothing does (no such file, one with several names). */
char *moves_mark(const char *path);

/* Looks for the files of the editors marked deleted, in the background, and calls found for each one that is
 * somewhere else now. */
void moves_look(App *t, void (*found)(App *t, const char *from, const char *to));

/* Calls gone (a moment later) when a folder with an open file in it is moved or deleted: a file's own watch does
 * not tell that. To be called whenever an editor's file is loaded or moved. */
void moves_watch(App *t, void (*gone)(App *t));
