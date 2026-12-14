/*
 * Comparing a file with an older version from git, side by side in a tab of its own: the working
 * file as it is now on the left, the old version on the right (both read-only, from temporary
 * files; the file's own tab stays as it is), each gutter marking what differs from the other. Also File History, which lists a file's commits to compare with.
 */
#pragma once

#include "app.h"

/* compare_revisions(): the staged version (the index) instead of a commit's. */
#define INDEX_REV ":0"

/* The file the comparison commands work on: the current editor's, or for an old version, the
 * working file it is compared with. NULL without an editor. */
const char *comparable_path(App *t);

/* The comparisons ask git in the background: the tab opens once it answers. */

/* path next to its version in the last commit (Ctrl+Alt+D). */
void compare_with_head(App *t, const char *path);

/* path next to its staged version: what is not staged yet. */
void compare_with_index(App *t, const char *path);

/* path next to the file as it is on disk now: the editor's unsaved text against a version written
 * there meanwhile (the save conflict bar's Compare). */
void compare_with_disk(App *t, const char *path);

/* Lists path's commits in the picker; the chosen one is compared with the working file (Ctrl+Alt+H). */
void file_history(App *t, const char *path);

/* Shows a file in two versions side by side: new_rev's on the left, old_rev's on the right. Paths
 * are relative to the work tree top (they differ after a rename); a NULL rev or path is a missing
 * side (the file was added or deleted). */
void compare_revisions(App *t, const char *old_rev, const char *old_rel, const char *new_rev, const char *new_rel);
/* The next comparison asked for (compare_with_head, compare_with_index, compare_revisions) goes into
 * the active group's temporary tab (in italics), taking the place of the one there: the next one
 * replaces it unless it was kept (a double click on the tab). Asking for the same one kept while it is
 * on its way opens it kept; asking for it temporary while a kept tab shows it shows that tab. */
void compare_next_temporary(void);
/* compare_next_temporary(), then compare_revisions(). */
void compare_revisions_temporary(App *t, const char *old_rev, const char *old_rel, const char *new_rev,
                                 const char *new_rel);
/* Whether a comparison asked for is still waiting for the repository's answer. */
gboolean compare_busy(void);

/* Ends the current tab's comparison: its tab of old versions closes. */
void stop_comparing(App *t);

/* The current tab's comparison shows its unchanged lines, or hides them again (diffgutter.h). */
void toggle_unchanged_lines(App *t);

/* Keeps a comparison's two sides (left's page and right's) scrolling together. */
void sync_scroll(Tab *left, Tab *right);

/* A comparison ends (left: its left side): the two sides stop scrolling each other. Their
 * adjustments may outlive them, and would reach a freed view. */
void unsync_scroll(Tab *left);

/* Deletes the temporary folder of old versions (t->paths.temp), when t-code quits. */
void remove_temp_dir(App *t);
