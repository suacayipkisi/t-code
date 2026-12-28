/*
 * Line blame: who last changed the line clicked with the mouse and in which commit, dim after the
 * line's end ("Ada, 3 days ago · Fix the parser"), until the cursor leaves the line or the text
 * changes; the keyboard never brings it. Asked of git blame with the editor's text as it is (lines
 * not saved or not committed say so); only for files in the project's repository. Off with the
 * "line-blame" setting.
 */
#pragma once

#include "app.h"

typedef struct Blame Blame;

/* Starts following a new editor's clicks and cursor; the state goes to tab->view->blame. */
void blame_attach(Tab *tab);

/* Stops, dropping an answer still to come (NULL is fine). */
void blame_free(Blame *blame);

/* The setting changed: turned off, the line's blame goes. */
void blame_apply_setting(Tab *tab);

/* Draws it after the clicked line (above the text). */
void blame_draw(Tab *tab, GtkTextView *view, GtkSnapshot *snapshot);

/* What is shown ("Ada, 3 days ago · Fix the parser"), or NULL (for the tests). */
const char *blame_text(Tab *tab);
