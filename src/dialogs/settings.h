/*
 * The Settings window (Ctrl+, or the gear in the title bar). Changes apply at once and are saved
 * in settings.ini.
 */
#pragma once

#include "app.h"

/* Opens the window, or brings it to the front. */
void show_settings(App *t);

/* The settings changed outside the window (settings.ini edited by hand): applies them to the open
 * editors, the fonts and the theme, restarts clangd when restart_lsp, and closes the window, whose
 * controls show the old values. */
void settings_changed(App *t, gboolean restart_lsp);

/* Insane Minimal mode on or off, saved and applied: only the code, the tabs and a short status bar show
 * (project/session.h: session_set_minimal). An open Settings window closes. */
void settings_set_minimal(App *t, gboolean on);

/* clangd's presets, saved and clangd started again (the window closes): "t-code defaults" (plain FALSE),
 * the measured ones in settings.ini's table (project/session.c), or "Plain clangd", clangd and glibc as
 * they come: faster on many cores, more memory and CPU. */
void settings_clangd_preset(App *t, gboolean plain);

/* Whether clangd runs with its own threads, caches and allocator (the "Plain clangd" preset). */
gboolean settings_clangd_plain(App *t);
