/*
 * The Terminal panel's panes: the terminals side by side or one over another, a tree of splits
 * (window/splits.h) whose leaves hold any number of terminals and show one. All their tabs are in the
 * panel's one strip, pane after pane; a tab is dragged along the strip, or onto the drop markers over
 * the terminals (editor/dropzone.h's). terminal.c makes and ends the terminals themselves.
 */
#pragma once

#include "app.h"
#include "editor/dropzone.h"
#include "window/splits.h"

/* The panes' widget (t->shell.root in it, with one empty pane); drops on t->shell.strip_tabs work too. */
GtkWidget *panes_new(App *t);

/* A terminal with its tab comes into the active pane, behind the one showing (in its own new pane when
 * apart); it leaves, and a pane left empty goes with it. */
void panes_add(App *t, VteTerminal *term, GtkWidget *tab, gboolean apart);
void panes_remove(App *t, VteTerminal *term);

/* A terminal's tab in the strip. */
GtkWidget *panes_tab(VteTerminal *term);

/* The terminal showing in the pane used last; showing one in its pane, which is then that one. */
VteTerminal *panes_current(App *t);
void panes_show(App *t, VteTerminal *term);

/* The active pane's terminal takes the keys in a moment, when the panel shows. */
void panes_focus_later(App *t);

int panes_count(App *t);

/* What dragging term (NULL: not known yet) at (x, y) over the panes would do, in their widget's coordinates; shows
 * it. Dropping it there: FALSE when nothing happens. */
DropZone panes_hover(App *t, VteTerminal *term, double x, double y);
gboolean panes_drop(App *t, VteTerminal *term, double x, double y);

/* The middle of a marker as the last hover placed it; FALSE when it is not shown. */
gboolean panes_marker(App *t, DropZone zone, double *x, double *y);

/* Drops term on the strip at x (in t->shell.strip_tabs). */
gboolean panes_drop_on_strip(App *t, VteTerminal *term, double x);

/* The panes as text, "h(500,x,x) 0,2 1": their tree, then the terminals of each in order, by their place in
 * terms; NULL with a single pane in terms' order. Bringing them back: anything wrong in text leaves the panes
 * as they are. */
char *panes_write(App *t, GPtrArray *terms);
void panes_read(App *t, GPtrArray *terms, const char *text);
