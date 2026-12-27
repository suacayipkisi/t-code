/*
 * The Files panel: the project's folder tree (a GtkListView over folder.c's lists), with file icons
 * and git colors, a right-click menu (open, open to the side, preview, compare, history,
 * new file / folder (from a template too), cut / copy / paste, copy path, rename, delete, open in terminal) and drag and
 * drop. Only open folders are read and watched; a closed folder's rows are freed.
 */
#pragma once

#include "app.h"

/* The color theme changed: the rows are painted again. */
void files_restyle(App *t);

/* Builds the panel for t->project.root (t->files). */
GtkWidget *files_panel(App *t);

/* Shows the tree of t->project.root after a project switch. */
void files_set_root(App *t);

/* The currently expanded folder paths (NULL-terminated, caller frees with g_strfreev; NULL if
 * the Files panel has not been built). */
char **files_expanded_folders(void);

/* Restores expanded folders for the current project when t->settings.remember_expanded is on. */
void files_restore_expanded(App *t, char **paths);

/* An open file's errors or warnings changed (or it closed): the names are colored again. */
void files_problems_changed(App *t);

/* git status changed (git/gitstatus.c): the git colors are read again. */
void files_git_changed(App *t);

/* Updates the git colors directly from gitstatus.c's porcelain v2 status (avoids a second git run). */
void files_git_v2(App *t, const char *out, gsize len);

/* Gives the keyboard focus to the tree. */
void files_focus(App *t);

/* The panel's font: t->settings.files_font at the window's text size. */
void files_apply_font(App *t);

/* Stops a git status still running (at shutdown). */
void files_stop(App *t);

/* Opens the folders on the way to path and selects it ("Reveal in Files"). */
void files_reveal(App *t, const char *path);

/* Whether a row is selected. */
gboolean files_has_selection(void);

/* "New File from Template…": picks a template, then asks the new file's name in the selected row's
 * folder (the project's root when none). */
void files_new_from_template(App *t);
