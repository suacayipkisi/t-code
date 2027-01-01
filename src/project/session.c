/*
 * Remembers the window between runs, in ~/.config/t-code/session.ini:
 *   [window]            size, pane sizes, which panes are shown, text size
 *   [window-minimal]    the panels in Insane Minimal mode ([window] keeps the usual ones)
 *   [recent]            the last opened project folders
 *   [project <sha1>]    per project folder: the open tabs of both groups and the active ones, the
 *                       indentation chosen for it in the status bar, its breakpoints (and their
 *                       conditions), the debugger's watch expressions and the program it debugs
 *                       (a Makefile's)
 * and the settings in ~/.config/t-code/settings.ini ([settings], with a comment over each one, for
 * editing by hand; what Insane Minimal mode has its own values for: [insane-minimal]). Before 0.3 the settings were in session.ini's [settings].
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE /* flock, O_CLOEXEC */
#endif
#include "project/session.h"

#include "application/identity.h"
#include "debug/view/debugview.h"
#include "editor/gutter/breakpoints.h"
#include "editor/editor.h"
#include "editor/preview/preview.h"
#include "editor/tabs.h"
#include "files/files.h"
#include "files/opentabs.h"
#include "git/gitstatus.h"
#include "git/scm/scm.h"
#include "lsp/client/client.h"
#include "lsp/servers.h"
#include "window/palette.h"
#include "window/secondwindow.h"
#include "window/terminal.h"
#include "window/window.h"

#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#define PREVIEW_PREFIX "preview:"
#define MAX_RECENT 10

/* ~/.config/t-code/session.ini */
static char *session_file(void)
{
  return g_build_filename(g_get_user_config_dir(), TCODE_NAME, "session.ini", NULL);
}

char *settings_file(void)
{
  return g_build_filename(g_get_user_config_dir(), TCODE_NAME, "settings.ini", NULL);
}

/* path's key file (empty when it is not there); *problem says why one that is there does not parse. */
static GKeyFile *load_checked(const char *path, GError **problem)
{
  GKeyFile *kf = g_key_file_new();
  GError *error = NULL;

  if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, &error) &&
      !g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
    g_key_file_free(kf); /* what it read before the error is not all there is */
    kf = g_key_file_new();
    g_propagate_error(problem, g_steal_pointer(&error));
  }
  g_clear_error(&error);
  return kf;
}

/* A key file as it is now (empty when there is none yet). */
static GKeyFile *load_from(const char *path)
{
  return load_checked(path, NULL);
}

/* path does not parse and is written again: what it holds goes aside (path.bad), not away. */
static void keep_bad(const char *path, const char *why)
{
  char *bad = g_strconcat(path, ".bad", NULL), *text = NULL;
  gsize length = 0;

  if (g_file_get_contents(path, &text, &length, NULL)) {
    GError *error = NULL;
    if (!g_file_set_contents(bad, text, (gssize)length, &error)) {
      g_warning("cannot save %s: %s", bad, error->message);
      g_clear_error(&error);
    }
  }
  g_warning("%s does not parse (%s): kept as %s", path, why, bad);
  g_free(text);
  g_free(bad);
}

/* What still reads in a damaged key file: its groups and "key=value" lines, without the lines between. */
static GKeyFile *salvage(const char *path)
{
  GKeyFile *kf = g_key_file_new();
  GString *kept = g_string_new(NULL);
  char *text = NULL;

  if (g_file_get_contents(path, &text, NULL, NULL)) {
    char **lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
      const char *line = lines[i], *equals = strchr(line, '=');
      gboolean group = line[0] == '[' && g_str_has_suffix(line, "]");
      if (g_utf8_validate(line, -1, NULL) && (group || (kept->len && equals && equals > line && line[0] != '[')))
        g_string_append_printf(kept, "%s\n", line);
    }
    g_strfreev(lines);
    if (!g_key_file_load_from_data(kf, kept->str, kept->len, G_KEY_FILE_KEEP_COMMENTS, NULL)) {
      g_key_file_free(kf);
      kf = g_key_file_new();
    }
  }
  g_free(text);
  g_string_free(kept, TRUE);
  return kf;
}

/* The session file as it is now (empty when there is none yet); of a damaged one, what still reads. */
static GKeyFile *load(void)
{
  char *path = session_file();
  GError *problem = NULL;
  GKeyFile *kf = load_checked(path, &problem);

  if (problem) {
    g_key_file_free(kf);
    kf = salvage(path);
    g_clear_error(&problem);
  }
  g_free(path);
  return kf;
}

/* Every window is a process of its own and changes these files by reading and writing them whole: one at a
 * time, or two that close together lose each other's tabs. The files are replaced when written, so the lock
 * is a file beside them. A t-code that hangs with it is waited for a second. */
#define LOCK_TRIES 100
#define LOCK_WAIT_US 10000

static int lock_fd = -1, lock_depth;

static void lock_files(void)
{
  if (lock_depth++ > 0)
    return;
  char *dir = g_build_filename(g_get_user_config_dir(), TCODE_NAME, NULL);
  char *path = g_build_filename(dir, "session.lock", NULL);
  g_mkdir_with_parents(dir, 0700);
  lock_fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  for (int i = 0; lock_fd >= 0 && i < LOCK_TRIES && flock(lock_fd, LOCK_EX | LOCK_NB) != 0; i++)
    g_usleep(LOCK_WAIT_US);
  g_free(path);
  g_free(dir);
}

static void unlock_files(void)
{
  if (--lock_depth > 0 || lock_fd < 0)
    return;
  flock(lock_fd, LOCK_UN);
  close(lock_fd);
  lock_fd = -1;
}

/* The session file to change: no other window writes it until finish_change(). */
static GKeyFile *load_to_change(void)
{
  char *path = session_file();
  GError *problem = NULL;

  lock_files();
  g_key_file_free(load_checked(path, &problem));
  if (problem)
    keep_bad(path, problem->message);
  g_clear_error(&problem);
  g_free(path);
  return load();
}

static void finish_change(GKeyFile *kf)
{
  g_key_file_free(kf);
  unlock_files();
}

/* Writes a key file, making its folder first. */
static void store_to(GKeyFile *kf, const char *path)
{
  char *dir = g_path_get_dirname(path);
  GError *error = NULL;

  g_mkdir_with_parents(dir, 0700);
  if (!g_key_file_save_to_file(kf, path, &error)) {
    g_warning("cannot save %s: %s", path, error->message);
    g_clear_error(&error);
  }
  g_free(dir);
}

/* Writes the session file. */
static void store(GKeyFile *kf)
{
  char *path = session_file();

  store_to(kf, path);
  g_free(path);
}

/* The group of the current project's tabs: "project <sha1 of the root>". */
static char *project_group(App *t)
{
  char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, t->project.root, -1);
  char *group = g_strdup_printf("project %s", sum);

  g_free(sum);
  return group;
}

/* A number from the session file, or fallback when it is missing or not a number. */
static int get_int(GKeyFile *kf, const char *group, const char *key, int fallback)
{
  GError *error = NULL;
  int value = g_key_file_get_integer(kf, group, key, &error);

  if (error) {
    g_error_free(error);
    return fallback;
  }
  return value;
}

/* true / false from the session file, or fallback when it is missing or not a boolean. */
static gboolean get_bool(GKeyFile *kf, const char *group, const char *key, gboolean fallback)
{
  GError *error = NULL;
  gboolean value = g_key_file_get_boolean(kf, group, key, &error);

  if (error) {
    g_error_free(error);
    return fallback;
  }
  return value;
}

