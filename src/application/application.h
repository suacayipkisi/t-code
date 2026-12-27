/*
 * t-code's start and end: the GTK application (application.c) and its command line (cli.c). The window
 * itself is built by build_window() (window/window.c); see app.h for how the source folders divide
 * the work.
 */
#pragma once

#include <gio/gio.h>

/* Runs t-code: parses the command line, opens the window, runs the main loop until it closes, and
 * returns the exit status (main() returns it). */
int application_run(int argc, char **argv);

/* glibc's malloc_trim(0) TRIM_LATER_SECONDS after the last call (a window built, a tab added): glibc
 * keeps what start-up and loading files freed, 17-28 MB of the window's 60-90 MB, until then. */
void application_trim_later(void);

/* Every window is its own process: starts another t-code with --new-window from the home directory,
 * whose welcome window asks for a folder. */
void application_new_window(void);

/* The same with --welcome, for Close Project: it asks for a folder even once this window is gone. */
void application_show_welcome(void);

/* cli.c: adds t-code [dir] [file...]'s options (--version, --new-window, --project, --preview, --send)
 * to app. --version and --send are answered before GTK starts, so they work without a display. */
void cli_add_options(GApplication *app);

/* Whether --new-window was given (the desktop file's "New Window" action, e.g. a middle click on the
 * dock, also when no t-code runs): with another window open the welcome window asks for a folder, as the
 * last project may be open there; with none the last project comes back. */
gboolean cli_new_window(void);

/* Whether --welcome was given (Close Project): the welcome window asks for a folder in any case. */
gboolean cli_welcome(void);

/* Whether --project (or -project) was given: t-code main.c --project opens main.c's folder as the
 * project, where files alone open on their own (App.project.files_only). */
gboolean cli_project(void);

/* Whether --preview (or -preview) was given: t-code README.md --preview opens the files that have a
 * preview (Markdown, HTML, SVG) as previews instead of in editors. */
gboolean cli_preview(void);

/* argv with a lone "-project" or "-preview" spelled with two dashes (GOption reads "-project" as -p
 * -r -o ...) and a file name holding ':' as "./name" (GIO would read it as a URI); g_strfreev() it. */
char **cli_spelled(int argc, char **argv);
