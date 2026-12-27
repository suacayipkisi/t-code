/*
 * Terminals (VteTerminal): their look, starting programs in them, and the Terminal panel: the
 * shells as tabs, the first one always there.
 */
#pragma once

#include "app.h"

#define DEFAULT_FONT "Cascadia Code 11"

/* A new terminal in the editor font in the color theme's colors. */
VteTerminal *new_terminal(App *t);

/* Gives the terminals, the editors and the Files panel the fonts the settings choose for them. */
void apply_fonts(App *t);

/* Creates the Terminal panel (t->shell.panel): its panes (termpanes.h) with the first terminal,
 * t->shell.term, which is never closed and starts again when its shell exits ... */
void create_shell_pane(App *t);
/* ... starts the user's shell in it ... */
void start_shell_pane(App *t);
/* ... and, after a project switch, closes the other tabs and starts it again in the new project. */
void restart_shell_pane(App *t);

/* A new terminal tab, its shell started in dir (NULL: the project root), shown and focused. Its
 * tab closes with its × or when its shell exits. */
VteTerminal *open_shell(App *t, const char *dir);

/* The same in a pane of its own, right of the terminal showing now and in its folder. */
void split_current_shell(App *t);

/* A new terminal tab named name running argv (NULL: the user's shell) in the project root, shown but
 * not focused (a plugin's: socket "terminal-open"). It closes when its program exits and is not kept
 * in session.ini. */
VteTerminal *open_program(App *t, const char *name, char **argv);

/* The i-th terminal tab (the first one is 0), or NULL. */
VteTerminal *shell_at(App *t, int i);

/* Closes a terminal tab (not the first one): what runs in it gets SIGHUP. */
void close_shell_tab(App *t, VteTerminal *term);

/* The programs running in the shells now ("make, vim"; g_free), or NULL when all wait at their prompt. */
char *shells_running(App *t);

/* Closes the terminal tab showing now (not the first one), asking first when a program runs in it. */
void close_current_shell(App *t);

/* Asks for a new name for the terminal tab showing now. */
void rename_current_shell(App *t);

/* The terminal tab showing now. */
VteTerminal *current_shell(App *t);

/* How many terminal tabs there are, the first one included. */
int shell_count(App *t);

/* A terminal tab's name ("Terminal", "Terminal 2", or what it was renamed to) ... */
const char *shell_name(VteTerminal *term);
/* ... and renaming it (a blank name changes nothing). */
void shell_rename(VteTerminal *term, const char *name);

/* The folders the tabs after the first one are in, and their names in *names, for session.ini
 * (free both with g_strfreev) ... */
char **shell_folders(App *t, char ***names);
/* ... and opening them again behind the current one (a folder gone: the project root). */
void shell_restore(App *t, char **folders, char **names);

/* Which of the kept terminals are side by side, for session.ini (g_free; NULL: all in one place), and putting
 * them so again after shell_restore(). */
char *shell_panes(App *t);
void shell_restore_panes(App *t, const char *text);

/* Types command into the first terminal and runs it (Build, Run). A program that runs in the shell
 * gets Ctrl+C first; when it does not give the prompt back within 2 seconds, a "terminal is busy"
 * message shows instead. */
void run_in_shell(App *t, const char *command);

/* cd into dir in the terminal tab showing now (kept out of the shell's history). */
void cd_in_shell(App *t, const char *dir);

/* Types text (len bytes; -1: up to its end) into a terminal tab's program; typed before the program
 * started, it waits and is written once it has (a plugin's terminal-send right after terminal-open). */
void shell_type(VteTerminal *term, const char *text, gssize len);

/* What a plugin's tab types into its program when t-code closes, like "exit" (NULL or "": nothing;
 * socket "terminal-close-text"). */
void shell_set_close_text(VteTerminal *term, const char *text);

/* t-code closes: the plugins' programs still running in terminal tabs get their close text, up to 10
 * seconds to end, then SIGHUP + SIGTERM for them and their helpers (the program's session and
 * descendants, never anything found by name), SIGKILL 2 seconds later; the windows hide meanwhile.
 * done(t) runs once they are gone (at once when there are none). */
void end_programs(App *t, void (*done)(App *t));

/* The color theme changed: the terminal tabs and the Debug panel's terminal take its colors. */
void terminal_apply_colors(App *t);

/* Every terminal tab's shell (or plugin program) goes into owners (application/processes.h) as
 * "Terminal: <its tab's name>". */
void terminals_own_processes(App *t, GHashTable *owners);