static double get_double(GKeyFile *kf, const char *group, const char *key, double fallback)
{
  GError *error = NULL;
  double value = g_key_file_get_double(kf, group, key, &error);

  if (error) {
    g_error_free(error);
    return fallback;
  }
  return value;
}

/* The plain settings in settings.ini: each one's key, field in App (an int: a number from low to high,
 * or a gboolean), default and the comment over it. The theme, colors and fonts are read and written
 * by hand. */
typedef struct {
  const char *key;
  size_t field; /* offsetof(App, settings.<name>) */
  gboolean number;
  int fallback, low, high;
  const char *comment;
} Setting;

#define BOOL_SETTING(key, name, fallback, comment) { key, offsetof(App, settings.name), FALSE, fallback, 0, 0, comment }
#define INT_SETTING(key, name, fallback, low, high, comment)                                                           \
  { key, offsetof(App, settings.name), TRUE, fallback, low, high, comment }

/* clang-format off */
static const Setting settings[] = {
  BOOL_SETTING("insane-minimal", minimal, FALSE,
               " Insane Minimal mode: only the code, the tabs and a short status bar (also in the command palette)."
               " Its own\n values for what it hides are in [insane-minimal]; the ones here come back when it is off"),
  BOOL_SETTING("minimap", minimap, TRUE, " A small picture of the file next to the scrollbar"),
  BOOL_SETTING("sticky-scroll", sticky_scroll, TRUE,
               " The first lines of the blocks around the editor's top (namespace, function, loop) stay\n"
               " at its top"),
  BOOL_SETTING("indent-guides", guides, TRUE, " Lines at each indentation level; the block around the cursor in color"),
  BOOL_SETTING("indent-dots", indent_dots, FALSE,
               " A dot for each space before a line's text, one of each indentation level stronger"),
  BOOL_SETTING("indent-dots-first", dots_first, TRUE,
               " The stronger dot is each level's first; false: its last"),
  BOOL_SETTING("word-wrap", word_wrap, FALSE, " Lines longer than the editor continue on the next row"),
  BOOL_SETTING("wrap-at-ruler", wrap_at_ruler, FALSE,
               " With word-wrap: lines wrap at the ruler's column, in a narrower editor at its edge"),
  BOOL_SETTING("inlay-hints", inlay_hints, TRUE,
               " Parameter names and deduced types shown inside the lines (from the language servers)"),
  BOOL_SETTING("breadcrumbs", breadcrumbs, TRUE, " The file's folders and the symbols around the cursor, over each editor"),
  BOOL_SETTING("line-blame", line_blame, TRUE, " Who last changed the cursor's line, and in which commit, after its end"),
  INT_SETTING("ruler", ruler, 80, 0, 300,
              " A vertical line after this column in editors, to keep lines short (80 by default, 120, ...); 0 turns"
              " it off"),
  INT_SETTING("autosave-ms", autosave_ms, 1000, 0, 300000,
              " 0ms to 300'000ms, default 1000ms. saveing files after delay in ms after change"),
  INT_SETTING("server-idle-seconds", server_idle, 30, -1, 86400,
              " -1 to 86400, seconds a language server keeps running after its last file closes (30 by default);"
              " -1: it never stops by itself"),
  INT_SETTING("server-hidden-seconds", server_hidden, 120, -1, 86400,
              " -1 to 86400, seconds a language server keeps running while no tab of its files is shown (120 by"
              " default);\n it starts again when one is shown; -1: it keeps running"),
  INT_SETTING("server-open-files", server_open_files, 5, 1, 100,
              " 1 to 100, files open on a language server at once (5 by default); the other tabs are closed on it"
              " until shown, which keeps the server small"),
  INT_SETTING("server-restart-mb", server_restart_mb, 150, 0, 100000,
              " 0 to 100000, a quiet server (not gopls, rust-analyzer) this many MB (or a quarter, if more) above"
              " where it settled\n starts again, once files were closed: memory it freed stays taken until it"
              " exits (150 by default); 0: never"),
  BOOL_SETTING("clangd-background-index", clangd.background_index, TRUE,
               " clangd indexes the whole project: references, symbols and call hierarchy across files it has not"
               " opened\n (true by default, as in clangd; off: about 40 % less memory, those features see open"
               " files only)"),
  INT_SETTING("clangd-threads", clangd.threads, 2, 0, 256,
              " 0 to 256, clangd's worker threads (-j; 2 by default); 0: clangd's own (every core). Each thread"
              " grows memory\n of its own; 1 takes about 10 % less and opens files twice as slowly"),
  BOOL_SETTING("clangd-pch-on-disk", clangd.pch_on_disk, TRUE,
               " clangd keeps each open file's headers compiled in a file (--pch-storage=disk; true by default),"
               " not in its\n memory (clangd's own)"),
  BOOL_SETTING("clangd-preamble-folder", clangd.preamble_dir, TRUE,
               " Those files in t-code's cache folder (~/.cache/t-code/preambles), not /tmp, which is RAM on many"
               " systems\n (tmpfs); the ones a stopped clangd left are deleted (true by default)"),
  INT_SETTING("clangd-limit-results", clangd.limit_results, 50, 0, 10000,
              " 0 to 10000, at most this many completions and references from clangd (50 by default); 0: clangd's"
              " own (100)"),
  BOOL_SETTING("clangd-malloc-trim", clangd.malloc_trim, TRUE,
               " clangd gives freed memory back to the system now and then (true by default, as in clangd)"),
  INT_SETTING("clangd-malloc-arenas", clangd.arenas, 1, 0, 64,
              " 0 to 64, glibc malloc arenas for clangd (1 by default): each holds memory freed in it; 0: glibc's"
              " own (8 per core)"),
  INT_SETTING("clangd-mmap-threshold-kb", clangd.mmap_threshold_kb, 64, 0, 32768,
              " 0 to 32768, clangd's blocks from this size (KB) get memory of their own, given back when freed"
              " (64 by default);\n 0: glibc's own, which moves up to 32 MB and keeps clangd at about twice the"
              " size"),
  INT_SETTING("tab-size", tab_size, 2, 1, 16,
              " 1 to 16, for projects without their own: the status bar's choice, .editorconfig or .clang-format come"
              " first"),
  INT_SETTING("corner-radius", corner_radius, 10, 0, 24,
              " 0 to 24, the rounded theme's panel corners in pixels (10 by default); buttons, tabs and menus follow"),
  BOOL_SETTING("compact", compact, TRUE,
               " Thinner tabs, panel headers, menus and line number column (true by default); off: the roomier"
               " sizes"),
  INT_SETTING("divider", divider, 0, 0, 3,
              " Between the panels: 0 the theme's (rounded: a gap with dots in its middle, square: a line), 1 a gap"
              " with dots,\n 2 a gap, 3 a line"),
  INT_SETTING("divider-size", divider_size, 0, 0, 24,
              " 0 to 24, the divider's gap or line in pixels; 0: the theme's (a 6 px gap, a 1 px line)"),
  BOOL_SETTING("panel-outline", panel_outline, TRUE,
               " The rounded theme's panels get a thin edge in the divider color (true by default): their ends show"
               " also\n where a color theme's panels and frame are one color"),
  BOOL_SETTING("left-vertical-tabs", left_vertical, FALSE,
               " The left panels' icons in a column along the window's edge, not in a row over them (also their"
               " right-click menu)"),
  INT_SETTING("vertical-tab-bar-width", vertical_bar_width, 0, 0, 120,
              " 0 to 120, the vertical left tab bar's width in pixels, its icons grow with it; 0: as wide as its"
              " icons"),
  BOOL_SETTING("relative-line-numbers", relative_numbers, FALSE,
               " Line numbers count up and down from the cursor's line, which shows its own (also Ctrl+Alt+L)"),
  INT_SETTING("selection-opacity", selection_opacity, 40, 0, 100,
              " 0 to 100, how strongly the editors' selection (the theme's accent color, over the text) shows;"
              " 40 by default"),
  BOOL_SETTING("tabs-to-spaces", tabs_to_spaces, TRUE, " The Tab key inserts spaces"),
  BOOL_SETTING("detect-indentation", detect_indent, TRUE, " Files indented with tabs or another number of spaces keep it"),
  BOOL_SETTING("autosave", autosave, TRUE, " Save a second after the last change"),
  BOOL_SETTING("format-on-save", format_on_save, FALSE,
               " Ctrl+S formats C and C++ files with clangd first (the project's .clang-format)"),
  BOOL_SETTING("clang-tidy", clang_tidy, FALSE,
               " clangd also reports what the project's .clang-tidy asks for (more CPU while typing)"),
  BOOL_SETTING("debug-with-lldb", lldb, FALSE,
               " F5 debugs C, C++ and Rust with lldb-dap instead of gdb (gdb when lldb-dap is not installed)"),
  BOOL_SETTING("reopen-last-project", reopen_last, TRUE,
               " When started from the app menu (not from a folder in a terminal)"),
  BOOL_SETTING("remember-expanded-folders", remember_expanded, TRUE,
               " The Files panel remembers which folders were expanded for each project"),
  BOOL_SETTING("files-only-terminal", files_terminal, FALSE,
               " Started with files and no folder (t-code main.c): the terminal at the bottom shows too"),
  BOOL_SETTING("trust-all-folders", trust_all, FALSE,
               " Every project's own programs run without asking (its venv, node_modules TypeScript, Rust build"
               " scripts, test listing); off: only in the folders in ~/.config/t-code/trusted"),
  BOOL_SETTING("preview-web-images", web_images, TRUE,
               " Markdown previews fetch their web images (badges, screenshots); off: nothing is fetched"),
  BOOL_SETTING("preview-html-new-tabs", html_new_tabs, FALSE,
               " Each HTML preview opens in a tab of its own; off: one tab shows them in turn (a browser engine"
               " per tab costs memory)"),
  BOOL_SETTING("preview-markdown-one-tab", markdown_single, FALSE,
               " One tab shows the Markdown previews in turn, following the Markdown file shown in an editor;"
               " off: each preview in a tab of its own"),
  BOOL_SETTING("check-updates", check_updates, TRUE,
               " Once at start-up, the latest release on GitHub goes against this version; a newer one asks"),
  BOOL_SETTING("install-updates", install_updates, TRUE,
               " The update window offers to download the new release, check its signature and install it (an"
               " AppImage, or a release package through pkexec); off: only the release page"),
  BOOL_SETTING("menu-bar", menu_bar, TRUE,
               " The menus in the title bar (File, Settings, Plugins, ...); off: they open from t-code's icon"),
  INT_SETTING("menu-titles", menu_titles, 0, 0, 2,
              " The menu bar's titles (File, Settings, ...): 0 names, 1 icons, 2 icons and names"),
  BOOL_SETTING("status-bar", status_bar, TRUE, " The bar along the window's bottom (branch, problems, Ln / Col, ...)"),
  BOOL_SETTING("build-buttons", build_buttons, TRUE,
               " The status bar's Build and Run buttons (Ctrl+Shift+B and Ctrl+F5 work without them)"),
  BOOL_SETTING("sidebar-buttons", side_buttons, TRUE, " The title bar's buttons that show or hide the sides"),
  BOOL_SETTING("search-bar", search_bar, TRUE,
               " The title bar's search: files by name, commands after '#' (Ctrl+P and Ctrl+Shift+P work without it)"),
};
/* clang-format on */

