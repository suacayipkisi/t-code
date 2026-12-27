/*
 * Debugging: F5 builds the project in the shell and starts the program under gdb (or lldb-dap; a
 * Python file under debugpy, a Go package under Delve), which stops it at the breakpoints
 * (editor/gutter/breakpoints.c) or where it crashes; the editor then shows that line, and F10 / F11 /
 * Shift+F11 go on one step at a time, F5 to the next stop. The Debug panel holds the buttons for all
 * that over a terminal the program reads and writes. The debugger may also attach to a running
 * process, or open a core dump (the memory a crashed program left).
 */
#pragma once

#include "app.h"

/* The Debug panel: its buttons over the program's terminal (window.c docks it). */
GtkWidget *debug_panel(App *t);

/* Whether a program is being debugged (the step keys work only then). */
gboolean debug_active(App *t);

/* Whether it stands still at a line, so that it can step and go on. */
gboolean debug_paused(App *t);

/* A line of t-code's own in the program's terminal, in red: why something cannot be done. */
void debug_say(App *t, const char *text);

/* gdb, for the Run and Debug panel's requests; NULL when not debugging. */
struct Dap *debug_dap(App *t);

/* F5: builds the project and starts debugging it (a file a plugin debugs, "debug" in plugin.json: that
 * plugin's command starts it); while the program is stopped, it goes on. */
void debug_start_or_continue(App *t);

/* F6: stops the running program where it is. */
void debug_pause(App *t);

/* F10, F11, Shift+F11: one line on, into the function called on the line, out of the function. */
void debug_step_over(App *t);
void debug_step_into(App *t);
void debug_step_out(App *t);

/* Shift+F5: ends the program and the debugging. */
void debug_stop(App *t);

/* Ctrl+Shift+F5: ends it, then builds and starts again. */
void debug_restart(App *t);

/* "Debug: Attach to Process…": picks one of the user's running processes and attaches to it; Stop
 * then leaves it running. */
void debug_attach(App *t);

/* "Debug: Open Core Dump…": picks a crash systemd-coredump kept (or a core file, then its program) and
 * shows where it crashed, with its stack and variables. */
void debug_open_core(App *t);

/* Asks which program F5 debugs in a project built by a Makefile (it is remembered). */
void debug_select_program(App *t);

/* The build for debugging is done (the control socket's "_debug <path>", project/run.c): path is
 * the program, or the folder of a Makefile, whose program is asked for once. */
void debug_launch(App *t, const char *path);

/* How Restart starts a session again (builds and launches what it debugged). */
typedef void (*DebugAgain)(App *t);

/* What Restart does for the next session debug-start begins (the Testing panel's: that test again);
 * NULL: F5. Taken by that session only. */
void debug_next_again(App *t, DebugAgain again);

/* A debugger a plugin started or names (the control socket's debug-start). */
typedef struct {
  const char *name;      /* shown in the Debug panel ("Java"); NULL: "debugger" */
  const char *id;        /* the adapterID "initialize" names; NULL: "plugin" */
  const char *connect;   /* "host:port" where it listens (java-debug inside jdtls), or NULL: ... */
  char **argv;           /* ... its command line, speaking DAP on stdin / stdout */
  const char *request;   /* "launch" or "attach" */
  const char *arguments; /* its arguments, a JSON object (NULL: {}) */
  const char *cwd;       /* where argv runs (NULL: the project's folder) */
  const char *shown;     /* after "▶ " in the program's terminal (NULL: name) */
} DebugAdapter;

/* Starts debugging with adapter, which gets the breakpoints like the built-in ones and may start the
 * program in the Debug panel's terminal (runInTerminal). FALSE with *error (free it) when a session runs
 * already or adapter says too little. */
gboolean debug_start_adapter(App *t, const DebugAdapter *adapter, char **error);

/* Debugs program with args (NULL-terminated; NULL: none) in cwd, already built (a test of the Testing
 * panel's); again: what Restart does instead of F5. Nothing when a session goes on or gdb is missing
 * (the Debug panel says why). */
void debug_launch_test(App *t, const char *program, const char *const *args, const char *cwd, DebugAgain again);

/* The build for debugging failed (the control socket's "_debug-failed <dir>"). */
void debug_build_failed(App *t);

/* The breakpoints in path changed (editor/gutter/breakpoints.c): gdb hears of them. */
void debug_breakpoints_changed(App *t, const char *path);

/* Ends debugging at once, without asking gdb (closing t-code, another project). */
void debug_end(App *t);

/* gdb's pid goes into owners (application/processes.h) as "Debugger: gdb" while a session runs. */
void debug_own_processes(App *t, GHashTable *owners);
