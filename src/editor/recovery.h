/*
 * Crash Recovery: journals unsaved editor buffers and recovers them after a crash.
 */
#pragma once

#include "app.h"

#include "application/i18n.h"

/* What the bar over an editor says (the file's name). */
#define RECOVERY_TEXT N_("Unsaved changes for %s recovered from previous session.")

/* Schedules a snapshot of a modified editor tab, a moment from now. */
void recovery_schedule_snapshot(Tab *tab);

/* Immediately writes a recovery journal snapshot for tab. */
void recovery_save_snapshot(Tab *tab);

/* The same for every modified editor, now: t-code is told to end. */
void recovery_save_all(App *t);

/* The files under root whose unsaved changes an earlier t-code left behind (g_ptr_array_unref). */
GPtrArray *recovery_waiting(const char *root);

/* Deletes the recovery journal for path. */
void recovery_discard_snapshot(const char *path);

/* The tab's changes are saved or thrown away (the buffer went back to unmodified, "Don't Save"):
 * a pending snapshot is cancelled and the journal this session wrote is deleted. A journal left
 * by an earlier session stays until its bar's Restore or Discard. */
void recovery_forget(Tab *tab);

/* tab's file was at old before: its journal goes along (also one its bar still offers). */
void recovery_moved(Tab *tab, const char *old);

/* recovery_forget() for every modified editor: the user chose to lose all unsaved changes. */
void recovery_forget_unsaved(App *t);

/* Checks if an unsaved snapshot exists from a previous session and prompts the user. */
void recovery_check_and_prompt(Tab *tab);