/* Insane Minimal mode: the settings it has values of its own for, and their first ones. "theme",
 * "code-coloring" and "status-items-off" are too. */
#define MINIMAL "insane-minimal"

static const struct {
  const char *key;
  gboolean fallback;
} minimal_settings[] = {
  { "indent-dots", FALSE }, { "minimap", FALSE },     { "sticky-scroll", FALSE }, { "indent-guides", FALSE },
  { "inlay-hints", FALSE }, { "breadcrumbs", FALSE }, { "line-blame", FALSE },    { "compact", TRUE },
  { "menu-bar", FALSE },    { "status-bar", TRUE },   { "build-buttons", FALSE }, { "sidebar-buttons", TRUE },
  { "search-bar", FALSE },
};

static const char *const minimal_status_off[] = { "branch", "indent", "keybinds", NULL };

/* The group of settings.ini a setting is in now, and its default there. */
static const char *setting_group(App *t, const Setting *setting, int *fallback)
{
  *fallback = setting->fallback;
  for (size_t i = 0; t->settings.minimal && i < G_N_ELEMENTS(minimal_settings); i++)
    if (strcmp(minimal_settings[i].key, setting->key) == 0) {
      *fallback = minimal_settings[i].fallback;
      return MINIMAL;
    }
  return "settings";
}

/* The group of theme, code-coloring and status-items-off. */
static const char *look_group(App *t)
{
  return t->settings.minimal ? MINIMAL : "settings";
}

static int *setting_field(App *t, const Setting *setting)
{
  return (int *)((char *)t + setting->field);
}

void session_reset_settings(App *t, const char *prefix)
{
  for (size_t i = 0; i < G_N_ELEMENTS(settings); i++)
    if (g_str_has_prefix(settings[i].key, prefix))
      *setting_field(t, &settings[i]) = settings[i].fallback;
}

