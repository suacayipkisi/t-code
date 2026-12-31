/*
 * The editor page's files (src/editor and src/lsp), included by the tests that need their static
 * functions, with stand-ins for the rest of t-code they call (tabs, the status bar, the picker).
 */
#pragma once

#include "editor/text/detect.c"
#include "window/palette.c"
#include "editor/text/blocks.c"
#include "editor/gutter/diffgutter.c"
#include "editor/gutter/folding.c"
#include "editor/gutter/breakpoints.c"
#include "editor/decor/sticky.c"
#include "git/linediff.c"
#include "git/vcs.c"
#include "editor/editing/editing.c"
#include "editor/editorview.c"
#include "editor/recovery.c"
#include "editor/editing/findbar.c"
#include "editor/text/indentconf.c"
#include "editor/decor/guides.c"
#include "editor/decor/occurrences.c"
#include "editor/editing/multicursor.c"
#include "editor/editing/snippets.c"
#include "editor/decor/blame.c"
#include "editor/decor/conflicts.c"
#include "editor/decor/breadcrumbs.c"
#include "application/errtail.c"
#include "application/i18n.c"
#include "lsp/channel.c"
#include "lsp/servers.c"
#include "lsp/json.c"
#include "lsp/client/client.c"
#include "lsp/client/documents.c"
#include "lsp/client/positions.c"
#include "lsp/client/server.c"
#include "lsp/compiledb.c"
#include "lsp/inline/corner.c"
#include "lsp/inline/completion.c"
#include "lsp/inline/diagnostics.c"
#include "lsp/problems.c"

#include "lsp/symbols/edits.c"
#include "lsp/inline/hover.c"
#include "lsp/inline/inlay.c"
#include "lsp/symbols/symbols.c"
#include "lsp/symbols/navigate.c"
#include "lsp/symbols/hierarchy.c"
#include "lsp/inline/semantic.c"
#include "lsp/inline/signature.c"
#include "project/langenv.c"

static PickerQuery picker_test_query;
static PickerChoose picker_test_choose;
static char *picker_test_label;
static char *picker_test_detail;
static char *picker_test_payload;
static char *picker_test_message;
static Tab *picker_test_tab;
static char *opened_path;
static int opened_line, opened_column;
static Tab *page_test_tabs[4]; /* the App's editors, for tab_count() / tab_nth() (the Problems panel) */
static int page_test_tab_count;
static Tab *page_test_hidden; /* the editor behind another tab of its group, for tab_shown() */

static void G_GNUC_UNUSED picker_test_reset(void)
{
  g_clear_pointer(&picker_test_label, g_free);
  g_clear_pointer(&picker_test_detail, g_free);
  g_clear_pointer(&picker_test_payload, g_free);
  g_clear_pointer(&picker_test_message, g_free);
  g_clear_pointer(&opened_path, g_free);
  picker_test_query = NULL;
  picker_test_choose = NULL;
  opened_line = opened_column = 0;
}
static void G_GNUC_UNUSED picker_test_clear_results(void)
{
  g_clear_pointer(&picker_test_label, g_free);
  g_clear_pointer(&picker_test_detail, g_free);
  g_clear_pointer(&picker_test_payload, g_free);
  g_clear_pointer(&picker_test_message, g_free);
}

/* clang-format off */
gboolean files_inside(const char *path, const char *folder) { size_t n = strlen(folder); return strncmp(path, folder, n) == 0 && (path[n] == '\0' || path[n] == '/'); }
void update_status(App *t G_GNUC_UNUSED) {}
void debug_breakpoints_changed(App *t G_GNUC_UNUSED, const char *path G_GNUC_UNUSED) {}
void debug_hover_attach(Tab *tab G_GNUC_UNUSED) {}
void testing_marks_attach(Tab *tab G_GNUC_UNUSED) {}
void testing_marks_free(TestMarks *marks G_GNUC_UNUSED) {}
gboolean disassembly_is(App *t G_GNUC_UNUSED, Tab *tab G_GNUC_UNUSED) { return FALSE; }
gboolean disassembly_breakpoint_at(App *t G_GNUC_UNUSED, int line G_GNUC_UNUSED) { return FALSE; }
void disassembly_toggle_breakpoint(App *t G_GNUC_UNUSED, int line G_GNUC_UNUSED) {}
void show_sidebar_page(App *t G_GNUC_UNUSED, const char *page G_GNUC_UNUSED) {}
static gboolean panel_test_shown; /* the Hierarchy panel shows (for its Follow) */
gboolean panel_shown(App *t G_GNUC_UNUSED, const char *page G_GNUC_UNUSED) { return panel_test_shown; }
void status_say(App *t G_GNUC_UNUSED, const char *message G_GNUC_UNUSED) {}
void status_progress_changed(App *t G_GNUC_UNUSED) {}
void outline_symbols_changed(Tab *tab G_GNUC_UNUSED) {}
void outline_cursor_moved(Tab *tab G_GNUC_UNUSED) {}
void files_problems_changed(App *t G_GNUC_UNUSED) {}
/* clang-format on */

