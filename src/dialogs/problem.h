/*
 * The "Having a Problem?" window (Help menu, or "Help: Having a Problem?" in the command palette): a new
 * GitHub issue with t-code's version and system filled in, and for slowness the switch between clangd's
 * presets (dialogs/settings.h).
 */
#pragma once

#include "app.h"

/* Opens the window, or brings it to the front. */
void show_problem(App *t);

/* The address of a new GitHub issue whose text starts with t-code's version and the system. */
char *problem_issue_url(void);