void session_load_settings(App *t)
{
  char *path = settings_file();
  gboolean moved = !g_file_test(path, G_FILE_TEST_EXISTS);
  GKeyFile *kf = moved ? load() : load_from(path); /* none yet: the ones session.ini kept before 0.3 */

  t->settings.minimal = get_bool(kf, "settings", MINIMAL, FALSE); /* first: it says where the others are */
  const char *look = look_group(t);
  char *theme = g_key_file_get_string(kf, look, "theme", NULL);

  for (size_t i = 0; i < G_N_ELEMENTS(settings); i++) {
    const Setting *setting = &settings[i];
    int fallback;
    const char *group = setting_group(t, setting, &fallback);
    *setting_field(t, setting) = setting->number
                                     ? CLAMP(get_int(kf, group, setting->key, fallback), setting->low, setting->high)
                                     : get_bool(kf, group, setting->key, fallback);
  }
  t->settings.square = theme ? strcmp(g_strstrip(theme), "square") == 0 : t->settings.minimal;
  g_free(t->settings.color_theme);
  t->settings.color_theme = g_key_file_get_string(kf, "settings", "color-theme", NULL);
  if (!t->settings.color_theme || !*g_strstrip(t->settings.color_theme))
    g_set_str(&t->settings.color_theme, DEFAULT_COLOR_THEME);
  else /* a renamed theme's old id */
    g_set_str(&t->settings.color_theme, palette_known_id(t->settings.color_theme));
  g_strfreev(t->settings.divider_colors);
  t->settings.divider_colors = g_key_file_get_string_list(kf, "settings", "divider-colors", NULL, NULL);
  for (int i = 0; t->settings.divider_colors && t->settings.divider_colors[i]; i++)
    g_strstrip(t->settings.divider_colors[i]);
  t->settings.plain = !get_bool(kf, look, "code-coloring", !t->settings.minimal);
  char **off = g_key_file_get_string_list(kf, "settings", "language-servers-off", NULL, NULL);
  t->settings.servers_off = 0;
  for (int i = 0; off && off[i]; i++) {
    ServerKind kind = server_by_id(g_strstrip(off[i]));
    if (kind != SERVER_NONE)
      t->settings.servers_off |= 1u << kind;
  }
  g_strfreev(off);
  g_strfreev(t->settings.status_off);
  t->settings.status_off = g_key_file_get_string_list(kf, look, "status-items-off", NULL, NULL);
  if (!t->settings.status_off && t->settings.minimal)
    t->settings.status_off = g_strdupv((char **)minimal_status_off);
  for (int i = 0; t->settings.status_off && t->settings.status_off[i]; i++)
    g_strstrip(t->settings.status_off[i]);
  off = g_key_file_get_string_list(kf, "settings", "panels-off", NULL, NULL);
  t->settings.panels_off = 0;
  for (int i = 0; off && off[i]; i++)
    for (int p = 0; p < PANELS; p++)
      if (strcmp(g_strstrip(off[i]), panel_names[p]) == 0)
        t->settings.panels_off |= 1u << p;
  g_strfreev(off);
  g_free(t->settings.font);
  g_free(t->settings.files_font);
  g_free(t->settings.ui_font);
  t->settings.font = g_key_file_get_string(kf, "settings", "font", NULL);
  t->settings.ui_font = g_key_file_get_string(kf, "settings", "interface-font", NULL);
  if (t->settings.ui_font && !*g_strstrip(t->settings.ui_font))
    g_clear_pointer(&t->settings.ui_font, g_free);
  t->settings.files_font = g_key_file_get_string(kf, "settings", "file-manager-font", NULL);
  g_free(t->settings.language);
  t->settings.language = g_key_file_get_string(kf, "settings", "language", NULL);
  if (t->settings.language && (!*g_strstrip(t->settings.language) || strcmp(t->settings.language, "system") == 0))
    g_clear_pointer(&t->settings.language, g_free);
  if (!t->settings.font || !*t->settings.font)
    g_set_str(&t->settings.font, DEFAULT_FONT);
  if (!t->settings.files_font || !*t->settings.files_font)
    g_set_str(&t->settings.files_font, DEFAULT_FONT);
  g_free(t->settings.clangd.extra);
  t->settings.clangd.extra = g_key_file_get_string(kf, "settings", "clangd-extra-flags", NULL);
  if (t->settings.clangd.extra && !*g_strstrip(t->settings.clangd.extra))
    g_clear_pointer(&t->settings.clangd.extra, g_free);
  g_free(theme);
  g_key_file_free(kf);
  if (moved) {
    session_save_settings(t); /* settings.ini, with its comments */
    GKeyFile *session = load_to_change();
    if (g_key_file_remove_group(session, "settings", NULL))
      store(session);
    finish_change(session);
  }
  g_free(path);
}

/* Puts comment over key in [settings] (the file is read and edited by hand). */
static void explain(GKeyFile *kf, const char *key, const char *comment)
{
  g_key_file_set_comment(kf, "settings", key, comment, NULL);
}

char *session_settings_problem(void)
{
  char *path = settings_file(), *why = NULL;
  GError *error = NULL;

  g_key_file_free(load_checked(path, &error));
  if (error)
    why = g_strdup(error->message);
  g_clear_error(&error);
  g_free(path);
  return why;
}

void session_save_settings(App *t)
{
  char *path = settings_file();
  GError *problem = NULL;
  GKeyFile *session = load_to_change();
  GKeyFile *kf = load_checked(path, &problem); /* keeps what was added by hand */

  if (problem) { /* written over with t-code's settings only: what was typed by hand goes aside, not away */
    keep_bad(path, problem->message);
    g_error_free(problem);
  }

  g_key_file_set_comment(kf, NULL, NULL,
                         " t-code's settings, also in the Settings window (Ctrl+,). A change saved here applies at"
                         " once.\n The look: theme.css next to this file (\"Preferences: Open Theme CSS\"), the"
                         " editor's colors:\n styles/dark-classic.xml (\"Preferences: Open Editor Colors\").",
                         NULL);
  const char *look = look_group(t);
  g_key_file_set_string(kf, look, "theme", t->settings.square ? "square" : "rounded");
  if (g_key_file_has_key(kf, "settings", "theme", NULL)) /* not when Insane Minimal mode was all there ever was */
    explain(kf, "theme", " rounded: the panels as rounded cards on a darker frame; square: flat, lines between them");
  g_key_file_set_string(kf, "settings", "color-theme",
                        t->settings.color_theme ? t->settings.color_theme : DEFAULT_COLOR_THEME);
  explain(kf, "color-theme",
          " dark-classic, light-classic, dracula, nord, ...: \"Preferences: Color Theme\" lists them all");
  g_key_file_remove_key(kf, "settings", "divider-color", NULL); /* before 0.5.2: one for every theme */
  g_key_file_set_string_list(
      kf, "settings", "divider-colors",
      (const char *const *)(t->settings.divider_colors ? t->settings.divider_colors : (char *[]){ NULL }),
      t->settings.divider_colors ? g_strv_length(t->settings.divider_colors) : 0);
  explain(kf, "divider-colors",
          " The dividers' color between the panels for each color theme, as theme=CSS color"
          " (dark-classic=#3c3c3c;nord=red;);\n a theme not listed: its own divider color");
  g_key_file_set_boolean(kf, look, "code-coloring", !t->settings.plain);
  if (g_key_file_has_key(kf, "settings", "code-coloring", NULL))
    explain(kf, "code-coloring", " Syntax colors in the editors (also F7)");
  for (size_t i = 0; i < G_N_ELEMENTS(settings); i++) {
    const Setting *setting = &settings[i];
    int fallback;
    const char *group = setting_group(t, setting, &fallback);
    if (setting->number)
      g_key_file_set_integer(kf, group, setting->key, *setting_field(t, setting));
    else
      g_key_file_set_boolean(kf, group, setting->key, *setting_field(t, setting));
    if (g_key_file_has_key(kf, "settings", setting->key, NULL))
      explain(kf, setting->key, setting->comment);
  }
  GPtrArray *off = g_ptr_array_new();
  for (int kind = 0; kind < SERVER_NONE; kind++)
    if (!server_enabled(t, kind))
      g_ptr_array_add(off, (gpointer)server_id(kind));
  g_key_file_set_string_list(kf, "settings", "language-servers-off", (const char *const *)off->pdata, off->len);
  g_ptr_array_free(off, TRUE);
  explain(kf, "language-servers-off",
          " Built-in language servers turned off, by name: clangd;pylsp;gopls;rust-analyzer;\n"
          " typescript-language-server;vscode-json-language-server;yaml-language-server;marksman;neocmakelsp.\n"
          " A plugin's server for the same files takes their place");
  off = g_ptr_array_new();
  for (int p = 0; p < PANELS; p++)
    if (t->settings.panels_off & (1u << p))
      g_ptr_array_add(off, (gpointer)panel_names[p]);
  g_key_file_set_string_list(kf, "settings", "panels-off", (const char *const *)off->pdata, off->len);
  g_ptr_array_free(off, TRUE);
  g_key_file_set_string_list(
      kf, look, "status-items-off",
      (const char *const *)(t->settings.status_off ? t->settings.status_off : (char *[]){ NULL }),
      t->settings.status_off ? g_strv_length(t->settings.status_off) : 0);
  if (g_key_file_has_key(kf, "settings", "status-items-off", NULL))
    explain(kf, "status-items-off",
            " Status bar items turned off (right-click the status bar): branch;problems;flags;build-status;progress;\n"
            " no-lsp;font-scale;indent;position;keybinds, and a plugin's item as plugin:<its key>");
  explain(kf, "panels-off",
          " Panels turned off, by name: files;scm;search;shell;debug;run;problems;outline;hierarchy;testing;plugins.\n"
          " They open nowhere (scm: no git in the background either); the Panels menu turns them on again");
  g_key_file_set_string(kf, "settings", "font", t->settings.font);
  explain(kf, "font", " Editors and the terminal: a font name and size, like Cascadia Code 11");
  g_key_file_set_string(kf, "settings", "file-manager-font", t->settings.files_font);
  explain(kf, "file-manager-font", " The Files panel and Open Tabs: any font, fixed width or not");
  g_key_file_set_string(kf, "settings", "interface-font", t->settings.ui_font ? t->settings.ui_font : "");
  explain(kf, "interface-font",
          " Menus, panels, the status bar and dialogs: a font name and size, like Adwaita Sans 11;\n"
          " empty: t-code's own (Inter 10.5); system: the desktop's interface font");
  g_key_file_set_string(kf, "settings", "language", t->settings.language ? t->settings.language : "");
  explain(kf, "language",
          " The interface's language: en, tr, ...; empty: the desktop's (takes effect at the next start)");
  g_key_file_set_string(kf, "settings", "clangd-extra-flags", t->settings.clangd.extra ? t->settings.clangd.extra : "");
  explain(kf, "clangd-extra-flags",
          " More clangd flags, as in a shell (--header-insertion=never --log=verbose ...), after t-code's: they"
          " win");
  if (t->settings.minimal)
    g_key_file_set_comment(kf, MINIMAL, NULL,
                           " Insane Minimal mode's own values for these settings, used while insane-minimal = true;"
                           " what each one does:\n the same key in [settings]",
                           NULL);
  store_to(kf, path);
  g_key_file_set_double(session, "window", "font-scale", t->settings.font_scale);
  g_key_file_set_double(session, "window", "preview-scale", t->settings.preview_scale);
  g_key_file_set_double(session, "window", "html-preview-scale", t->settings.html_preview_scale);
  store(session);
  finish_change(session);
  g_key_file_free(kf);
  g_free(path);
}