/* The project's picked toolchain (toolchain.c's stand-in): set by the tests. */
static const char *toolchain_test_python, *toolchain_test_features, *toolchain_test_target;
char *toolchain_python(App *t G_GNUC_UNUSED, const char *root G_GNUC_UNUSED)
{
  return g_strdup(toolchain_test_python);
}
char *toolchain_server_python(App *t G_GNUC_UNUSED)
{
  return g_strdup(toolchain_test_python);
}
char *toolchain_rust_features(App *t G_GNUC_UNUSED)
{
  return g_strdup(toolchain_test_features);
}
/* project/trust.c's stand-in: the project is trusted unless a test says not; what was asked, joined by "|". */
static gboolean trust_test_refused;
static GString *trust_test_asked;
gboolean trust_folder(App *t)
{
  return t->project.root && !trust_test_refused;
}
gboolean trust_project(App *t, const char *what)
{
  if (!t->project.root || !trust_test_refused)
    return t->project.root != NULL;
  if (!trust_test_asked)
    trust_test_asked = g_string_new(NULL);
  g_string_append_printf(trust_test_asked, "%s|", what);
  return FALSE;
}
char *toolchain_rust_target(App *t G_GNUC_UNUSED)
{
  return g_strdup(toolchain_test_target);
}
/* A comparison's excerpts (diffgutter.c): no notebook page to show them in, no scrolling together. */
static void detached_free(Tab *tab)
{
  editor_view_free(tab->view);
  g_free(tab->compare.with);
  g_free(tab);
}
Tab *detached_tab(App *t, TabKind kind, GtkWidget *page)
{
  Tab *tab = g_new0(Tab, 1);

  tab->app = t;
  tab->kind = kind;
  tab->page = page;
  g_object_set_data_full(G_OBJECT(page), "t-code-tab", tab, (GDestroyNotify)detached_free);
  return tab;
}
/* clang-format off */

void comparison_show(Tab *left G_GNUC_UNUSED, GtkWidget *start G_GNUC_UNUSED, GtkWidget *end G_GNUC_UNUSED) {}
void sync_scroll(Tab *left G_GNUC_UNUSED, Tab *right G_GNUC_UNUSED) {}
void unsync_scroll(Tab *left G_GNUC_UNUSED) {}
void status_show_indent(App *t G_GNUC_UNUSED) {}
void status_show_large(App *t G_GNUC_UNUSED) {}
int tab_count(App *t G_GNUC_UNUSED) { return page_test_tab_count; }
Tab *current_tab(App *t G_GNUC_UNUSED) { return page_test_tab_count ? page_test_tabs[0] : NULL; }
Tab *tab_nth(App *t G_GNUC_UNUSED, int index) { return page_test_tabs[index]; }
gboolean tab_shown(Tab *tab) { return tab != page_test_hidden; }
Tab *find_tab(App *t G_GNUC_UNUSED, TabKind kind, const char *path)
{
  return picker_test_tab && picker_test_tab->kind == kind && g_strcmp0(picker_test_tab->path, path) == 0
             ? picker_test_tab
             : NULL;
}
void select_tab(Tab *tab G_GNUC_UNUSED) {}
Tab *editor_of_file(App *t, const char *path) { return find_tab(t, TAB_EDITOR, path); }
void open_file_at(App *t G_GNUC_UNUSED, const char *path, int line, int column)
{
  g_free(opened_path);
  opened_path = g_strdup(path);
  opened_line = line;
  opened_column = column;
}
void editor_goto(Tab *tab G_GNUC_UNUSED, int line G_GNUC_UNUSED, int column G_GNUC_UNUSED) {}
void open_file(App *t G_GNUC_UNUSED, const char *path G_GNUC_UNUSED) {}
void run_command(App *t G_GNUC_UNUSED, const char *name G_GNUC_UNUSED) {}
void save_editor(Tab *tab G_GNUC_UNUSED) {}
void refresh_branch(App *t G_GNUC_UNUSED) {}
/* The repository line blame looks in (gitstatus.c finds the project's ones); the tests set it. */
static const char *page_git_repo;
const char *git_repo_of(const char *path)
{
  return page_git_repo && path && g_str_has_prefix(path, page_git_repo) ? page_git_repo : NULL;
}
void picker_open(App *t G_GNUC_UNUSED, const char *placeholder G_GNUC_UNUSED, PickerQuery query, PickerChoose choose)
{
  picker_test_query = query;
  picker_test_choose = choose;
}
void picker_add(App *t G_GNUC_UNUSED, guint generation G_GNUC_UNUSED, const char *label, const char *detail,
                const char *payload)
{
  g_free(picker_test_label);
  g_free(picker_test_detail);
  g_free(picker_test_payload);
  picker_test_label = g_strdup(label);
  picker_test_detail = g_strdup(detail);
  picker_test_payload = g_strdup(payload);
}
void picker_message(App *t G_GNUC_UNUSED, guint generation G_GNUC_UNUSED, const char *text)
{
  g_free(picker_test_message);
  picker_test_message = g_strdup(text);
}
int fuzzy_score(const char *query G_GNUC_UNUSED, const char *text G_GNUC_UNUSED) { return 0; }
/* clang-format on */