void session_set_minimal(App *t, gboolean on)
{
  session_save_settings(t); /* the ones of now, where they belong */
  char *path = settings_file();
  GKeyFile *kf = load_from(path);

  g_key_file_set_boolean(kf, "settings", MINIMAL, on);
  store_to(kf, path);
  g_key_file_free(kf);
  g_free(path);
  session_load_settings(t);
}

/* The panels' layout ------------------------------------------------------------------------- */

#define MINIMAL_WINDOW "window-minimal"

/* Whether a key of [window] is about the panels' places and sizes. */
static gboolean is_layout_key(const char *key)
{
  static const char *const names[] = { "panel-order",   "files-width",   "right-size",    "bottom-size",
                                       "files-visible", "right-visible", "shell-visible", NULL };

  return g_str_has_prefix(key, "dock") || g_strv_contains(names, key);
}

/* Copies the panels' layout from one key file's group to another's, instead of the one there. */
static void copy_layout(GKeyFile *from, const char *from_group, GKeyFile *to, const char *to_group)
{
  char **old = g_key_file_get_keys(to, to_group, NULL, NULL),
       **keys = g_key_file_get_keys(from, from_group, NULL, NULL);

  for (int i = 0; old && old[i]; i++)
    if (is_layout_key(old[i]))
      g_key_file_remove_key(to, to_group, old[i], NULL);
  for (int i = 0; keys && keys[i]; i++) {
    char *value = is_layout_key(keys[i]) ? g_key_file_get_value(from, from_group, keys[i], NULL) : NULL;
    if (value)
      g_key_file_set_value(to, to_group, keys[i], value);
    g_free(value);
  }
  g_strfreev(old);
  g_strfreev(keys);
}

/* The panels' layout for the mode they stand in (t->layout.minimal), as a key file's [window]: what the
 * docks read and write. Insane Minimal mode starts from the usual places with every side hidden. */
static GKeyFile *layout_file(App *t, GKeyFile *session)
{
  GKeyFile *kf = g_key_file_new();
  gboolean own = t->layout.minimal && g_key_file_has_group(session, MINIMAL_WINDOW);

  copy_layout(session, own ? MINIMAL_WINDOW : "window", kf, "window");
  if (t->layout.minimal && !own) {
    g_key_file_set_boolean(kf, "window", "files-visible", FALSE);
    g_key_file_set_boolean(kf, "window", "right-visible", FALSE);
    g_key_file_set_boolean(kf, "window", "shell-visible", FALSE);
  }
  return kf;
}

static void apply_layout(App *t, GKeyFile *session)
{
  GKeyFile *kf = layout_file(t, session);

  docks_restore(t, kf);
  gtk_paned_set_position(t->layout.hpaned, MAX(get_int(kf, "window", "files-width", 280), 80));
  t->layout.sizes[1] = CLAMP(get_int(kf, "window", "bottom-size", 240), 100, 1200); /* given at the first size */
  t->layout.sizes[2] = CLAMP(get_int(kf, "window", "right-size", 280), 170, 1600);
  if (gtk_widget_get_visible(t->layout.left))
    gtk_widget_set_visible(t->layout.left, get_bool(kf, "window", "files-visible", TRUE));
  if (gtk_widget_get_visible(t->layout.right))
    gtk_widget_set_visible(t->layout.right, get_bool(kf, "window", "right-visible", TRUE));
  if (gtk_widget_get_visible(t->layout.bottom))
    gtk_widget_set_visible(t->layout.bottom, get_bool(kf, "window", "shell-visible", TRUE));
  if (t->project.files_only) { /* only the editors, like a terminal editor; the terminal if asked for */
    gtk_widget_set_visible(t->layout.left, FALSE);
    gtk_widget_set_visible(t->layout.right, FALSE);
    gtk_widget_set_visible(t->layout.bottom, t->settings.files_terminal && !t->layout.minimal);
  }
  g_key_file_free(kf);
}

static void save_layout(App *t, GKeyFile *session)
{
  GKeyFile *kf = layout_file(t, session);

  docks_save(t, kf);
  if (gtk_widget_get_visible(t->layout.left) && gtk_paned_get_position(t->layout.hpaned) >= 48)
    g_key_file_set_integer(kf, "window", "files-width", gtk_paned_get_position(t->layout.hpaned));
  if (gtk_widget_get_visible(t->layout.right) && gtk_widget_get_width(t->layout.right) >= 170)
    g_key_file_set_integer(kf, "window", "right-size", gtk_widget_get_width(t->layout.right));
  if (gtk_widget_get_visible(t->layout.bottom) && gtk_widget_get_height(t->layout.bottom) >= 100)
    g_key_file_set_integer(kf, "window", "bottom-size", gtk_widget_get_height(t->layout.bottom));
  g_key_file_set_boolean(kf, "window", "files-visible", gtk_widget_get_visible(t->layout.left));
  g_key_file_set_boolean(kf, "window", "right-visible", gtk_widget_get_visible(t->layout.right));
  g_key_file_set_boolean(kf, "window", "shell-visible", gtk_widget_get_visible(t->layout.bottom));
  copy_layout(kf, "window", session, t->layout.minimal ? MINIMAL_WINDOW : "window");
  g_key_file_free(kf);
}

void session_follow_minimal(App *t)
{
  if (!t->layout.left || t->layout.minimal == t->settings.minimal)
    return;
  GKeyFile *session = load_to_change();
  if (!t->project.files_only) { /* with files alone the panels' layout is not kept */
    save_layout(t, session);
    store(session);
  }
  t->layout.minimal = t->settings.minimal;
  apply_layout(t, session);
  finish_change(session);
  GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(t->window));
  if (!focus || !gtk_widget_get_mapped(focus)) /* it was in a panel that hid */
    focus_current_tab(t);
}

/* Started with files only: a window FILES_ONLY_ROWS lines of the editor's font tall and a fifth
 * narrower than FILES_ONLY_COLUMNS of it, plus the title, tab, breadcrumb and status bars around it. */
#define FILES_ONLY_COLUMNS 120
#define FILES_ONLY_ROWS 30

static void files_only_size(App *t, double scale, int *width, int *height)
{
  PangoContext *context = gtk_widget_create_pango_context(GTK_WIDGET(t->window));
  PangoFontDescription *desc = pango_font_description_from_string(t->settings.font ? t->settings.font : "Monospace 11");
  int size = pango_font_description_get_size(desc);

  if (size <= 0)
    size = 11 * PANGO_SCALE;
  pango_font_description_set_size(desc, (int)(size * (scale > 0 ? scale : 1.0)));
  PangoFontMetrics *metrics = pango_context_get_metrics(context, desc, NULL);
  int column = MAX(pango_font_metrics_get_approximate_digit_width(metrics) / PANGO_SCALE, 6);
  int row = pango_font_metrics_get_height(metrics) / PANGO_SCALE;
  if (row <= 0)
    row = (pango_font_metrics_get_ascent(metrics) + pango_font_metrics_get_descent(metrics)) / PANGO_SCALE;
  row = MAX(row, 10);
  /* the line numbers and the gutter's marks, the minimap and the scrollbar */
  /* 20 % narrower than all that: a terminal editor's window, not a workspace */
  *width = ((FILES_ONLY_COLUMNS + 8) * column + (t->settings.minimap ? 110 : 0) + 20) * 4 / 5;
  *height = FILES_ONLY_ROWS * row + 46 + 34 + (t->settings.breadcrumbs ? 26 : 0) + (t->settings.status_bar ? 28 : 0);
  pango_font_metrics_unref(metrics);
  pango_font_description_free(desc);
  g_object_unref(context);
}

void session_apply_window(App *t)
{
  GKeyFile *kf = load();
  double scale = get_double(kf, "window", "font-scale", 1.0);
  double preview_scale = get_double(kf, "window", "preview-scale", 1.0);
  double html_preview_scale = get_double(kf, "window", "html-preview-scale", 1.0);

  if (t->project.files_only) { /* its own size (once resized), never maximized */
    int width, height;
    files_only_size(t, scale, &width, &height);
    gtk_window_set_default_size(t->window, get_int(kf, "window", "files-only-width", width),
                                get_int(kf, "window", "files-only-height", height));
  } else
    gtk_window_set_default_size(t->window, get_int(kf, "window", "width", 1400), get_int(kf, "window", "height", 900));
  scm_set_commits_height(CLAMP(get_int(kf, "window", "scm-commits-height", 0), 0, 4000));
  scm_show_commits(get_bool(kf, "window", "scm-commits", TRUE));
  open_tabs_show(get_bool(kf, "window", "open-tabs", TRUE));
  if (!t->project.files_only && get_bool(kf, "window", "maximized", FALSE))
    gtk_window_maximize(t->window);
  t->layout.minimal = t->settings.minimal;
  apply_layout(t, kf);
  char *page = g_key_file_get_string(kf, "window", "sidebar-page", NULL);
  if (!page || !*page)
    g_set_str(&page, "files"); /* the first run: the panels were moved in, the last one shows */
  GtkStack *stack = panel_stack(t, page);
  if (stack && !g_key_file_has_key(kf, "window", "docks-left", NULL)) /* each dock keeps its own page now */
    gtk_stack_set_visible_child_name(stack, page);
  g_free(page);
  if (scale > 0)
    set_font_scale(t, scale);
  if (preview_scale > 0)
    set_preview_zoom_scale(t, preview_scale);
  if (html_preview_scale > 0)
    set_html_preview_zoom_scale(t, html_preview_scale);
  g_key_file_free(kf);
}

void session_load_project(App *t)
{
  GKeyFile *kf = load();
  char *group = project_group(t);

  t->project.indent.width = CLAMP(get_int(kf, group, "indent-width", 0), 0, 16);
  t->project.indent.tabs = get_bool(kf, group, "indent-tabs", FALSE);
  char **breakpoints = g_key_file_get_string_list(kf, group, "breakpoints", NULL, NULL);
  char **conditions = g_key_file_get_string_list(kf, group, "breakpoint-conditions", NULL, NULL);
  char **logs = g_key_file_get_string_list(kf, group, "breakpoint-logs", NULL, NULL);
  breakpoints_restore(t, breakpoints, conditions, logs);
  debug_view_breakpoints_changed(t);
  g_strfreev(logs);
  g_strfreev(conditions);
  g_strfreev(breakpoints);
  char **watches = g_key_file_get_string_list(kf, group, "watch", NULL, NULL);
  debug_view_set_watches(watches);
  g_strfreev(watches);
  char *vcs = g_key_file_get_string(kf, group, "vcs", NULL);
  git_set_chosen_kind(vcs_kind_named(vcs)); /* several repositories hold the project: the one chosen */
  g_free(vcs);
  char *message = g_key_file_get_string(kf, group, "commit-message", NULL);
  scm_set_message(message); /* none: the last project's goes */
  g_free(message);
  char **terminals = g_key_file_get_string_list(kf, group, "terminals", NULL, NULL);
  char **names = g_key_file_get_string_list(kf, group, "terminal-names", NULL, NULL);
  shell_restore(t, terminals, names);
  char *panes = g_key_file_get_string(kf, group, "terminal-panes", NULL);
  shell_restore_panes(t, panes);
  g_free(panes);
  g_strfreev(names);
  g_strfreev(terminals);
  char **expanded = g_key_file_get_string_list(kf, group, "expanded-folders", NULL, NULL);
  files_restore_expanded(t, expanded);
  g_strfreev(expanded);
  g_free(group);
  g_key_file_free(kf);
}

void session_save_project_indent(App *t)
{
  GKeyFile *kf = load_to_change();
  char *group = project_group(t);

  g_key_file_set_string(kf, group, "root", t->project.root);
  if (t->project.indent.width > 0) {
    g_key_file_set_integer(kf, group, "indent-width", t->project.indent.width);
    g_key_file_set_boolean(kf, group, "indent-tabs", t->project.indent.tabs);
  } else {
    g_key_file_remove_key(kf, group, "indent-width", NULL);
    g_key_file_remove_key(kf, group, "indent-tabs", NULL);
  }
  store(kf);
  g_free(group);
  finish_change(kf);
}

char *session_project_value(App *t, const char *key)
{
  GKeyFile *kf = load();
  char *group = project_group(t);
  char *value = g_key_file_get_string(kf, group, key, NULL);

  g_free(group);
  g_key_file_free(kf);
  return value;
}

void session_set_project_value(App *t, const char *key, const char *value)
{
  GKeyFile *kf = load_to_change();
  char *group = project_group(t);

  g_key_file_set_string(kf, group, "root", t->project.root);
  if (value)
    g_key_file_set_string(kf, group, key, value);
  else
    g_key_file_remove_key(kf, group, key, NULL);
  store(kf);
  g_free(group);
  finish_change(kf);
}

/* A group's keys: window 0's first group "tabs" / "active", its next ones "tabs-1" / "active-1", ...; the
 * second window's "tabs-window", "tabs-window-1", ... */
static char *group_key(const char *what, int window, int index)
{
  const char *suffix = window ? "-window" : "";

  return index ? g_strdup_printf("%s%s-%d", what, suffix, index) : g_strconcat(what, suffix, NULL);
}

/* Opens the tabs saved under key into group; returns how many opened. */
static int restore_group(App *t, GKeyFile *kf, const char *group_name, GtkNotebook *group, const char *key,
                         const char *active_key)
{
  char **tabs = g_key_file_get_string_list(kf, group_name, key, NULL, NULL);
  int opened = 0;

  t->editors.active = group;
  for (int i = 0; tabs && tabs[i]; i++) {
    gboolean preview = g_str_has_prefix(tabs[i], PREVIEW_PREFIX);
    const char *path = preview ? tabs[i] + strlen(PREVIEW_PREFIX) : tabs[i];
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR))
      continue;
    if (preview)
      open_preview(t, path);
    else
      open_file(t, path);
    opened++;
  }
  if (opened && gtk_notebook_get_n_pages(group) > 0)
    gtk_notebook_set_current_page(group,
                                  MIN(get_int(kf, group_name, active_key, 0), gtk_notebook_get_n_pages(group) - 1));
  g_strfreev(tabs);
  return opened;
}

/* Gives a window its saved groups and their tabs; returns how many tabs opened. Before layouts were
 * saved, the main window had "tabs" and "tabs-side" (a group right of it). */
static int restore_window(App *t, GKeyFile *kf, const char *group_name, int window)
{
  const char *layout_key = window ? "layout-window" : "layout";
  char *layout = g_key_file_get_string(kf, group_name, layout_key, NULL);
  int opened = 0;

  if (!layout || !set_groups_layout(t, window, layout)) {
    char **side = window ? NULL : g_key_file_get_string_list(kf, group_name, "tabs-side", NULL, NULL);
    if (side && side[0]) {
      GtkNotebook *first = window_first_group(t, 0);
      opened += restore_group(t, kf, group_name, first, "tabs", "active");
      opened += restore_group(t, kf, group_name, split_group(first, SPLIT_RIGHT), "tabs-side", "active-side");
      g_strfreev(side);
      g_free(layout);
      prune_empty_groups(t, window);
      return opened;
    }
    g_strfreev(side);
  }
  g_free(layout);
  GPtrArray *groups = g_ptr_array_new();
  for (int g = 0; g < group_count(t); g++)
    if (group_window(t, group_nth(t, g)) == window)
      g_ptr_array_add(groups, group_nth(t, g));
  for (guint g = 0; g < groups->len; g++) {
    char *key = group_key("tabs", window, g), *active_key = group_key("active", window, g);
    opened += restore_group(t, kf, group_name, g_ptr_array_index(groups, g), key, active_key);
    g_free(key);
    g_free(active_key);
  }
  g_ptr_array_unref(groups);
  prune_empty_groups(t, window);
  return opened;
}

gboolean session_restore_tabs(App *t)
{
  GKeyFile *kf = load();
  char *group = project_group(t);
  int opened;

  opened = restore_window(t, kf, group, 0);
  char **window = g_key_file_get_string_list(kf, group, "tabs-window", NULL, NULL);
  if (window && window[0]) { /* the second window's tabs */
    show_second_window(t);
    int restored = restore_window(t, kf, group, 1);
    if (!restored) /* its files are gone */
      gtk_window_close(t->editors.second);
    opened += restored;
  }
  g_strfreev(window);
  t->editors.active = window_first_group(t, 0);
  if (opened) {
    focus_current_tab(t);
    g_message("Restored %d %s for %s", opened, opened == 1 ? "tab" : "tabs", t->project.root);
  }
  g_free(group);
  g_key_file_free(kf);
  return opened > 0;
}

/* Never a project: on Windows, the folders a shortcut or Explorer starts t-code in (System32, its own),
 * which an older t-code opened, and put among the recent ones. */
static gboolean no_project(const char *dir)
{
#ifdef G_OS_WIN32
  return win32_start_folder(dir);
#else
  (void)dir;
  return FALSE;
#endif
}

/* kf's recent folders, each once and without the folders that are no project (g_strfreev; NULL: none
 * kept). On Windows an older t-code kept "C:\\dir" beside "C:/dir". */
static char **read_recent(GKeyFile *kf)
{
  char **recent = g_key_file_get_string_list(kf, "recent", "folders", NULL, NULL);
  int kept = 0;

  for (int i = 0; recent && recent[i]; i++) {
    char *dir = recent[i];
    gboolean drop = no_project(dir);
#ifdef G_OS_WIN32
    win32_slashes(dir);
#endif
    for (int j = 0; j < kept && !drop; j++)
      drop = strcmp(recent[j], dir) == 0;
    if (drop)
      g_free(dir);
    else
      recent[kept++] = dir;
  }
  if (recent)
    recent[kept] = NULL;
  return recent;
}

/* root at the top of kf's recent folders. */
static void put_recent(GKeyFile *kf, const char *root)
{
  char **old = read_recent(kf);
  GPtrArray *list = g_ptr_array_new();

  g_ptr_array_add(list, (char *)root);
  for (int i = 0; old && old[i] && list->len < MAX_RECENT; i++)
    if (strcmp(old[i], root) != 0)
      g_ptr_array_add(list, old[i]);
  g_key_file_set_string_list(kf, "recent", "folders", (const char *const *)list->pdata, list->len);
  g_ptr_array_free(list, TRUE);
  g_strfreev(old);
}

static guint save_id; /* session_save_later()'s */

/* The project's own part: its tabs, breakpoints, watches, terminals, open folders. */
static void save_project(App *t, GKeyFile *kf)
{
  char *group = project_group(t);

  g_key_file_set_string(kf, group, "root", t->project.root);
  if (git_chosen_kind() != VCS_NONE)
    g_key_file_set_string(kf, group, "vcs", vcs_program(git_chosen_kind()));
  else
    g_key_file_remove_key(kf, group, "vcs", NULL);
  char *message = scm_message(); /* a commit message not committed yet comes back with the project */
  if (*message)
    g_key_file_set_string(kf, group, "commit-message", message);
  else
    g_key_file_remove_key(kf, group, "commit-message", NULL);
  g_free(message);
  char **keys = g_key_file_get_keys(kf, group, NULL, NULL); /* the groups as they were last time go */
  for (int i = 0; keys && keys[i]; i++)
    if (g_str_has_prefix(keys[i], "tabs") || g_str_has_prefix(keys[i], "active") || g_str_has_prefix(keys[i], "layout"))
      g_key_file_remove_key(kf, group, keys[i], NULL);
  g_strfreev(keys);
  for (int w = 0; w < 2; w++) {
    char *layout = groups_layout(t, w);
    if (layout)
      g_key_file_set_string(kf, group, w ? "layout-window" : "layout", layout);
    g_free(layout);
  }
  for (int g = 0, in_window[2] = { 0, 0 }; g < group_count(t); g++) {
    GtkNotebook *notebook = group_nth(t, g);
    int window = group_window(t, notebook), index = in_window[window]++;
    int n = gtk_notebook_get_n_pages(notebook), kept = 0, active = 0;
    int current = gtk_notebook_get_current_page(notebook);
    char **tabs = g_new0(char *, n + 1);
    for (int i = 0; i < n; i++) {
      Tab *tab = g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(notebook, i)), "t-code-tab");
      if (i == current) /* counted among the kept tabs (an old version: the one before it) */
        active = MAX(kept - (tab->compare.with ? 1 : 0), 0);
      if (tab->compare.with) /* old versions in a comparison live in a temp folder */
        continue;
      /* a library's source (the server gave it), a plugin's view (the plugin opens it again) */
      if ((tab->kind == TAB_EDITOR && lsp_is_alias(tab->path)) || tab->kind == TAB_VIEW)
        continue;
      tabs[kept++] = tab->kind == TAB_PREVIEW ? g_strconcat(PREVIEW_PREFIX, tab->path, NULL) : g_strdup(tab->path);
    }
    char *key = group_key("tabs", window, index), *active_key = group_key("active", window, index);
    g_key_file_set_string_list(kf, group, key, (const char *const *)tabs, kept);
    g_key_file_set_integer(kf, group, active_key, active);
    g_free(key);
    g_free(active_key);
    g_strfreev(tabs);
  }
  char **conditions = NULL, **logs = NULL, **breakpoints = breakpoints_save(t, &conditions, &logs);
  gboolean any_condition = FALSE, any_log = FALSE;
  for (int i = 0; conditions[i]; i++)
    any_condition |= *conditions[i] != '\0';
  for (int i = 0; logs[i]; i++)
    any_log |= *logs[i] != '\0';
  if (breakpoints)
    g_key_file_set_string_list(kf, group, "breakpoints", (const char *const *)breakpoints, g_strv_length(breakpoints));
  else
    g_key_file_remove_key(kf, group, "breakpoints", NULL);
  if (any_condition) /* in the same order as breakpoints, "" for none */
    g_key_file_set_string_list(kf, group, "breakpoint-conditions", (const char *const *)conditions,
                               g_strv_length(conditions));
  else
    g_key_file_remove_key(kf, group, "breakpoint-conditions", NULL);
  if (any_log)
    g_key_file_set_string_list(kf, group, "breakpoint-logs", (const char *const *)logs, g_strv_length(logs));
  else
    g_key_file_remove_key(kf, group, "breakpoint-logs", NULL);
  g_strfreev(logs);
  g_strfreev(conditions);
  g_strfreev(breakpoints);
  char **watches = debug_view_watches();
  if (watches && *watches)
    g_key_file_set_string_list(kf, group, "watch", (const char *const *)watches, g_strv_length(watches));
  else
    g_key_file_remove_key(kf, group, "watch", NULL);
  g_strfreev(watches);
  char **names = NULL, **terminals = shell_folders(t, &names);
  if (*terminals) { /* the terminal tabs after the first one */
    g_key_file_set_string_list(kf, group, "terminals", (const char *const *)terminals, g_strv_length(terminals));
    g_key_file_set_string_list(kf, group, "terminal-names", (const char *const *)names, g_strv_length(names));
  } else {
    g_key_file_remove_key(kf, group, "terminals", NULL);
    g_key_file_remove_key(kf, group, "terminal-names", NULL);
  }
  g_strfreev(names);
  g_strfreev(terminals);
  char *panes = shell_panes(t);
  if (panes)
    g_key_file_set_string(kf, group, "terminal-panes", panes);
  else
    g_key_file_remove_key(kf, group, "terminal-panes", NULL);
  g_free(panes);
  char **expanded = files_expanded_folders();
  if (t->settings.remember_expanded && expanded && *expanded)
    g_key_file_set_string_list(kf, group, "expanded-folders", (const char *const *)expanded, g_strv_length(expanded));
  else
    g_key_file_remove_key(kf, group, "expanded-folders", NULL);
  g_strfreev(expanded);
  g_free(group);
}

/* The size the window is to open with again: GTK keeps the default size at the one it has (not the maximized
 * one), with its border. The widget's own size is without: on Windows, where the border is 1 px, the window
 * was 2 px smaller at each start. */
static void window_size(App *t, int *width, int *height)
{
  gtk_window_get_default_size(t->window, width, height);
  if (*width <= 0 || *height <= 0) {
    *width = gtk_widget_get_width(GTK_WIDGET(t->window));
    *height = gtk_widget_get_height(GTK_WIDGET(t->window));
  }
}

void session_save(App *t)
{
  g_clear_handle_id(&save_id, g_source_remove); /* this is it */
  GKeyFile *kf = load_to_change();
  gboolean maximized = gtk_window_is_maximized(t->window);
  int width, height;

  window_size(t, &width, &height);
  if (t->project.files_only) { /* no project: only the window's own size, the panels' layout stays */
    int fit_width, fit_height;
    files_only_size(t, t->settings.font_scale, &fit_width, &fit_height);
    gboolean normal = !maximized && !gtk_window_is_fullscreen(t->window) && width > 0;
    if (normal && (ABS(width - fit_width) > 8 || ABS(height - fit_height) > 8)) { /* resized: kept */
      g_key_file_set_integer(kf, "window", "files-only-width", width);
      g_key_file_set_integer(kf, "window", "files-only-height", height);
      store(kf);
    } else if (normal && g_key_file_has_key(kf, "window", "files-only-width", NULL)) { /* the font's size again */
      g_key_file_remove_key(kf, "window", "files-only-width", NULL);
      g_key_file_remove_key(kf, "window", "files-only-height", NULL);
      store(kf);
    }
    finish_change(kf);
    return;
  }
  if (!maximized) {
    g_key_file_set_integer(kf, "window", "width", width);
    g_key_file_set_integer(kf, "window", "height", height);
  }
  g_key_file_set_boolean(kf, "window", "maximized", maximized);
  save_layout(t, kf);
  g_key_file_set_double(kf, "window", "font-scale", t->settings.font_scale);
  g_key_file_set_double(kf, "window", "preview-scale", t->settings.preview_scale);
  g_key_file_set_double(kf, "window", "html-preview-scale", t->settings.html_preview_scale);
  g_key_file_set_boolean(kf, "window", "scm-commits", scm_commits_shown());
  if (scm_commits_height() > 0)
    g_key_file_set_integer(kf, "window", "scm-commits-height", scm_commits_height());
  g_key_file_set_boolean(kf, "window", "open-tabs", open_tabs_shown());

  /* Saved on its way out (closed, switched away from): with several windows open, the one closed last
   * is the one the app menu opens next, not the one opened last. Home means no folder. */
  if (strcmp(t->project.root, g_get_home_dir()) != 0)
    put_recent(kf, t->project.root);
  save_project(t, kf);
  store(kf);
  finish_change(kf);
}

/* Tabs open, close and move all the time: they are written a moment after, so that a crash (or a lost
 * display) does not take them along. */
#define SAVE_LATER_MS 2000

static gboolean save_tabs(gpointer data)
{
  App *t = data;

  save_id = 0;
  if (t->closing || !t->window || t->project.files_only)
    return G_SOURCE_REMOVE;
  GKeyFile *kf = load_to_change();
  char *before = g_key_file_to_data(kf, NULL, NULL);
  save_project(t, kf);
  char *after = g_key_file_to_data(kf, NULL, NULL), *path = session_file();
  GError *error = NULL;
  /* replaced in one step, but without waiting for the disk: this runs while the user works */
  if (strcmp(before, after) != 0 &&
      !g_file_set_contents_full(path, after, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error)) {
    g_warning("cannot save %s: %s", path, error->message);
    g_clear_error(&error);
  }
  finish_change(kf);
  g_free(path);
  g_free(after);
  g_free(before);
  return G_SOURCE_REMOVE;
}

void session_save_later(App *t)
{
  if (!save_id && !t->closing)
    save_id = g_timeout_add(SAVE_LATER_MS, save_tabs, t);
}

char **session_recent(void)
{
  GKeyFile *kf = load();
  char **recent = read_recent(kf);

  g_key_file_free(kf);
  return recent;
}

/* Puts the current project at the top of the recent folders. */
void session_add_recent(App *t)
{
  GKeyFile *kf = load_to_change();

  put_recent(kf, t->project.root);
  store(kf);
  finish_change(kf);
}
