#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * Tests for how tabs open and close, in a whole t-code window (every module but main.c) on a
 * temporary project with a temporary config: temporary tabs (a click in the Files panel),
 * comparisons in one tab, the first run's layout and fonts, the files edited by
 * hand, debugging with gdb. Needs a display; skipped without one.
 */
#include "editor/editor.h"
#ifdef G_OS_WIN32
#include <gdk/win32/gdkwin32.h>
#endif
#include "editor/preview/state.h" /* preview_follow */
#include "project/trust.h"
#include "debug/debugger.h"
#include "debug/view/debugview.h"
#include "lsp/inline/completion.h"
#include "lsp/json.h"
#include "files/panel.h"
#include "window/hints.h"
#include "debug/disassembly.h"
#include "debug/memory.h"
#include "application/i18n.h"
#include "application/processes.h"
#include "dialogs/keybinds.h"
#include "dialogs/lspinstall.h"
#include "dialogs/problem.h"
#include "dialogs/processes.h"
#include "dialogs/settings.h"
#include "dialogs/templates.h"
#include "editor/gutter/breakpoints.h"
#include "editor/gutter/diffgutter.h"
#include "editor/dropzone.h"
#include "editor/editorview.h"
#include "editor/preview/preview.h"
#include "files/icons.h"
#ifdef HAVE_WEBKIT
#include <webkit/webkit.h>
#endif
#include "editor/recovery.h"
#include "editor/tabmenu.h"
#include "editor/tabs.h"
#include "files/fileops.h"
#include "files/opentabs.h"
#include "editor/editing/findbar.h"
#include "git/compare.h"
#include "git/scm/scm.h"
#include "ipc/socket.h"
#include "lsp/client/client.h"
#include "lsp/inline/diagnostics.h"
#include "lsp/servers.h"
#include "lsp/symbols/hierarchy.h"
#include "lsp/symbols/navigate.h"
#include "lsp/symbols/outline.h"
#include "lsp/symbols/symbols.h"
#include "plugins/manager.h"
#include "plugins/plugins.h"
#include "plugins/registry.h"
#include "popups/contextmenu.h"
#include "popups/menus.h"
#include "project/project.h"
#include "project/run/run.h"
#include "project/session.h"
#include "project/toolchain.h"
#include "project/userfiles.h"
#include "update/update.h"
#include "window/commands.h"
#include "window/secondwindow.h"
#include "window/statusbar.h"
#include "window/termpanes.h"
#include "window/terminal.h"
#include "window/palette.h"
#include "popups/picker.h"
#include "window/docks/docks.h"
#include "window/theme.h"
#include "window/window.h"
#include "broadway.h"
#include "ed25519_sign.h"
#include "util.h"
#include "widgets.h"

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <signal.h>

static App app;

static char *file(const char *name)
{
  char *path = g_build_filename(app.project.root, name, NULL);

  if (!g_file_test(path, G_FILE_TEST_EXISTS))
    g_assert_true(g_file_set_contents(path, "one\ntwo\n", -1, NULL));
  return path;
}

typedef struct {
  char *text;
  gsize length;
  char delimiter;
  GError *error;
  gboolean done;
} SocketResponse;

static void socket_response_read(GObject *source, GAsyncResult *result, gpointer data)
{
  SocketResponse *response = data;

  response->text =
      g_data_input_stream_read_upto_finish(G_DATA_INPUT_STREAM(source), result, &response->length, &response->error);
  if (!response->error) {
    int delimiter = g_data_input_stream_read_byte(G_DATA_INPUT_STREAM(source), NULL, &response->error);
    if (!response->error && delimiter != response->delimiter)
      g_set_error(&response->error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "unexpected socket response delimiter");
  }
  if (!response->text && response->length == 0 && !response->error)
    response->text = g_strdup("");
  response->done = TRUE;
}

static gboolean socket_response_done(gconstpointer data)
{
  return ((const SocketResponse *)data)->done;
}

static char *read_socket_response(GSocketConnection *conn, const char *stop, gsize stop_length)
{
  GDataInputStream *input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
  SocketResponse response = { .delimiter = stop[0] };
  g_data_input_stream_read_upto_async(input, stop, stop_length, G_PRIORITY_DEFAULT, NULL, socket_response_read,
                                      &response);
  run_until(socket_response_done, &response);
  g_assert_true(response.done);
  g_assert_no_error(response.error);
  g_object_unref(input);
  return response.text;
}

static char *read_socket_line(GDataInputStream *input)
{
  SocketResponse response = { .delimiter = '\n' };
  g_data_input_stream_read_upto_async(input, "\n", 1, G_PRIORITY_DEFAULT, NULL, socket_response_read, &response);
  run_until(socket_response_done, &response);
  g_assert_true(response.done);
  g_assert_no_error(response.error);
  return response.text;
}

/* The open tabs' file names in order, "*" after temporary ones: "a.txt* b.txt". */
static char *tabs(void)
{
  GString *text = g_string_new(NULL);

  for (int i = 0; i < tab_count(&app); i++) {
    Tab *tab = tab_nth(&app, i);
    char *name = g_path_get_basename(tab->path);
    g_string_append_printf(text, "%s%s%s", i ? " " : "", name, tab->temporary ? "*" : "");
    g_free(name);
  }
  return g_string_free(text, FALSE);
}

static gboolean tabs_are(gconstpointer want)
{
  char *now = tabs();
  gboolean same = g_strcmp0(now, want) == 0;

  g_free(now);
  return same;
}

/* The tabs are want, once what closes or opens them has run (the main loop may be slow under load). */
static void assert_tabs(const char *want)
{
  char *now;

  run_until(tabs_are, want);
  now = tabs();
  g_assert_cmpstr(now, ==, want);
  g_free(now);
}

static void close_everything(void)
{
  close_all_tabs(&app);
  join_groups(&app);
  run_for(50);
}

static gboolean current_loaded(gconstpointer data G_GNUC_UNUSED)
{
  Tab *tab = current_tab(&app);

  return !tab || tab->kind != TAB_EDITOR || !tab->view || !tab->view->loading;
}

/* The file just opened is read: under load it comes late, over the text and the cursor a test has set. */
static void wait_loaded(void)
{
  run_until(current_loaded, NULL);
  g_assert_true(current_loaded(NULL));
  run_for(20);
}

static void open_temporary(const char *name)
{
  char *path = file(name);

  open_file_temporary(&app, path);
  g_free(path);
  wait_loaded();
}

static void open_kept(const char *name)
{
  char *path = file(name);

  open_file(&app, path);
  g_free(path);
  wait_loaded();
}

static gboolean loaded(gconstpointer tab)
{
  return !((const Tab *)tab)->view->loading;
}

/* A click replaces the last click's tab, in its place; opening a file for good, or editing it, keeps
 * its tab. */
static void test_temporary(void)
{
  open_temporary("a.txt");
  assert_tabs("a.txt*");
  open_temporary("b.txt");
  assert_tabs("b.txt*");
  open_kept("b.txt"); /* a double click */
  assert_tabs("b.txt");
  open_temporary("c.txt");
  assert_tabs("b.txt c.txt*");

  open_kept("d.txt");
  select_tab(tab_nth(&app, 1)); /* c.txt; d.txt after it */
  open_temporary("e.txt");
  assert_tabs("b.txt e.txt* d.txt"); /* where c.txt was */
  open_temporary("b.txt");           /* already open: shown, nothing replaced */
  assert_tabs("b.txt e.txt* d.txt");

  run_until(loaded, tab_nth(&app, 1)); /* an edit while the file comes in is not typing */
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab_nth(&app, 1)->buffer), "x", -1); /* edited */
  assert_tabs("b.txt e.txt d.txt");
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab_nth(&app, 1)->buffer), FALSE); /* nothing to ask */
  open_temporary("f.txt"); /* after the current tab, b.txt (shown just before) */
  assert_tabs("b.txt f.txt* e.txt d.txt");
  keep_tab(tab_nth(&app, 1)); /* a double click on its tab */
  assert_tabs("b.txt f.txt e.txt d.txt");
  close_everything();
}

/* Each group has its own temporary tab. */
static void test_temporary_per_group(void)
{
  open_temporary("a.txt");
  split_group(app.editors.active, SPLIT_RIGHT); /* the right group is active now */
  open_temporary("b.txt");
  assert_tabs("a.txt* b.txt*");
  open_temporary("c.txt");
  assert_tabs("a.txt* c.txt*");
  g_assert_cmpint(group_index(&app, tab_group(tab_nth(&app, 1))), ==, 1);
  close_everything();
}

static gboolean git(const char *const *args)
{
  GPtrArray *argv = g_ptr_array_new();
  gboolean ok;
  int status = 0;

  g_ptr_array_add(argv, "git");
  for (int i = 0; args[i]; i++)
    g_ptr_array_add(argv, (gpointer)args[i]);
  g_ptr_array_add(argv, NULL);
  ok = g_spawn_sync(app.project.root, (char **)argv->pdata, NULL,
                    G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL,
                    NULL, &status, NULL) &&
       g_spawn_check_wait_status(status, NULL);
  g_ptr_array_free(argv, TRUE);
  return ok;
}

/* The old version shown next to path in its comparison tab, or NULL. */
static Tab *old_version_of(const char *path)
{
  for (int i = 0; i < tab_count(&app); i++) {
    Tab *tab = tab_nth(&app, i);
    if (g_strcmp0(tab->compare.with, path) == 0 && tab->compare.old_side)
      return tab->compare.old_side;
  }
  return NULL;
}

static gboolean compare_done(gconstpointer data G_GNUC_UNUSED)
{
  return !compare_busy();
}

static gboolean compared(gconstpointer path)
{
  return old_version_of(path) != NULL;
}

/* The comparison tab of path: its working copy on the left, the old version on the right. */
static Tab *comparison_of(const char *path)
{
  for (int i = 0; i < tab_count(&app); i++) {
    Tab *tab = tab_nth(&app, i);
    if (g_strcmp0(tab->compare.with, path) == 0 && tab->compare.old_side)
      return tab;
  }
  return NULL;
}

/* A comparison is a tab of its own with both sides ("tracked.txt @ Working ↔ <commit>"), both
 * read-only: the file's open tab stays as it was, and the left side shows its unsaved text too. Stop
 * Comparing closes the comparison; comparing again replaces it. */
static void test_comparison_one_tab(void)
{
  char *path = file("tracked.txt");
  Tab *tab, *work;
  char *text = NULL;

  if (!git((const char *[]){ "init", "-q", NULL }) || !git((const char *[]){ "add", "tracked.txt", NULL }) ||
      !git((const char *[]){ "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "one", NULL })) {
    g_test_skip("no git");
    g_free(path);
    return;
  }
  g_assert_true(g_file_set_contents(path, "one\nTWO\n", -1, NULL));
  app.project.repo_top = g_canonicalize_filename(app.project.root, NULL);
  g_set_str(&app.project.scm_top, app.project.repo_top);

  open_temporary("tracked.txt");
  work = tab_nth(&app, 0);
  run_until(loaded, work);
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(work->buffer), "one\nTWO\nthree\n", -1); /* unsaved */
  compare_with_head(&app, path);
  run_until(compared, path);              /* git answers in the background */
  assert_tabs("tracked.txt tracked.txt"); /* the file's tab (kept by the edit), then the comparison */
  g_assert_true(tab_nth(&app, 0) == work);
  g_assert_null(work->compare.old_side); /* untouched */
  tab = comparison_of(path);
  g_assert_true(tab == tab_nth(&app, 1));
  g_assert_cmpstr(tab->compare.old_side->compare.with, ==, path);
  g_assert_true(g_str_has_prefix(gtk_label_get_text(tab->label), "tracked.txt @ Working ↔ "));
  g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(tab->source)));
  g_assert_true(g_file_get_contents(tab->path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "one\nTWO\nthree\n");
  g_free(text);
  g_assert_cmpint(group_count(&app), ==, 1); /* no second group */

  stop_comparing(&app); /* the comparison closes, the file stays */
  run_for(50);
  assert_tabs("tracked.txt");
  g_assert_true(tab_nth(&app, 0) == work);

  compare_with_head(&app, path);
  run_until(compared, path);
  compare_with_head(&app, path); /* again: still one comparison */
  run_until(compare_done, NULL);
  run_for(50);
  assert_tabs("tracked.txt tracked.txt");
  quit_editor(tab_nth(&app, 1)); /* closes both sides */
  run_for(50);
  assert_tabs("tracked.txt");
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(work->buffer), FALSE);
  quit_editor(work);
  run_for(50);
  assert_tabs("");
  g_free(path);
}

/* A long file's comparison shows excerpts of both sides in its tab (the lines around its changes),
 * which take the keyboard; Show / Hide Unchanged Lines puts the sides back and the excerpts again,
 * and the tab closes with either shown. */
static void test_comparison_excerpts(void)
{
  char *path = file("long.txt");
  GString *text = g_string_new(NULL);
  Tab *tab;

  for (int n = 0; n < 200; n++)
    g_string_append_printf(text, "line %d\n", n);
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  if (!git((const char *[]){ "init", "-q", NULL }) || !git((const char *[]){ "add", "long.txt", NULL }) ||
      !git((const char *[]){ "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "one", NULL })) {
    g_test_skip("no git");
    g_string_free(text, TRUE);
    g_free(path);
    return;
  }
  g_string_replace(text, "line 100\n", "changed\n", 1);
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  app.project.repo_top = g_canonicalize_filename(app.project.root, NULL);
  g_set_str(&app.project.scm_top, app.project.repo_top);

  /* no scrolling animations: where the window is not drawn (Windows' hidden desktop) they never end, and GTK
   * warns of the one left when the window goes */
  g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
  compare_with_head(&app, path);
  run_until(compared, path);
  tab = comparison_of(path);
  run_until(loaded, tab);
  run_until(loaded, tab->compare.old_side);
  run_for(100);
  GtkPaned *frame = GTK_PANED(tab->frame);
  Tab *left = tab->compare.folded;
  g_assert_nonnull(left);
  g_assert_true(gtk_paned_get_start_child(frame) == left->page);
  g_assert_true(gtk_paned_get_end_child(frame) == left->compare.old_side->page);
  g_assert_cmpint(gtk_text_buffer_get_line_count(GTK_TEXT_BUFFER(left->buffer)), ==, 7 + 2); /* and the last line */
  focus_current_tab(&app);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(left->source)));

  toggle_unchanged_lines(&app); /* the sides */
  g_assert_null(tab->compare.folded);
  g_assert_true(gtk_paned_get_start_child(frame) == tab->page);
  g_assert_true(gtk_paned_get_end_child(frame) == tab->compare.old_side->page);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(tab->source)));
  toggle_unchanged_lines(&app); /* the excerpts again */
  g_assert_nonnull(tab->compare.folded);
  g_assert_true(gtk_paned_get_start_child(frame) == tab->compare.folded->page);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(tab->compare.folded->source)));
  editor_goto(tab, 20, 1); /* the side's cursor moves (Go to Line): the sides, to show it */
  g_assert_null(tab->compare.folded);
  toggle_unchanged_lines(&app);
  g_assert_nonnull(tab->compare.folded);
  findbar_show(tab, FALSE); /* over the side's text */
  g_assert_null(tab->compare.folded);
  run_for(50);
  g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(tab->source)));
  toggle_unchanged_lines(&app); /* from the find bar's entry: the focus goes to the excerpt too */
  g_assert_nonnull(tab->compare.folded);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(tab->compare.folded->source)));

  /* A focus left in a side taken out of the window kept it alive after the tab closed (GTK 4.22):
   * its file, written again, was loaded into a tab whose other side was gone. */
  gpointer sides[] = { tab->page, tab->compare.old_side->page };
  g_object_add_weak_pointer(G_OBJECT(sides[0]), &sides[0]);
  g_object_add_weak_pointer(G_OBJECT(sides[1]), &sides[1]);
  quit_editor(tab); /* both sides and the excerpts go */
  run_for(50);
  assert_tabs("");
  g_assert_null(sides[0]);
  g_assert_null(sides[1]);
  g_object_set(gtk_settings_get_default(), "gtk-enable-animations", TRUE, NULL);
  g_string_free(text, TRUE);
  g_free(path);
}

static gboolean has_height(gconstpointer widget);

static gboolean folded(gconstpointer tab)
{
  return ((const Tab *)tab)->compare.folded != NULL;
}

/* A comparison opened as the first tab shows its first change: its view had no size yet when it was scrolled,
 * and a short one was drawn from its last line on, nothing but blank below (the scrollbar said the top). added:
 * the lines the first change adds; with many the excerpt is longer than the view, and the row of the unchanged
 * lines above its first line shows too. */
static void comparison_first_tab(int added)
{
  char *name = g_strdup_printf("short-%d.txt", added), *path = file(name);
  GString *text = g_string_new(NULL), *change = g_string_new(NULL);

  for (int n = 0; n < 160; n++)
    g_string_append_printf(text, "line %d\n", n);
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  if (!git((const char *[]){ "init", "-q", NULL }) || !git((const char *[]){ "add", name, NULL }) ||
      !git((const char *[]){ "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "one", NULL })) {
    g_test_skip("no git");
    g_string_free(text, TRUE);
    g_string_free(change, TRUE);
    g_free(path);
    g_free(name);
    return;
  }
  for (int n = 0; n < added; n++)
    g_string_append_printf(change, "added %d\n", n);
  g_string_replace(text, "line 134\n", change->str, 1);
  g_string_replace(text, "line 156\n", "changed too\n", 1);
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  app.project.repo_top = g_canonicalize_filename(app.project.root, NULL);
  g_set_str(&app.project.scm_top, app.project.repo_top);
  assert_tabs(""); /* the first one */

  compare_with_head(&app, path);
  run_until(compared, path);
  Tab *tab = comparison_of(path);
  run_until(folded, tab);
  Tab *sides[] = { tab->compare.folded, tab->compare.folded->compare.old_side };
  run_until(has_height, sides[0]->source);
  run_for(400); /* long enough for a scroll that should not come */
  for (int i = 0; i < 2; i++) {
    GtkTextView *view = GTK_TEXT_VIEW(sides[i]->source);
    GdkRectangle visible;
    GtkTextIter at;
    gtk_text_view_get_visible_rect(view, &visible);
    gtk_text_view_get_line_at_y(view, &at, visible.y, NULL);
    g_test_message("side %d: line %d at the top, y %d, height %d, scrollbar %.0f", i, gtk_text_iter_get_line(&at),
                   visible.y, visible.height,
                   gtk_adjustment_get_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view))));
    g_assert_cmpint(visible.y, ==, 0); /* nothing is above, the unchanged lines' row neither */
  }
  quit_editor(tab);
  run_for(50);
  g_string_free(text, TRUE);
  g_string_free(change, TRUE);
  g_free(path);
  g_free(name);
}

static void test_comparison_first_tab(void)
{
  comparison_first_tab(3);
}

static void test_comparison_first_tab_long(void)
{
  comparison_first_tab(120);
}

/* The comparison of path with its working copy (compare_with_head) is open. */
static gboolean working_compared(gconstpointer path)
{
  Tab *tab = comparison_of(path);
  return tab && tab->compare.title && strstr(tab->compare.title, "Working");
}

static gboolean compared_kept(gconstpointer path)
{
  Tab *tab = comparison_of(path);
  return tab && !tab->temporary;
}

/* No comparison is waiting for the repository's answer (a fixed 300 ms was too short on a slow CI). */
static gboolean compare_idle(gconstpointer data G_GNUC_UNUSED)
{
  return !compare_busy();
}

/* A commit's file opened from Commits goes into the temporary tab (in italics) and the next one takes
 * its place; asked for kept (a double or middle click) it stays, also when the temporary request for
 * it is still on its way (a double click's first click). */
static void test_comparison_temporary(void)
{
  char *top = g_build_filename(app.project.root, "history", NULL), *old_scm = g_strdup(app.project.scm_top);
  char *a = g_build_filename(top, "a.txt", NULL), *b = g_build_filename(top, "b.txt", NULL);
  const char *const commit[] = { "-C", top, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qam", "c", NULL };
  Tab *tab;

  g_free(write_at(top, "a.txt", "one\n", -1, 0));
  g_free(write_at(top, "b.txt", "one\n", -1, 0));
  if (!git((const char *[]){ "-C", top, "init", "-q", NULL }) ||
      !git((const char *[]){ "-C", top, "add", ".", NULL }) || !git(commit)) {
    g_test_skip("no git");
    g_free(b);
    g_free(a);
    g_free(old_scm);
    g_free(top);
    return;
  }
  g_free(write_at(top, "a.txt", "two\n", -1, 0));
  g_free(write_at(top, "b.txt", "two\n", -1, 0));
  g_assert_true(git(commit));
  g_set_str(&app.project.scm_top, top);
  VcsKind old_kind = app.project.scm_kind;
  app.project.scm_kind = VCS_GIT;

  compare_revisions_temporary(&app, "HEAD^", "a.txt", "HEAD", "a.txt");
  run_until(compared, a);
  tab = comparison_of(a);
  g_assert_true(tab->temporary);
  g_assert_true(gtk_widget_has_css_class(GTK_WIDGET(tab->label), "temporary"));
  compare_revisions_temporary(&app, "HEAD^", "b.txt", "HEAD", "b.txt"); /* takes its place */
  run_until(compared, b);
  assert_tabs("b.txt*"); /* "*": temporary */
  g_assert_true(comparison_of(b)->temporary);

  compare_revisions_temporary(&app, "HEAD^", "a.txt", "HEAD", "a.txt"); /* a double click */
  compare_revisions(&app, "HEAD^", "a.txt", "HEAD", "a.txt");
  run_until(compared_kept, a);
  run_until(compare_idle, NULL); /* both answers came */
  assert_tabs("a.txt");
  g_assert_false(comparison_of(a)->temporary);
  compare_revisions_temporary(&app, "HEAD^", "b.txt", "HEAD", "b.txt"); /* next to the kept one */
  run_until(compared, b);
  assert_tabs("a.txt b.txt*");
  g_assert_true(comparison_of(b)->temporary);
  g_assert_false(comparison_of(a)->temporary);

  /* a click on a kept one's row again (or a double click's second activation) shows the kept tab */
  compare_revisions_temporary(&app, "HEAD^", "a.txt", "HEAD", "a.txt");
  run_until(compare_idle, NULL);
  assert_tabs("a.txt b.txt*");
  g_assert_false(comparison_of(a)->temporary);
  compare_revisions(&app, "HEAD^", "a.txt", "HEAD", "a.txt"); /* kept asked, then temporary: the kept one */
  compare_revisions_temporary(&app, "HEAD^", "a.txt", "HEAD", "a.txt");
  run_until(compare_idle, NULL);
  assert_tabs("b.txt* a.txt");
  g_assert_false(comparison_of(a)->temporary);

  /* a changed file (Changes: compare with HEAD) takes the temporary tab's place too */
  g_free(write_at(top, "b.txt", "three\n", -1, 0));
  compare_next_temporary();
  compare_with_head(&app, b);
  run_until(working_compared, b);
  assert_tabs("b.txt* a.txt");
  g_assert_true(comparison_of(b)->temporary);

  close_everything();
  app.project.scm_kind = old_kind;
  g_set_str(&app.project.scm_top, old_scm);
  g_free(b);
  g_free(a);
  g_free(old_scm);
  g_free(top);
}

/* A folder not trusted: what was not run shows in the bar above the editors, each once; Not Now hides
 * it for the project; "Trust all folders" trusts every folder without asking; Trust Folder adds it to
 * the list. */
static GtkWidget *button_labeled(GtkWidget *root, const char *text);

static void test_trust_bar(void)
{
  GtkWidget *bar = find_widget(GTK_WIDGET(app.window), GTK_TYPE_BOX, NULL, "tcode-trust");
  GtkWidget *label = find_widget(bar, GTK_TYPE_LABEL, NULL, NULL);

  trust_reset(&app);
  g_assert_false(gtk_widget_get_visible(bar));
  g_assert_false(trust_folder(&app));
  g_assert_false(trust_project(&app, "its TypeScript"));
  g_assert_false(trust_project(&app, "its TypeScript"));
  g_assert_false(trust_project(&app, "its test listing"));
  g_assert_true(gtk_widget_get_visible(bar));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==,
                  "t-code did not run this folder's own programs (its TypeScript, its test listing). Trust it "
                  "only if you trust its authors.");

  g_signal_emit_by_name(button_labeled(bar, "Not Now"), "clicked");
  g_assert_false(gtk_widget_get_visible(bar));
  g_assert_false(trust_project(&app, "its Python environment")); /* not asked again for this project */
  g_assert_false(gtk_widget_get_visible(bar));

  app.settings.trust_all = TRUE;
  g_assert_true(trust_folder(&app));
  g_assert_true(trust_project(&app, "its Python environment"));
  g_assert_false(trust_has(app.project.root)); /* the list is untouched */
  app.settings.trust_all = FALSE;

  trust_reset(&app);
  g_assert_false(trust_project(&app, "its Python environment"));
  g_signal_emit_by_name(button_labeled(bar, "Trust Folder"), "clicked");
  g_assert_false(gtk_widget_get_visible(bar));
  g_assert_true(trust_has(app.project.root));
  g_assert_true(trust_project(&app, "its Python environment"));
  char *list = g_build_filename(g_get_user_config_dir(), "t-code", "trusted", NULL);
  g_assert_cmpint(g_unlink(list), ==, 0); /* the other tests run in a folder not trusted */
  g_free(list);
  run_for(100);
}

static gboolean second_line_marked(gconstpointer tab)
{
  PalColor color;
  return diff_gutter_mark((Tab *)tab, 1, &color);
}

/* A file in a Mercurial repository: its gutter marks what changed since the last commit (hg cat), and
 * Compare with HEAD shows that version next to it, named by its short hash. */
static void test_hg_comparison(void)
{
  char *hg = g_find_program_in_path("hg");
  char *dir = g_build_filename(app.project.root, "hg-project", NULL), *path = g_build_filename(dir, "h.txt", NULL);
  int status = 0;

  if (!hg) {
    g_test_skip("no hg");
    g_free(path);
    g_free(dir);
    return;
  }
  g_mkdir_with_parents(dir, 0755);
  g_assert_true(g_file_set_contents(path, "one\ntwo\n", -1, NULL));
  const char *init[] = { hg, "init", NULL }, *commit[] = { hg, "commit", "-A", "-m", "one", "-u", "t", NULL };
  g_assert_true(g_spawn_sync(dir, (char **)init, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL,
                             NULL, NULL, NULL, &status, NULL));
  g_assert_true(g_spawn_sync(dir, (char **)commit, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL,
                             NULL, NULL, NULL, &status, NULL));
  g_assert_true(g_spawn_check_wait_status(status, NULL));
  g_assert_true(g_file_set_contents(path, "one\nTWO\n", -1, NULL));

  open_file(&app, path);
  Tab *tab = tab_nth(&app, 0);
  run_until(second_line_marked, tab);
  g_assert_true(second_line_marked(tab));

  compare_with_head(&app, path);
  run_until(compared, path);
  Tab *old = old_version_of(path);
  g_assert_nonnull(old);
  char *text = NULL;
  g_assert_true(g_file_get_contents(old->path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "one\ntwo\n");
  const char *label = gtk_label_get_text(comparison_of(path)->label);
  g_assert_true(g_str_has_prefix(label, "h.txt @ Working ↔ "));
  g_assert_cmpuint(strlen(label + strlen("h.txt @ Working ↔ ")), ==, 12);
  quit_editor(comparison_of(path));
  quit_editor(tab_nth(&app, 0));
  run_for(50);
  assert_tabs("");
  g_free(text);
  g_free(hg);
  g_free(path);
  g_free(dir);
}

/* Clicking changed files one after the other in Source Control: each one opens with its old version
 * in its tab, every time. */
static void test_comparisons_in_a_row(void)
{
  const char *names[] = { "r1.txt", "r2.txt", "r3.txt", "r4.txt", "r5.txt", "r6.txt" };
  char *paths[G_N_ELEMENTS(names)];

  for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
    paths[i] = file(names[i]);
    if (!git((const char *[]){ "add", names[i], NULL })) {
      g_test_skip("no git");
      return;
    }
  }
  if (!git((const char *[]){ "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "rows", NULL })) {
    g_test_skip("no git");
    return;
  }
  g_set_str(&app.project.repo_top, NULL);
  app.project.repo_top = g_canonicalize_filename(app.project.root, NULL);
  g_set_str(&app.project.scm_top, app.project.repo_top);
  for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
    g_assert_true(g_file_set_contents(paths[i], "one\nchanged\n", -1, NULL));

  for (int round = 0; round < 2; round++)
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
      compare_with_head(&app, paths[i]);
      run_until(compared, paths[i]);
      if (!old_version_of(paths[i])) {
        char *now = tabs();
        g_test_message("round %d, %s: tabs %s", round, names[i], now);
        g_free(now);
      }
      g_assert_nonnull(old_version_of(paths[i]));
    }
  close_everything();
  for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
    g_free(paths[i]);
}

static gboolean in_conflict(gconstpointer tab)
{
  return editor_in_conflict((Tab *)tab);
}

static gboolean saved(gconstpointer tab)
{
  return !((const Tab *)tab)->modified;
}

/* A file changed on disk under unsaved changes is not written over by a save: the bar asks, and
 * Overwrite writes the editor's text; Reload takes the file's. */
static void test_save_conflict(void)
{
  char *path = g_build_filename(app.project.root, "conflict.txt", NULL), *text = NULL;
  Tab *tab;

  g_assert_true(g_file_set_contents(path, "mine\n", -1, NULL));
  open_file(&app, path);
  tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  g_usleep(10 * 1000);                                                     /* another mtime */
  g_assert_true(g_file_set_contents(path, "theirs\n", -1, NULL));          /* another program */
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "x", -1); /* unsaved */
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS))
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
  save_editor(tab);
  run_until(in_conflict, tab);
  g_assert_true(editor_in_conflict(tab));
  char *asks = g_strdup_printf(_("%s changed on disk. Your changes are not saved."), "conflict.txt");
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_widget_get_first_child(tab->view->conflict))), ==, asks);
  g_free(asks);
  i18n_load_file(NULL);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "theirs\n"); /* not written over */
  g_free(text);
  g_assert_true(tab->modified);

  tab->view->overwrite = TRUE; /* the bar's Overwrite */
  save_editor(tab);
  run_until(saved, tab);
  g_assert_false(editor_in_conflict(tab));
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "xmine\n");
  g_free(text);

  /* Changed on disk again while unsaved: the bar shows before any save; Reload takes the disk's. */
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "y", -1);
  g_usleep(10 * 1000);
  g_assert_true(g_file_set_contents(path, "again\n", -1, NULL));
  run_until(in_conflict, tab);
  g_assert_true(editor_in_conflict(tab));
  editor_reload(tab);
  run_until(loaded, tab);
  g_assert_false(editor_in_conflict(tab));
  g_assert_false(tab->modified);
  close_everything();
  g_free(path);
}

/* A file of LARGE_FILE_LINES opens as a large one: no minimap, "Large File" in the status bar while it is
 * the current editor; a small one keeps its minimap and hides the label. */
static void test_large_file(void)
{
  char *big = g_build_filename(app.project.root, "large.c", NULL),
       *small = g_build_filename(app.project.root, "small.c", NULL);
  GString *text = g_string_new(NULL);
  gboolean minimap = app.settings.minimap;
  Tab *tab, *other;

  app.settings.minimap = TRUE;
  for (int i = 0; i < LARGE_FILE_LINES; i++)
    g_string_append(text, "int x;\n");
  g_assert_true(g_file_set_contents(big, text->str, -1, NULL));
  g_assert_true(g_file_set_contents(small, "int y;\n", -1, NULL));
  open_file(&app, big);
  tab = find_tab(&app, TAB_EDITOR, big);
  run_until(loaded, tab);
  g_assert_true(tab->view->large);
  g_assert_false(gtk_widget_get_visible(tab->view->map));
  g_assert_true(gtk_widget_get_visible(GTK_WIDGET(app.status.large)));

  open_file(&app, small);
  other = find_tab(&app, TAB_EDITOR, small);
  run_until(loaded, other);
  g_assert_false(other->view->large);
  g_assert_true(gtk_widget_get_visible(other->view->map));
  g_assert_false(gtk_widget_get_visible(GTK_WIDGET(app.status.large)));

  app.settings.minimap = minimap;
  close_everything();
  g_string_free(text, TRUE);
  g_free(small);
  g_free(big);
}

/* Saving writes the file back as it came: its line ends, encoding and byte order mark, the edit
 * included. */
static void test_save_keeps_format(void)
{
  static const struct {
    const char *name, *before;
    gssize before_len;
    const char *after;
    gssize after_len;
  } cases[] = {
    { "crlf.txt", "one\r\ntwo\r\n", -1, "one\r\ntwo\r\nx", -1 },
    { "mixed.txt", "one\r\ntwo\nthree\r\n", -1, "one\r\ntwo\nthree\r\nx", -1 },
    { "latin1.txt", "caf\xe9\n", -1, "caf\xe9\nx", -1 },
    { "bom.txt", "\xef\xbb\xbfhi\n", -1, "\xef\xbb\xbfhi\nx", -1 },
    { "utf16le.txt", "\xff\xfeh\0i\0\n\0", 8, "\xff\xfeh\0i\0\n\0x\0", 10 },
    { "utf16be.txt", "\xfe\xff\0h\0i\0\n", 8, "\xfe\xff\0h\0i\0\n\0x", 10 },
  };

  for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
    char *path = g_build_filename(app.project.root, cases[i].name, NULL), *text = NULL;
    gsize length = 0, want = cases[i].after_len < 0 ? strlen(cases[i].after) : (gsize)cases[i].after_len;
    GtkTextIter end;
    Tab *tab;

    g_assert_true(g_file_set_contents(path, cases[i].before, cases[i].before_len, NULL));
    open_file(&app, path);
    tab = find_tab(&app, TAB_EDITOR, path);
    run_until(loaded, tab);
    g_assert_false(tab->view->lossy);
    gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(tab->buffer), &end);
    gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &end, "x", -1);
    save_editor(tab);
    run_until(saved, tab);
    g_assert_true(g_file_get_contents(path, &text, &length, NULL));
    g_assert_cmpmem(text, length, cases[i].after, want);
    g_free(text);
    close_everything();
    g_free(path);
  }
}

/* Closes the message boxes show_error() opened (GtkAlertDialog shows a GtkMessageDialog). */
static void close_alerts(void)
{
  GType type = g_type_from_name("GtkMessageDialog");
  GListModel *toplevels = gtk_window_get_toplevels();

  for (guint i = g_list_model_get_n_items(toplevels); i-- > 0;) {
    GtkWindow *window = g_list_model_get_item(toplevels, i);
    if (type && G_TYPE_CHECK_INSTANCE_TYPE(window, type))
      gtk_window_destroy(window);
    g_object_unref(window);
  }
  run_for(50);
}

/* A file that is not text opens read-only and is never written: its bytes stay. */
static void test_save_binary_refused(void)
{
  static const char bytes[] = "\x7f"
                              "ELF\x02\0\0\xe9\n";
  char *path = g_build_filename(app.project.root, "program.bin", NULL), *text = NULL;
  gsize length = 0;
  Tab *tab;

  g_assert_true(g_file_set_contents(path, bytes, sizeof bytes - 1, NULL));
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*program.bin is open read-only*");
  open_file(&app, path);
  tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  g_test_assert_expected_messages();
  g_assert_true(tab->view->lossy);
  g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(tab->source)));
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "x", -1); /* as a plugin's edit could */
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*Could not save program.bin*");
  save_editor(tab);
  run_for(100);
  g_test_assert_expected_messages();
  g_assert_true(g_file_get_contents(path, &text, &length, NULL));
  g_assert_cmpmem(text, length, bytes, sizeof bytes - 1);
  g_free(text);
  tab->view->save_failed = FALSE;
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), FALSE);
  close_everything();
  close_alerts(); /* the two message boxes: left open, one would keep the focus from the window */
  g_free(path);
}

/* An edit is journaled for crash recovery; saving it (or undoing it back to the saved text)
 * deletes the journal, so it is not offered again the next time the file opens. */
static void test_recovery_journal(void)
{
  char *path = g_build_filename(app.project.root, "journaled.txt", NULL);
  char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA1, path, -1);
  char *journal = g_build_filename(g_get_user_cache_dir(), "t-code", "recovery", hash, NULL);
  Tab *tab;

  g_assert_true(g_file_set_contents(path, "saved\n", -1, NULL));
  open_file(&app, path);
  tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "x", -1);
  recovery_save_snapshot(tab); /* what the timer does a moment after the edit */
  g_assert_true(g_file_test(journal, G_FILE_TEST_EXISTS));
  save_editor(tab);
  run_until(saved, tab);
  g_assert_false(g_file_test(journal, G_FILE_TEST_EXISTS));

  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "y", -1);
  recovery_save_snapshot(tab);
  g_assert_true(g_file_test(journal, G_FILE_TEST_EXISTS));
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), FALSE); /* back to the saved text */
  g_assert_false(g_file_test(journal, G_FILE_TEST_EXISTS));
  close_everything();
  g_free(journal);
  g_free(hash);
  g_free(path);
}

static gboolean shows_changed(gconstpointer data)
{
  const Tab *tab = data;
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  char *text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  gboolean same = strcmp(text, "changed\n") == 0;
  g_free(text);
  return same;
}

/* A file renamed or moved in the Files panel: its open tab goes along, with its unsaved text, undo history,
 * breakpoint and recovery journal, and saving writes the new file only. */
static void test_file_moved(void)
{
  char *dir = g_build_filename(app.project.root, "moving", NULL),
       *dir2 = g_build_filename(app.project.root, "moved", NULL);
  char *path = g_build_filename(dir, "old.c", NULL), *next = g_build_filename(dir, "new.py", NULL);
  char *last = g_build_filename(dir2, "new.py", NULL), *text = NULL, *dest = NULL;

  g_mkdir_with_parents(dir, 0755);
  g_assert_true(g_file_set_contents(path, "int a;\nint b;\n", -1, NULL));
  open_file(&app, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  editor_goto(tab, 2, 1);
  breakpoint_toggle(tab, 2);
  g_assert_nonnull(breakpoints_in(&app, path));
  gtk_text_buffer_insert_at_cursor(buffer, "x", -1);
  recovery_save_snapshot(tab);

  g_assert_true(files_rename(path, "new.py", &dest, NULL));
  editors_moved(&app, path, dest);
  g_assert_cmpstr(tab->path, ==, next);
  g_assert_cmpstr(gtk_label_get_text(tab->label), ==, "● new.py");
  g_assert_cmpstr(gtk_source_language_get_id(gtk_source_buffer_get_language(tab->buffer)), ==, "python3");
  g_assert_null(breakpoints_in(&app, path));
  g_assert_cmpuint(breakpoints_in(&app, next)->len, ==, 1);
  g_assert_true(tab->modified);
  g_assert_true(gtk_text_buffer_get_can_undo(buffer));
  g_free(dest);

  /* the folder around it, while a save of the file is on its way */
  save_editor(tab);
  g_assert_true(tab->view->saving);
  gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  while (g_rename(dir, dir2) != 0) { /* Windows moves no folder while a file in it is being written */
    g_assert_cmpint(g_get_monotonic_time(), <, until);
    g_main_context_iteration(NULL, FALSE); /* the save goes on in the main loop */
  }
  editors_moved(&app, dir, dir2);
  g_assert_cmpstr(tab->path, ==, last);
  run_until(saved, tab);
  g_assert_false(editor_in_conflict(tab));
  g_assert_true(g_file_get_contents(last, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "int a;\nxint b;\n");
  g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(next, G_FILE_TEST_EXISTS));
  g_free(text);

  /* the watch followed: a change on disk is loaded */
  g_usleep(20000);
  g_assert_true(g_file_set_contents(last, "changed\n", -1, NULL));
  run_until(shows_changed, tab);

  /* moved while it is still being read */
  close_everything();
  open_file(&app, last);
  tab = find_tab(&app, TAB_EDITOR, last);
  g_assert_true(tab->view->loading);
  g_assert_cmpint(g_rename(dir2, dir), ==, 0);
  editors_moved(&app, dir2, dir);
  run_until(loaded, tab);
  g_assert_true(shows_changed(tab));
  breakpoint_remove(&app, next, 2);
  close_everything();
  g_free(last);
  g_free(next);
  g_free(path);
  g_free(dir2);
  g_free(dir);
}

static gboolean says_deleted(gconstpointer data)
{
  return strstr(gtk_label_get_text(((const Tab *)data)->label), "(deleted)") != NULL;
}

static gboolean says_nothing(gconstpointer data)
{
  return !says_deleted(data);
}

/* A file deleted under its open tab: the tab says so, autosave does not make it again, Ctrl+S does; one that
 * comes back (git checkout) is loaded. */
static void test_file_deleted(void)
{
  char *path = g_build_filename(app.project.root, "gone.txt", NULL), *text = NULL;
  gboolean autosave = app.settings.autosave;
  int autosave_ms = app.settings.autosave_ms;

  app.settings.autosave = TRUE;
  app.settings.autosave_ms = 50;
  g_assert_true(g_file_set_contents(path, "here\n", -1, NULL));
  open_file(&app, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  g_unlink(path);
  run_until(says_deleted, tab);
  g_assert_true(g_file_set_contents(path, "changed\n", -1, NULL));
  run_until(shows_changed, tab);
  run_until(loaded, tab);
  run_until(says_nothing, tab);

  g_unlink(path);
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "x", -1);
  run_for(400); /* autosave's time, before or after the watch told */
  g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
  g_assert_true(tab->modified);
  g_assert_true(says_deleted(tab));
  save_editor(tab);
  run_until(saved, tab);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_nonnull(strchr(text, 'x'));
  g_assert_true(says_nothing(tab));
  g_free(text);
  app.settings.autosave = autosave;
  app.settings.autosave_ms = autosave_ms;
  close_everything();
  g_free(path);
}

static const char *moved_to;

static gboolean at_moved_to(gconstpointer tab)
{
  return strcmp(((const Tab *)tab)->path, moved_to) == 0;
}

/* Moved by another program: the tab follows, also with a folder far above it; a new file is not mistaken for it. */
static void test_file_moved_outside(void)
{
  char *top = g_build_filename(app.project.root, "out", NULL), *top2 = g_build_filename(app.project.root, "out2", NULL);
  char *deep = g_build_filename(top, "a", "b", NULL), *path = g_build_filename(deep, "one.c", NULL);
  char *next = g_build_filename(top, "two.c", NULL), *last = g_build_filename(top2, "two.c", NULL);
  char *path2 = g_build_filename(deep, "stay.c", NULL), *last2 = g_build_filename(top2, "a", "b", "stay.c", NULL);
  char *text = NULL;
  gboolean autosave = app.settings.autosave;

  app.settings.autosave = FALSE;
  g_mkdir_with_parents(deep, 0755);
  g_assert_true(g_file_set_contents(path, "int a;\n", -1, NULL));
  g_assert_true(g_file_set_contents(path2, "int s;\n", -1, NULL));
  open_file(&app, path2);
  Tab *stay = find_tab(&app, TAB_EDITOR, path2);
  run_until(loaded, stay);
  open_file(&app, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "x", -1);

  g_assert_cmpint(g_rename(path, next), ==, 0);
  moved_to = next;
  run_until(at_moved_to, tab);
  g_assert_true(tab->modified);
  g_assert_false(tab->view->deleted);
  g_assert_true(gtk_text_buffer_get_can_undo(GTK_TEXT_BUFFER(tab->buffer)));

  g_assert_cmpint(g_rename(top, top2), ==, 0); /* "stay.c" is two folders below: its own watch says nothing */
  moved_to = last;
  run_until(at_moved_to, tab);
  moved_to = last2;
  run_until(at_moved_to, stay);
  save_editor(tab);
  run_until(saved, tab);
  g_assert_true(g_file_get_contents(last, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "xint a;\n");
  g_assert_false(g_file_test(top, G_FILE_TEST_EXISTS));

  /* deleted, and another file made at once: not a move, even with the same inode */
  g_unlink(last);
  g_free(next);
  next = g_build_filename(top2, "new.c", NULL);
  g_assert_true(g_file_set_contents(next, "new\n", -1, NULL));
  run_until(says_deleted, tab);
  run_for(400);
  g_assert_cmpstr(tab->path, ==, last);
  g_assert_true(says_deleted(tab));

  app.settings.autosave = autosave;
  close_everything();
  g_free(text);
  g_free(last2);
  g_free(path2);
  g_free(last);
  g_free(next);
  g_free(path);
  g_free(deep);
  g_free(top2);
  g_free(top);
}

#ifdef G_OS_UNIX
/* A file opened through a symlink: a change of the file it leads to is loaded, and its own name finds the
 * same tab. */
static void test_file_symlink(void)
{
  char *path = g_build_filename(app.project.root, "target.txt", NULL);
  char *dir = g_build_filename(app.project.root, "links", NULL), *link = g_build_filename(dir, "link.txt", NULL);

  g_mkdir_with_parents(dir, 0755);
  g_assert_true(g_file_set_contents(path, "first\n", -1, NULL));
  g_assert_cmpint(symlink(path, link), ==, 0);
  open_file(&app, link);
  Tab *tab = find_tab(&app, TAB_EDITOR, link);
  run_until(loaded, tab);
  int n = tab_count(&app);
  open_file(&app, path);
  g_assert_cmpint(tab_count(&app), ==, n);
  g_assert_true(editor_of_file(&app, path) == tab);
  g_usleep(20000);
  g_assert_true(g_file_set_contents(path, "changed\n", -1, NULL));
  run_until(shows_changed, tab);
  close_everything();
  g_unlink(link);
  g_free(link);
  g_free(dir);
  g_free(path);
}
#endif

static gboolean session_has(gconstpointer text)
{
  char *path = g_build_filename(g_get_user_config_dir(), "t-code", "session.ini", NULL), *now = NULL;
  gboolean has = g_file_get_contents(path, &now, NULL, NULL) && strstr(now, text);

  g_free(now);
  g_free(path);
  return has;
}

/* A tab is in session.ini soon after it opens, without t-code quitting. A line that does not parse costs that
 * line only, and the damaged file is kept. */
static void test_session_survives(void)
{
  char *path = g_build_filename(app.project.root, "kept-tab.txt", NULL);
  char *session = g_build_filename(g_get_user_config_dir(), "t-code", "session.ini", NULL), *text = NULL;
  char *bad = g_strconcat(session, ".bad", NULL);

  g_assert_true(g_file_set_contents(path, "a\n", -1, NULL));
  open_file(&app, path);
  run_until(loaded, find_tab(&app, TAB_EDITOR, path));
  run_until(session_has, "kept-tab.txt");
  close_everything();

  session_save(&app);
  g_assert_true(g_file_get_contents(session, &text, NULL, NULL));
  char *damaged = g_strconcat("[project other]\ntabs=/elsewhere.c;\nhalf a li\n\n", text, NULL);
  g_assert_true(g_file_set_contents(session, damaged, -1, NULL));
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*session.ini does not parse*");
  session_save(&app);
  g_test_assert_expected_messages();
  g_assert_true(session_has("tabs=/elsewhere.c;"));
  g_assert_true(session_has(app.project.root));
  g_assert_false(session_has("half a li"));
  g_assert_true(g_file_test(bad, G_FILE_TEST_EXISTS));
  g_unlink(bad);
  g_assert_true(g_file_set_contents(session, text, -1, NULL));
  g_free(damaged);
  g_free(text);
  g_free(bad);
  g_free(session);
  g_free(path);
}

static gboolean narrower_than(gconstpointer width)
{
  return gtk_widget_get_width(GTK_WIDGET(app.window)) < GPOINTER_TO_INT(width);
}

/* The window's saved size is all of it, its border too: it opens as big as it was, not smaller at each start. */
static void test_session_window_size(void)
{
  char *session = g_build_filename(g_get_user_config_dir(), "t-code", "session.ini", NULL);
  GtkCssProvider *css = gtk_css_provider_new();
  GKeyFile *kf = g_key_file_new();
  int width, height;

  gtk_window_get_default_size(app.window, &width, &height);
  g_assert_cmpint(width, >, 0);
  gtk_css_provider_load_from_string(css, "window { border: 5px solid red; }");
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), 1000);
  run_until(narrower_than, GINT_TO_POINTER(width));
  session_save(&app);
  g_assert_true(g_key_file_load_from_file(kf, session, G_KEY_FILE_NONE, NULL));
  g_assert_cmpint(g_key_file_get_integer(kf, "window", "width", NULL), ==, width);
  g_assert_cmpint(g_key_file_get_integer(kf, "window", "height", NULL), ==, height);
  gtk_style_context_remove_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css));
  g_object_unref(css);
  g_key_file_unref(kf);
  g_free(session);
}

static int runs; /* how often unless_unsaved() went on */

static void went_on(App *t G_GNUC_UNUSED, const char *arg)
{
  g_assert_cmpstr(arg, ==, "arg");
  runs++;
}

static gboolean has_run(gconstpointer data G_GNUC_UNUSED)
{
  return runs > 0;
}

/* The question's box, or NULL (GtkAlertDialog shows a GtkMessageDialog). */
static GtkWidget *alert(void)
{
  GType type = g_type_from_name("GtkMessageDialog");
  GListModel *toplevels = gtk_window_get_toplevels();
  GtkWidget *found = NULL;

  for (guint i = 0; type && !found && i < g_list_model_get_n_items(toplevels); i++) {
    GtkWidget *window = g_list_model_get_item(toplevels, i);
    if (G_TYPE_CHECK_INSTANCE_TYPE(window, type) && gtk_widget_get_visible(window))
      found = window;
    g_object_unref(window);
  }
  return found;
}

static gboolean asks(gconstpointer data G_GNUC_UNUSED)
{
  return alert() != NULL;
}

/* Closing with unsaved changes: autosave saves them without a question; without it, or with a file changed on
 * disk too, the question has a Save, and its Don't Save leaves the file. */
static void test_close_saves(void)
{
  char *path = g_build_filename(app.project.root, "closing.txt", NULL), *text = NULL;
  gboolean autosave = app.settings.autosave;

  g_assert_true(g_file_set_contents(path, "a\n", -1, NULL));
  open_file(&app, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  run_until(loaded, tab);

  app.settings.autosave = TRUE;
  gtk_text_buffer_insert_at_cursor(buffer, "1", -1);
  runs = 0;
  unless_unsaved(&app, "Close?", went_on, "arg");
  unless_unsaved(&app, "Close?", went_on, "arg"); /* pressed twice */
  run_until(has_run, NULL);
  g_assert_null(alert());
  run_for(50);
  g_assert_cmpint(runs, ==, 1);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "1a\n");
  g_clear_pointer(&text, g_free);

  app.settings.autosave = FALSE;
  for (int i = 0; i < 2; i++) {
    gtk_text_buffer_insert_at_cursor(buffer, "2", -1);
    runs = 0;
    unless_unsaved(&app, "Close?", went_on, "arg");
    run_until(asks, NULL);
    g_assert_cmpint(runs, ==, 0);
    g_signal_emit_by_name(alert(), "response", i == 0 ? 2 : 1); /* Save, then Don't Save */
    run_until(has_run, NULL);
    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    g_assert_cmpstr(text, ==, "12a\n");
    g_clear_pointer(&text, g_free);
  }
  gtk_text_buffer_set_modified(buffer, FALSE);

  app.settings.autosave = TRUE;
  gtk_text_buffer_insert_at_cursor(buffer, "3", -1);
  g_usleep(20000);
  g_assert_true(g_file_set_contents(path, "theirs\n", -1, NULL));
  runs = 0;
  unless_unsaved(&app, "Close?", went_on, "arg");
  run_until(asks, NULL);
  g_assert_true(editor_in_conflict(tab));
  g_signal_emit_by_name(alert(), "response", 0);
  run_for(50);
  g_assert_cmpint(runs, ==, 0);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "theirs\n");
  g_free(text);
  gtk_text_buffer_set_modified(buffer, FALSE);
  app.settings.autosave = autosave;
  close_everything();
  g_free(path);
}

static gboolean shell_ready(gconstpointer data G_GNUC_UNUSED)
{
  char *text = vte_terminal_get_text_format(app.shell.term, VTE_FORMAT_TEXT);
  gboolean ready = text && *g_strstrip(text);

  g_free(text);
  return ready;
}

static gboolean shell_runs(gconstpointer name)
{
  char *running = shells_running(&app);
  gboolean same = g_strcmp0(running, name) == 0;

  g_free(running);
  return same;
}

/* A program running in a terminal: leaving asks first; Cancel leaves it running, the button goes on. */
static void test_running_asks(void)
{
#ifdef G_OS_WIN32 /* no sleep there */
  const char *command = "ping -n 300 127.0.0.1", *name = "PING";
#else
  const char *command = "sleep 300", *name = "sleep";
#endif

  run_until(shell_ready, NULL);
  run_until(shell_runs, NULL);
  runs = 0;
  before_leaving(&app, "Close?", "Close", went_on, "arg"); /* at the prompt: no question */
  g_assert_cmpint(runs, ==, 1);

  run_in_shell(&app, command);
  run_until(shell_runs, name);
  runs = 0;
  before_leaving(&app, "Close?", "Close", went_on, "arg");
  run_until(asks, NULL);
  g_signal_emit_by_name(alert(), "response", 0);
  run_for(50);
  g_assert_cmpint(runs, ==, 0);
  g_assert_true(shell_runs(name));
  before_leaving(&app, "Close?", "Close", went_on, "arg");
  run_until(asks, NULL);
  g_signal_emit_by_name(alert(), "response", 1);
  run_until(has_run, NULL);
  shell_type(app.shell.term, "\x03", 1);
  run_until(shell_runs, NULL);
}

/* While the bar offers the last session's journal, new edits do not write over it: Restore still
 * brings back what was there before the crash. */
static void test_recovery_bar_keeps_journal(void)
{
  char *path = g_build_filename(app.project.root, "crashed.txt", NULL);
  char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA1, path, -1);
  char *dir = g_build_filename(g_get_user_cache_dir(), "t-code", "recovery", NULL);
  char *journal = g_build_filename(dir, hash, NULL), *text = NULL;
  char *content = g_strdup_printf("TCODE_RECOVERY_V1 %" G_GINT64_FORMAT " %s\nbefore the crash\n",
                                  g_get_real_time() / G_USEC_PER_SEC + 60, path);
  Tab *tab;

  g_assert_true(g_file_set_contents(path, "saved\n", -1, NULL));
  g_mkdir_with_parents(dir, 0700);
  g_assert_true(g_file_set_contents(journal, content, -1, NULL));
  open_file(&app, path);
  tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  g_assert_nonnull(tab->view->recovery_bar);
  g_assert_true(gtk_widget_get_visible(tab->view->recovery_bar));

  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "x", -1);
  recovery_save_snapshot(tab); /* what the timer does a moment after the edit */
  g_assert_true(g_file_get_contents(journal, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, content);
  g_free(text);

  GtkWidget *restore = gtk_widget_get_next_sibling(gtk_widget_get_first_child(tab->view->recovery_bar));
  g_signal_emit_by_name(restore, "clicked");
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  g_assert_cmpstr(text, ==, "before the crash\n");
  g_free(text);
  g_assert_false(gtk_widget_get_visible(tab->view->recovery_bar));
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), FALSE); /* not saved: the journal goes */
  close_everything();
  g_unlink(journal);
  g_free(content);
  g_free(journal);
  g_free(dir);
  g_free(hash);
  g_free(path);
}

static gboolean has_tab(gconstpointer path)
{
  return find_tab(&app, TAB_EDITOR, path) != NULL;
}

/* A request read while the window closes is dropped: its groups and panels may be gone. */
static void test_socket_while_closing(void)
{
  char *path = file("late.txt"), *request = g_strdup_printf("open %s\n", path);
  GSocketClient *client = g_socket_client_new();
  GSocketAddress *address = g_unix_socket_address_new(app.paths.socket);
  GSocketConnection *conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);

  g_assert_nonnull(conn);
  app.closing = TRUE;
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), request, strlen(request),
                                          NULL, NULL, NULL));
  run_for(200);
  app.closing = FALSE;
  g_assert_false(has_tab(path));
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  g_object_unref(address);
  g_object_unref(client);
  g_free(request);
  g_free(path);
}

/* What a request without an answer changes, for run_until(). */
static gboolean build_label_is(gconstpointer text)
{
  return strcmp(gtk_label_get_text(app.status.build), text) == 0;
}

/* An editor's whole text (free it). */
static char *text_of(Tab *tab)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, FALSE);
}

static gboolean current_text_is(gconstpointer want)
{
  char *text = text_of(current_tab(&app));
  gboolean is = strcmp(text, want) == 0;

  g_free(text);
  return is;
}

static gboolean current_text_has(gconstpointer part)
{
  char *text = text_of(current_tab(&app));
  gboolean has = strstr(text, part) != NULL;

  g_free(text);
  return has;
}

static gboolean current_saved(gconstpointer data G_GNUC_UNUSED)
{
  return !current_tab(&app)->modified && !current_tab(&app)->view->saving;
}

/* Requests on the control socket may end with NUL bytes instead of line breaks: a path may hold a
 * line break. */
static void test_socket_requests(void)
{
#ifdef G_OS_WIN32 /* a Windows name holds no line break: the NULs still end each request */
  char *odd = g_build_filename(app.project.root, "two lines.txt", NULL);
#else
  char *odd = g_build_filename(app.project.root, "two\nlines.txt", NULL);
#endif
  char *plain = file("plain.txt");
  char *request = g_strdup_printf("open %s%copen %s", plain, '\0', odd);
  GSocketClient *client = g_socket_client_new();
  GSocketAddress *address = g_unix_socket_address_new(app.paths.socket);
  GSocketConnection *conn;

  g_assert_true(g_file_set_contents(odd, "x\n", -1, NULL));
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_nonnull(conn);
  /* "open <plain>\0open <odd>\0": the string's own NUL ends the second one */
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), request,
                                          strlen(plain) + strlen(odd) + 12, NULL, NULL, NULL));
  run_until(has_tab, odd);
  g_assert_true(has_tab(plain));
  g_assert_true(has_tab(odd));
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);

  char *lined = file("lined.txt"), *line = g_strdup_printf("open %s\n", lined); /* tools/headless.sh's way */
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), line, strlen(line), NULL,
                                          NULL, NULL));
  run_until(has_tab, lined);
  g_assert_true(has_tab(lined));
  wait_loaded(); /* the requests below are about its text */
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  g_free(line);
  /* Test say */
  const char *say_cmd = "say Testing status notification\n";
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_nonnull(conn);
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), say_cmd, strlen(say_cmd),
                                          NULL, NULL, NULL));
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  run_until(build_label_is, "Testing status notification");
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Testing status notification");

  /* Test get-file */
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "get-file\n", 9, NULL, NULL, NULL));
  char *got_file = read_socket_response(conn, "\n", 1);
  g_assert_cmpstr(got_file, ==, lined);
  g_free(got_file);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);

  /* Test get-project */
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "get-project\n", 12, NULL,
                                          NULL, NULL));
  char *got_proj = read_socket_response(conn, "\n", 1);
  g_assert_cmpstr(got_proj, ==, app.project.root);
  g_free(got_proj);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);

  /* Test replace-all with multiline content over NUL-delimited requests. */
  const char *expected_text = "Hello World\nSecond line";
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  char *replace = g_strdup_printf("replace-all %s%c", expected_text, '\0');
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), replace,
                                          strlen(replace) + 1, NULL, NULL, NULL));
  g_free(replace);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  run_until(current_text_is, expected_text);

  /* Test get-text returns the entire buffer followed by a NUL terminator. */
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "get-text\n", 9, NULL, NULL, NULL));
  char *got_text = read_socket_response(conn, "", 1);
  g_assert_cmpstr(got_text, ==, expected_text);
  g_free(got_text);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);

  /* A NUL-ended request longer than the stream's 4 KB buffer, with a line break before the first 4 KB
   * end: still one request. */
  char *tail = g_strnfill(10000, 'z'), *long_text = g_strdup_printf("first\n%s", tail);
  replace = g_strdup_printf("replace-all %s", long_text);
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), replace,
                                          strlen(replace) + 1, NULL, NULL, NULL));
  g_free(replace);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  run_until(current_text_is, long_text);
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "get-text\n", 9, NULL, NULL, NULL));
  got_text = read_socket_response(conn, "", 1);
  g_assert_cmpstr(got_text, ==, long_text);
  g_free(got_text);
  g_free(long_text);
  g_free(tail);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);

  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "replace-all \0", 13, NULL,
                                          NULL, NULL));
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  run_until(current_text_is, "");

  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "get-text\n", 9, NULL, NULL, NULL));
  got_text = read_socket_response(conn, "", 1);
  g_assert_cmpstr(got_text, ==, "");
  g_free(got_text);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);

  /* Test append */
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "append  Extra\n", 13, NULL,
                                          NULL, NULL));
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  run_until(current_text_has, "Extra");
  g_assert_true(current_text_has("Extra"));

  /* Test insert */
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "insert !\n", 9, NULL, NULL, NULL));
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  run_until(current_text_has, "!");
  g_assert_true(current_text_has("!"));

  /* Test save */
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_true(
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "save\n", 5, NULL, NULL, NULL));
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(conn);
  run_until(current_saved, NULL);
  g_assert_true(current_saved(NULL));

  g_free(lined);
  g_object_unref(address);
  g_object_unref(client);
  close_everything();
  g_free(request);
  g_free(plain);
  g_free(odd);
}

/* A request on a tapi_1 connection, and its answer line. */
static char *tapi_ask(GSocketConnection *conn, GDataInputStream *input, const char *request)
{
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), request, strlen(request),
                                          NULL, NULL, NULL));
  return read_socket_line(input);
}

/* A connection that says "hello tapi_1" gets an answer to every request: "ok", "ok <value>" or
 * "error <code> <message>"; get-text's "ok" is followed by the text and a NUL. */
static void test_socket_tapi(void)
{
  GSocketClient *client = g_socket_client_new();
  GSocketAddress *address = g_unix_socket_address_new(app.paths.socket);
  GSocketConnection *conn;
  GDataInputStream *input;
  char *answer, *expected;

  close_everything();
  conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_nonnull(conn);
  input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));

  answer = tapi_ask(conn, input, "hello tapi_7\n");
  g_assert_true(g_str_has_prefix(answer, "error unsupported-api "));
  g_free(answer);
  answer = tapi_ask(conn, input, "hello tapi_1_99\n"); /* a minor version newer than this t-code's */
  g_assert_true(g_str_has_prefix(answer, "error unsupported-api "));
  g_free(answer);
  answer = tapi_ask(conn, input, "hello tapi_1x\n");
  g_assert_true(g_str_has_prefix(answer, "error unsupported-api "));
  g_free(answer);
  answer = tapi_ask(conn, input, "version\n"); /* answers before hello too: the newest version */
  g_assert_true(g_str_has_prefix(answer, "ok tapi_1_3 t-code "));
  g_free(answer);
  answer = tapi_ask(conn, input, "hello tapi_1_1\n");
  g_assert_true(g_str_has_prefix(answer, "ok tapi_1_1 t-code "));
  g_free(answer);
  answer = tapi_ask(conn, input, "hello tapi_1_0\n"); /* the same as tapi_1 */
  g_assert_true(g_str_has_prefix(answer, "ok tapi_1 t-code "));
  g_free(answer);
  answer = tapi_ask(conn, input, "hello tapi_1\n");
  g_assert_true(g_str_has_prefix(answer, "ok tapi_1 t-code "));
  g_free(answer);

  answer = tapi_ask(conn, input, "say From a plugin\n");
  g_assert_cmpstr(answer, ==, "ok");
  g_free(answer);
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "From a plugin");

  answer = tapi_ask(conn, input, "insert x\n"); /* no editor open */
  g_assert_true(g_str_has_prefix(answer, "error no-editor "));
  g_free(answer);
  answer = tapi_ask(conn, input, "open relative.txt\n");
  g_assert_true(g_str_has_prefix(answer, "error bad-argument "));
  g_free(answer);
  answer = tapi_ask(conn, input, "frobnicate now\n");
  g_assert_cmpstr(answer, ==, "error unknown-command never heard of frobnicate");
  g_free(answer);
  answer = tapi_ask(conn, input, "debug /bin/true\n"); /* internal: only "_debug", or a legacy connection's "debug" */
  g_assert_cmpstr(answer, ==, "error unknown-command never heard of debug");
  g_free(answer);

  answer = tapi_ask(conn, input, "get-project\n");
  expected = g_strconcat("ok ", app.project.root, NULL);
  g_assert_cmpstr(answer, ==, expected);
  g_free(expected);
  g_free(answer);

  char *path = file("tapi.txt"), *open = g_strdup_printf("open %s\n", path);
  g_assert_true(g_file_set_contents(path, "one\ntwo\n", -1, NULL));
  answer = tapi_ask(conn, input, open);
  g_assert_cmpstr(answer, ==, "ok");
  g_free(answer);
  run_until(has_tab, path);
  run_until(loaded, find_tab(&app, TAB_EDITOR, path));
  answer = tapi_ask(conn, input, "get-file\n");
  expected = g_strconcat("ok ", path, NULL);
  g_assert_cmpstr(answer, ==, expected);
  g_free(expected);
  g_free(answer);
  answer = tapi_ask(conn, input, "get-text\n");
  g_assert_cmpstr(answer, ==, "ok");
  g_free(answer);
  SocketResponse text = { .delimiter = '\0' };
  g_data_input_stream_read_upto_async(input, "", 1, G_PRIORITY_DEFAULT, NULL, socket_response_read, &text);
  run_until(socket_response_done, &text);
  g_assert_no_error(text.error);
  g_assert_cmpstr(text.text, ==, "one\ntwo\n");
  g_free(text.text);

  answer = tapi_ask(conn, input, "subscribe\n");
  g_assert_cmpstr(answer, ==, "ok");
  g_free(answer);

  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(input);
  g_object_unref(conn);
  g_object_unref(address);
  g_object_unref(client);
  close_everything();
  g_free(open);
  g_free(path);
}

/* A tapi_1 connection (said hello: hello may be "hello tapi_1 <token>") and its answers. */
typedef struct {
  GSocketClient *client;
  GSocketConnection *conn;
  GDataInputStream *input;
} TapiConn;

static TapiConn tapi_connect(const char *hello)
{
  GSocketAddress *address = g_unix_socket_address_new(app.paths.socket);
  TapiConn c = { g_socket_client_new(), NULL, NULL };
  char *request = g_strdup_printf("%s\n", hello), *answer;

  c.conn = g_socket_client_connect(c.client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_nonnull(c.conn);
  c.input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(c.conn)));
  answer = tapi_ask(c.conn, c.input, request);
  g_assert_true(g_str_has_prefix(answer, "ok tapi_1 "));
  g_free(answer);
  g_free(request);
  g_object_unref(address);
  return c;
}

/* request's answer line (request without its line break). */
static char *tapi(TapiConn *c, const char *request)
{
  char *line = g_strconcat(request, "\n", NULL), *answer = tapi_ask(c->conn, c->input, line);

  g_free(line);
  return answer;
}

/* request must answer expected. */
static void tapi_expect(TapiConn *c, const char *request, const char *expected)
{
  char *answer = tapi(c, request);

  g_assert_cmpstr(answer, ==, expected);
  g_free(answer);
}

/* A request alone, and the next answer line alone: for one that is answered later. */
static void tapi_write(TapiConn *c, const char *request)
{
  char *line = g_strconcat(request, "\n", NULL);

  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(c->conn)), line, strlen(line), NULL,
                                          NULL, NULL));
  g_free(line);
}

static void tapi_answer(TapiConn *c, const char *expected)
{
  char *answer = read_socket_line(c->input);

  g_assert_cmpstr(answer, ==, expected);
  g_free(answer);
}

/* The text after a "ok" line: up to the NUL. */
static char *tapi_text(TapiConn *c)
{
  SocketResponse text = { .delimiter = '\0' };

  g_data_input_stream_read_upto_async(c->input, "", 1, G_PRIORITY_DEFAULT, NULL, socket_response_read, &text);
  run_until(socket_response_done, &text);
  g_assert_no_error(text.error);
  return text.text;
}

static void tapi_close(TapiConn *c)
{
  g_io_stream_close(G_IO_STREAM(c->conn), NULL, NULL);
  g_object_unref(c->input);
  g_object_unref(c->conn);
  g_object_unref(c->client);
}

/* widget's key controllers (unref the array). */
static GPtrArray *key_controllers(GtkWidget *widget)
{
  GListModel *controllers = gtk_widget_observe_controllers(widget);
  GPtrArray *found = g_ptr_array_new();

  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
      g_ptr_array_add(found, controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  return found;
}

/* "_frames start" / "_frames stop" (internal): the window's frames while recording, the main thread's
 * time per frame, the intervals between frames that follow each other, a key press to its frame. */
static void test_frames(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  GtkWidget *window = GTK_WIDGET(app.window);
  GPtrArray *before = key_controllers(window), *after;
  GtkEventController *keys = NULL;
  gboolean handled = TRUE;
  char *answer, **fields;

  answer = tapi(&c, "_frames stop");
  g_assert_true(g_str_has_prefix(answer, "error failed "));
  g_free(answer);
  answer = tapi(&c, "_frames go");
  g_assert_true(g_str_has_prefix(answer, "error bad-argument "));
  g_free(answer);

  tapi_expect(&c, "_frames start", "ok");
  after = key_controllers(window);
  g_assert_cmpuint(after->len, ==, before->len + 1);
  for (guint i = 0; i < after->len && !keys; i++)
    if (!g_ptr_array_find(before, after->pdata[i], NULL))
      keys = after->pdata[i];
  g_assert_nonnull(keys);
  g_ptr_array_unref(after);
  g_signal_emit_by_name(keys, "key-pressed", GDK_KEY_a, 38, 0, &handled);
  g_assert_false(handled); /* only watched: the key still reaches the editor */
  /* Broadway paints no frames without a browser: the frame clock's phases are given by hand, 2 ms each,
   * 3 ms apart; the last one long after, not counted as an interval */
  GdkFrameClock *clock = gtk_widget_get_frame_clock(window);
  for (int i = 0; i < 10; i++) {
    if (i == 9)
      g_usleep(150 * 1000);
    g_signal_emit_by_name(clock, "before-paint");
    g_usleep(2000);
    g_signal_emit_by_name(clock, "after-paint");
    g_usleep(1000);
  }
  answer = tapi(&c, "_frames stop");
  g_assert_true(g_str_has_prefix(answer, "ok frames="));
  fields = g_strsplit(answer + 3, " ", -1);
  g_assert_cmpuint(g_strv_length(fields), ==, 15); /* three counts, four numbers each */
  g_assert_true(g_str_has_prefix(fields[1], "work_p50="));
  g_assert_nonnull(strchr(fields[1], '.')); /* milliseconds with a point, whatever the locale */
  g_assert_cmpstr(fields[0], ==, "frames=10");
  g_assert_cmpfloat(g_ascii_strtod(strchr(fields[1], '=') + 1, NULL), >=, 2.0);
  g_assert_cmpstr(fields[5], ==, "intervals=8");
  g_assert_cmpfloat(g_ascii_strtod(strchr(fields[6], '=') + 1, NULL), >=, 3.0);
  g_assert_cmpfloat(g_ascii_strtod(strchr(fields[9], '=') + 1, NULL), <, 100.0);
  g_assert_cmpstr(fields[10], ==, "keys=1");
  g_assert_true(g_str_has_prefix(fields[14], "key_max="));
  g_strfreev(fields);
  g_free(answer);
  after = key_controllers(window); /* its key controller went with it */
  g_assert_cmpuint(after->len, ==, before->len);
  g_ptr_array_unref(after);
  g_ptr_array_unref(before);

  answer = tapi(&c, "_frames stop"); /* once: the numbers went with the recording */
  g_assert_true(g_str_has_prefix(answer, "error failed "));
  g_free(answer);
  tapi_close(&c);
}

/* The active editor through tapi_1: open at a place, the cursor, the selection, edits as one undo
 * step, a lasting status item, the commit message box. */
static void test_socket_tapi_editing(void)
{
  char *path = file("tapi-edit.txt"), *request, *text;
  TapiConn c;
  Tab *tab;

  g_assert_true(g_file_set_contents(path, "alpha\nbeta\ngamma\n", -1, NULL));
  close_everything();
  c = tapi_connect("hello tapi_1");
  tapi_expect(&c, "get-cursor", "error no-editor no editor here, open a file first");
  tapi_expect(&c, "get-selection-range", "error no-editor no editor here, open a file first");
  request = g_strdup_printf("open %s:2:3", path);
  tapi_expect(&c, request, "ok");
  g_free(request);
  run_until(has_tab, path);
  tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  tapi_expect(&c, "get-cursor", "ok 2 3");

  tapi_expect(&c, "set-selection 1 2 2 3", "ok");
  tapi_expect(&c, "get-selection", "ok");
  text = tapi_text(&c);
  g_assert_cmpstr(text, ==, "lpha\nbe");
  g_free(text);
  tapi_expect(&c, "get-cursor", "ok 2 3"); /* the cursor at the second place */
  tapi_expect(&c, "get-selection-range", "ok 1 2 2 3");
  tapi_expect(&c, "set-selection 2 3 1 2", "ok"); /* backwards: the range still starts first */
  tapi_expect(&c, "get-selection-range", "ok 1 2 2 3");

  tapi_expect(&c, "set-selection 3 1 3 1", "ok");
  tapi_expect(&c, "get-selection-range", "ok 3 1 3 1"); /* nothing selected: the cursor twice */
  tapi_expect(&c, "edit [{\"range\":[1,1,1,6],\"text\":\"ALPHA\"},{\"range\":[2,5,2,5],\"text\":\"!\"}]", "ok");
  tapi_expect(&c, "get-text", "ok");
  text = tapi_text(&c);
  g_assert_cmpstr(text, ==, "ALPHA\nbeta!\ngamma\n");
  g_free(text);
  tapi_expect(&c, "get-cursor", "ok 3 1"); /* stays */
  g_assert_true(gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(tab->buffer)));
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer)); /* one step for both */
  tapi_expect(&c, "get-text", "ok");
  text = tapi_text(&c);
  g_assert_cmpstr(text, ==, "alpha\nbeta\ngamma\n");
  g_free(text);
  /* touching ranges in reverse order: each replaces its own text only */
  tapi_expect(&c, "edit [{\"range\":[1,4,1,6],\"text\":\"HA\"},{\"range\":[1,1,1,4],\"text\":\"ALP\"}]", "ok");
  tapi_expect(&c, "get-text", "ok");
  text = tapi_text(&c);
  g_assert_cmpstr(text, ==, "ALPHA\nbeta\ngamma\n");
  g_free(text);
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer));
  text = tapi(&c, "edit {\"not\":\"a list\"}");
  g_assert_true(g_str_has_prefix(text, "error bad-argument "));
  g_free(text);

  tapi_expect(&c, "status-set count 3 words", "ok");
  g_assert_cmpstr(status_plugin_text(&app, "socket/count"), ==, "3 words");
  tapi_expect(&c, "status-set count 4 words", "ok");
  g_assert_cmpstr(status_plugin_text(&app, "socket/count"), ==, "4 words");
  tapi_expect(&c, "status-clear count", "ok");
  g_assert_null(status_plugin_text(&app, "socket/count"));

  tapi_expect(&c, "scm-message feat: from a plugin", "ok");
  char *message = scm_message();
  g_assert_cmpstr(message, ==, "feat: from a plugin");
  g_free(message);
  scm_set_message(NULL);

  tapi_expect(&c, "lsp-refresh", "ok"); /* a plugin installed its language server */
  tapi_expect(&c, "lsp-restart", "ok"); /* ... or a bundle its server loads when it starts */
  /* a plugin's language server command, a plugin's debugger: what they need */
  text = tapi(&c, "lsp-command {\"arguments\": []}");
  g_assert_true(g_str_has_prefix(text, "error bad-argument "));
  g_free(text);
  tapi_expect(&c, "lsp-command {\"command\": \"x\", \"path\": \"/nowhere/A.java\"}",
              "error no-editor that file is not open in an editor");
  tapi_expect(&c, "debug-start {}", "error bad-argument needs \"connect\" (\"host:port\") or \"argv\"");
  tapi_expect(&c, "debug-start {\"connect\": \"5005\"}", "error bad-argument \"connect\" is \"host:port\"");
  tapi_expect(&c, "debug-start {\"connect\": \"localhost:5005\", \"request\": \"run\"}",
              "error bad-argument \"request\" is \"launch\" or \"attach\"");
  text = tapi(&c, "debug-start {\"argv\": [1]}");
  g_assert_true(g_str_has_prefix(text, "error bad-argument "));
  g_free(text);
  g_assert_false(debug_active(&app));

  tapi_close(&c);
  close_everything();
  g_free(path);
}

/* Requests about a file still being read wait for it: its text used to go into what they had put there. They
 * stay with that file when another tab is shown meanwhile, and are refused when its tab goes. */
static void test_socket_tapi_loading(void)
{
  char *big = file("tapi-big.txt"), *path = file("tapi-slow.txt"), *other = file("tapi-other.txt");
  /* read in many pieces, but not for long: GTK 4.25's Broadway draws a frame between them, slow on a busy machine */
  const int size = 200 * 1000;
  char *filler = g_strnfill(size, 'x'), *request, *text;
  TapiConn c, second;
  Tab *tab;

  for (int i = 99; i < size; i += 100)
    filler[i] = '\n';
  g_assert_true(g_file_set_contents(big, filler, -1, NULL));
  g_assert_true(g_file_set_contents(path, "slow\n", -1, NULL));
  g_assert_true(g_file_set_contents(other, "other\n", -1, NULL));
  close_everything();
  c = tapi_connect("hello tapi_1");
  second = tapi_connect("hello tapi_1");

  request = g_strdup_printf("open %s", big);
  tapi_expect(&c, request, "ok");
  g_free(request);
  tapi_expect(&c, "replace-all new", "ok");
  tapi_expect(&c, "get-text", "ok");
  text = tapi_text(&c);
  g_assert_cmpstr(text, ==, "new");
  g_free(text);
  tab = find_tab(&app, TAB_EDITOR, big);
  g_assert_false(tab->view->loading);
  g_assert_true(gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(tab->buffer)));
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), FALSE);

  open_kept("tapi-other.txt");
  open_kept("tapi-slow.txt");
  tab = find_tab(&app, TAB_EDITOR, path);
  tab->view->loading = TRUE; /* as if it were still being read */
  tapi_write(&c, "replace-all changed");
  for (int i = 0; i < 5; i++) /* the other connection is served meanwhile; c's request is in by then */
    tapi_expect(&second, "say hi", "ok");
  select_tab(find_tab(&app, TAB_EDITOR, other));
  tab->view->loading = FALSE;
  socket_editor_loaded(tab);
  tapi_answer(&c, "ok");
  text = text_of(tab);
  g_assert_cmpstr(text, ==, "changed");
  g_free(text);
  text = text_of(find_tab(&app, TAB_EDITOR, other));
  g_assert_cmpstr(text, ==, "other\n");
  g_free(text);
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), FALSE);

  select_tab(tab);
  tab->view->loading = TRUE;
  tapi_write(&c, "insert late");
  for (int i = 0; i < 5; i++)
    tapi_expect(&second, "say hi", "ok");
  remove_tab(tab);
  tapi_answer(&c, "error no-editor its tab was closed before the file was read");
  tapi_expect(&c, "say still here", "ok"); /* its next requests are read */

  tapi_close(&c);
  tapi_close(&second);
  close_everything();
  g_unlink(big);
  g_unlink(path);
  g_unlink(other);
  g_free(big);
  g_free(path);
  g_free(other);
  g_free(filler);
}

static GtkWidget *focused_entry(void);
static gboolean entry_focused(gconstpointer data);

static void many_rows(App *t, const char *text G_GNUC_UNUSED, guint generation)
{
  for (int i = 0; i < 80; i++) {
    char *label = g_strdup_printf("row %d", i);
    picker_add(t, generation, label, NULL, label);
    g_free(label);
  }
}

static void no_choice(App *t G_GNUC_UNUSED, const char *payload G_GNUC_UNUSED)
{
}

/* A key pressed in the picker, whichever of its widgets listens. */
static void picker_key(GtkWidget *widget, guint key)
{
  gboolean handled = FALSE;

  for (; widget && !handled; widget = gtk_widget_get_parent(widget)) {
    GListModel *controllers = gtk_widget_observe_controllers(widget);
    for (guint i = 0; i < g_list_model_get_n_items(controllers) && !handled; i++) {
      GObject *controller = g_list_model_get_item(controllers, i);
      if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
        g_signal_emit_by_name(controller, "key-pressed", key, 0, 0, &handled);
      g_object_unref(controller);
    }
    g_object_unref(controllers);
  }
  g_assert_true(handled);
}

/* Whether the picked row of list is wholly in the part scrolled to (without a browser Broadway draws no frames,
 * so where the row was drawn last tells nothing). */
static gboolean picked_row_shows(GtkListBox *list, GtkAdjustment *scroll)
{
  GtkWidget *row = GTK_WIDGET(gtk_list_box_get_selected_row(list));
  double top = gtk_adjustment_get_value(scroll);
  graphene_rect_t at;

  g_assert_nonnull(row);
  g_assert_true(gtk_widget_compute_bounds(row, GTK_WIDGET(list), &at));
  g_test_message("row at %.0f + %.0f, scrolled to %.0f, %.0f show", at.origin.y, at.size.height, top,
                 gtk_adjustment_get_page_size(scroll));
  return at.origin.y >= top && at.origin.y + at.size.height <= top + gtk_adjustment_get_page_size(scroll);
}

/* Whether the list (data) has its rows' places and its height. */
static gboolean list_laid_out(gconstpointer data)
{
  GtkWidget *list = (GtkWidget *)data, *row = gtk_widget_get_last_child(list);

  return row && gtk_widget_get_height(row) > 0 && gtk_widget_get_height(gtk_widget_get_parent(list)) > 0;
}

/* The picker's list (the command palette, Go to File) scrolls with the row Up / Down / Page Down pick, and
 * starts at its top again when the text changes. */
static void test_picker_scrolls(void)
{
  GtkWidget *entry, *results;
  GtkListBox *list;

  picker_open(&app, "Rows", many_rows, no_choice);
  run_until(entry_focused, NULL);
  entry = focused_entry();
  results = find_widget(GTK_WIDGET(app.window), G_TYPE_NONE, NULL, "tcode-picker-list");
  list = GTK_LIST_BOX(find_widget(results, GTK_TYPE_LIST_BOX, NULL, NULL));
  GtkAdjustment *at = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(gtk_widget_get_parent(GTK_WIDGET(list))));
  run_until(list_laid_out, list);
  g_assert_true(picked_row_shows(list, at));
  for (int i = 0; i < 40; i++)
    picker_key(entry, GDK_KEY_Down);
  run_for(100);
  g_assert_cmpint(gtk_list_box_row_get_index(gtk_list_box_get_selected_row(list)), ==, 40);
  g_assert_true(picked_row_shows(list, at));
  for (int i = 0; i < 4; i++)
    picker_key(entry, GDK_KEY_Page_Down);
  run_for(100);
  g_assert_cmpint(gtk_list_box_row_get_index(gtk_list_box_get_selected_row(list)), ==, 79);
  g_assert_true(picked_row_shows(list, at));
  for (int i = 0; i < 70; i++)
    picker_key(entry, GDK_KEY_Up);
  run_for(100);
  g_assert_true(picked_row_shows(list, at));
  g_assert_cmpfloat(gtk_adjustment_get_value(at), >, 0);

  gtk_editable_set_text(GTK_EDITABLE(entry), "row");
  run_for(400); /* the search entry waits a moment before it searches */
  g_assert_cmpint(gtk_list_box_row_get_index(gtk_list_box_get_selected_row(list)), ==, 0);
  g_assert_cmpfloat(gtk_adjustment_get_value(at), ==, 0);
  g_signal_emit_by_name(entry, "stop-search");
}

/* pick and ask show the picker; the connection's answer waits for the user, and its next requests
 * wait behind it. Escape answers "error canceled". */
static void test_socket_tapi_pick(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(c.conn));
  const char *pick =
      "pick {\"title\":\"Board\",\"items\":[\"uno\",{\"label\":\"mega\",\"detail\":\"2560\"}]}\nversion\n";
  GtkWidget *entry;
  char *answer;

  close_everything();
  g_assert_true(g_output_stream_write_all(out, pick, strlen(pick), NULL, NULL, NULL));
  run_until(entry_focused, NULL);
  entry = focused_entry();
  gtk_editable_set_text(GTK_EDITABLE(entry), "meg");
  run_for(400); /* the search entry waits a moment before it searches */
  g_signal_emit_by_name(entry, "activate");
  answer = read_socket_line(c.input);
  g_assert_cmpstr(answer, ==, "ok 1 mega");
  g_free(answer);
  answer = read_socket_line(c.input); /* "version" was answered after the pick, not before */
  g_assert_true(g_str_has_prefix(answer, "ok tapi_1_3 t-code "));
  g_free(answer);

  g_assert_true(g_output_stream_write_all(out, "ask Branch name\n", 16, NULL, NULL, NULL));
  run_until(entry_focused, NULL);
  entry = focused_entry();
  gtk_editable_set_text(GTK_EDITABLE(entry), "feature/x");
  run_for(400);
  g_signal_emit_by_name(entry, "activate");
  answer = read_socket_line(c.input);
  g_assert_cmpstr(answer, ==, "ok feature/x");
  g_free(answer);

  g_assert_true(g_output_stream_write_all(out, "ask Anything\n", 13, NULL, NULL, NULL));
  run_until(entry_focused, NULL);
  g_signal_emit_by_name(focused_entry(), "stop-search"); /* Escape */
  answer = read_socket_line(c.input);
  g_assert_cmpstr(answer, ==, "error canceled the picker closed and nobody picked anything");
  g_free(answer);
  tapi_close(&c);
}

/* A plugin's diagnostics: kept per file (shown once it opens), replaced only by its own next list,
 * left alone by the language server's, cleared by diagnostics-clear. */
static void test_socket_tapi_diagnostics(void)
{
  char *path = file("tapi-diag.sh"), *request;
  TapiConn c = tapi_connect("hello tapi_1");
  GPtrArray *list;
  Tab *tab;

  close_everything();
  g_assert_true(g_file_set_contents(path, "echo $1\nls\n", -1, NULL));
  request = g_strdup_printf("diagnostics-set {\"path\":\"%s\",\"items\":[{\"range\":[1,6,1,8],\"severity\":\"warning\","
                            "\"message\":\"Double quote to prevent globbing\",\"code\":\"SC2086\","
                            "\"source\":\"shellcheck\"}]}",
                            path);
  tapi_expect(&c, request, "ok"); /* before the file is open */
  g_free(request);
  open_file(&app, path);
  run_until(has_tab, path);
  tab = find_tab(&app, TAB_EDITOR, path);
  run_until(loaded, tab);
  list = diagnostics_of(tab);
  g_assert_nonnull(list);
  g_assert_cmpuint(list->len, ==, 1);
  g_assert_cmpstr(diagnostic_message(g_ptr_array_index(list, 0)), ==,
                  "Double quote to prevent globbing (shellcheck SC2086)");
  g_assert_cmpint(diagnostic_severity(g_ptr_array_index(list, 0)), ==, 2);
  g_assert_cmpint(tab->problems.warnings, ==, 1);
  int line, column;
  diagnostic_position(tab, g_ptr_array_index(list, 0), &line, &column);
  g_assert_cmpint(line, ==, 1);
  g_assert_cmpint(column, ==, 6);

  diagnostics_show(tab, NULL); /* the language server's empty list leaves the plugin's */
  g_assert_cmpuint(diagnostics_of(tab)->len, ==, 1);

  request = g_strdup_printf("diagnostics-set {\"path\":\"%s\",\"items\":[{\"range\":[2,1,2,3],\"severity\":\"error\","
                            "\"message\":\"no\"},{\"range\":[1,1],\"message\":\"start\"}]}",
                            path);
  tapi_expect(&c, request, "ok"); /* replaces its own */
  g_free(request);
  g_assert_cmpuint(diagnostics_of(tab)->len, ==, 2);
  g_assert_cmpint(tab->problems.errors, ==, 2);
  g_assert_cmpint(tab->problems.warnings, ==, 0);

  tapi_expect(&c, "diagnostics-clear", "ok");
  g_assert_cmpuint(diagnostics_of(tab)->len, ==, 0);
  g_assert_null(app.plugin_diagnostics ? g_hash_table_lookup(app.plugin_diagnostics, path) : NULL);
  request = g_strdup("diagnostics-set {\"path\":\"relative.sh\",\"items\":[]}");
  char *answer = tapi(&c, request);
  g_assert_true(g_str_has_prefix(answer, "error bad-argument "));
  g_free(answer);
  g_free(request);
  tapi_close(&c);
  close_everything();
  g_free(path);
}

static gboolean terminal_shows(gconstpointer data)
{
  const char *const *want = data;
  VteTerminal *term = shell_at(&app, atoi(want[0]));
  char *text = term ? vte_terminal_get_text_format(term, VTE_FORMAT_TEXT) : NULL;
  gboolean found = text && strstr(text, want[1]);

  g_free(text);
  return found;
}

/* A terminal that closes by itself leaves the keyboard in the editor; when it had the keyboard, the terminal
 * that comes up gets it. */
static void test_terminal_keeps_focus(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  int before = shell_count(&app);

  open_kept("focus.txt");
  for (int in_editor = 1; in_editor >= 0; in_editor--) {
    char *answer = tapi(&c, "terminal-open Echo -- cat"), *request;
    GtkWidget *text = GTK_WIDGET(current_tab(&app)->source);

    g_assert_true(g_str_has_prefix(answer, "ok "));
    run_for(100);
    gtk_widget_grab_focus(in_editor ? text : GTK_WIDGET(shell_at(&app, before)));
    request = g_strdup_printf("terminal-close %s", answer + 3);
    tapi_expect(&c, request, "ok");
    run_for(100);
    g_assert_cmpint(shell_count(&app), ==, before);
    g_assert_true(gtk_widget_has_focus(in_editor ? text : GTK_WIDGET(current_shell(&app))));
    g_free(request);
    g_free(answer);
  }

  /* it had the keyboard, and the user went to the editor right after it closed */
  VteTerminal *term = open_shell(&app, NULL);
  GtkWidget *text = GTK_WIDGET(current_tab(&app)->source);
  run_for(100);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(term)));
  close_shell_tab(&app, term);
  gtk_widget_grab_focus(text);
  run_for(100);
  g_assert_true(gtk_widget_has_focus(text));

  tapi_close(&c);
  close_everything();
}

static gboolean shells_are(gconstpointer count);

/* A plugin's terminal tab runs its program; it types into it, interrupts it and closes it, and only
 * it may. Plugins need the "terminal" permission to open one, and "edit" to change the text. */
static void test_socket_tapi_terminals(void)
{
  char *dir = g_build_filename(app.project.root, "tapi-plugins", NULL);
  char *manifest = g_build_filename(dir, "plain", "plugin.json", NULL);
  char *run = g_build_filename(dir, "plain", "run.sh", NULL);
  TapiConn c = tapi_connect("hello tapi_1"), *other;
  int before = shell_count(&app);
  char *answer, *id, *request, *hello;

  answer = tapi(&c, "terminal-open Echo -- cat");
  g_assert_true(g_str_has_prefix(answer, "ok "));
  id = g_strdup(answer + 3);
  g_free(answer);
  g_assert_cmpint(shell_count(&app), ==, before + 1);
  g_assert_cmpstr(shell_name(shell_at(&app, before)), ==, "Echo");

  request = g_strdup_printf("terminal-send %s marco", id);
  tapi_expect(&c, request, "ok");
  g_free(request);
  char *index = g_strdup_printf("%d", before);
  const char *want[] = { index, "marco" };
  run_until(terminal_shows, want);

  /* a plugin (its token) may not touch the socket's tab, nor open one without "terminal" */
  g_mkdir_with_parents(g_path_get_dirname(manifest), 0755);
  g_assert_true(g_file_set_contents(manifest,
                                    "{\"api\":\"tapi_1\",\"name\":\"Plain\",\"executable\":\"run.sh\","
                                    "\"commands\":[{\"id\":\"go\",\"name\":\"Go\"}]}",
                                    -1, NULL));
  g_assert_true(g_file_set_contents(run, "#!/bin/sh\n", -1, NULL));
  g_chmod(run, 0755);
  plugins_scan_dir(&app, dir);
  Plugin *plain = plugin_find(&app, "plain");
  g_assert_nonnull(plain);
  hello = g_strdup_printf("hello tapi_1 %s", plain->token);
  TapiConn plugin = tapi_connect(hello);
  other = &plugin;
  request = g_strdup_printf("terminal-close %s", id);
  /* without "terminal" no terminal request goes through, not even for another's tab */
  tapi_expect(other, request,
              "error not-permitted plugin.json does not ask for \"terminal\" (add it to \"permissions\")");
  tapi_expect(other, "terminal /tmp",
              "error not-permitted plugin.json does not ask for \"terminal\" (add it to \"permissions\")");
  answer = tapi(other, "terminal-open Mine -- cat");
  g_assert_cmpstr(answer, ==,
                  "error not-permitted plugin.json does not ask for \"terminal\" (add it to \"permissions\")");
  g_free(answer);
  open_file(&app, run);
  run_until(has_tab, run);
  run_until(loaded, find_tab(&app, TAB_EDITOR, run));
  tapi_expect(other, "insert x",
              "error not-permitted plugin.json does not ask for \"edit\" (add it to \"permissions\")");
  tapi_expect(other, "get-file", (answer = g_strconcat("ok ", run, NULL)));
  g_free(answer);
  plain->permissions = PLUGIN_EDIT;
  tapi_expect(other, "insert x", "ok");
  tapi_expect(&c, "hello tapi_1 not-a-token", "error bad-argument never seen that token, were the plugins reloaded?");

  request = g_strdup_printf("terminal-interrupt %s", id);
  tapi_expect(&c, request, "ok"); /* cat ends: its tab closes */
  g_free(request);
  run_until(shells_are, GINT_TO_POINTER(before));

  answer = tapi(&c, "terminal-open Shell");
  g_free(id);
  id = g_strdup(answer + 3);
  g_free(answer);
  g_assert_cmpint(shell_count(&app), ==, before + 1);
  request = g_strdup_printf("terminal-close %s", id);
  tapi_expect(&c, request, "ok");
  g_free(request);
  g_assert_cmpint(shell_count(&app), ==, before);

  g_ptr_array_remove(app.plugins, plain);
  tapi_close(other);
  tapi_close(&c);
  close_everything();
  g_free(hello);
  g_free(index);
  g_free(id);
  g_free(run);
  g_free(manifest);
  g_free(dir);
}

static gboolean programs_ended;

/* Whether pid runs: a zombie does not (in a container whose first process reaps nothing, an orphan
 * that ended stays one, and kill(pid, 0) still succeeds on it). */
static gboolean process_runs(int pid)
{
#ifdef G_OS_WIN32 /* no zombies there */
  return kill(pid, 0) == 0;
#endif
  char *path = g_strdup_printf("/proc/%d/stat", pid), *text = NULL;
  gboolean runs = g_file_get_contents(path, &text, NULL, NULL) && strrchr(text, ')') && strrchr(text, ')')[2] != 'Z';

  g_free(text);
  g_free(path);
  return runs;
}

static void on_programs_ended(App *t)
{
  programs_ended = TRUE;
  gtk_widget_set_visible(GTK_WIDGET(t->window), TRUE); /* the test goes on in this window */
}

static gboolean flag_set(gconstpointer flag)
{
  return *(const gboolean *)flag;
}

/* The file holds a whole line (a pid written with echo). */
static gboolean line_written(gconstpointer path)
{
  char *text = NULL;
  gboolean done = g_file_get_contents(path, &text, NULL, NULL) && strchr(text, '\n');

  g_free(text);
  return done;
}

/* t-code closes: a plugin's program with a close text gets it typed and ends by itself; one without
 * gets SIGTERM at once, and so does its helper in a new session; neither keeps t-code waiting. */
static void test_end_programs(void)
{
  char *out = g_build_filename(app.project.root, "close-text.out", NULL);
  char *pidfile = g_build_filename(app.project.root, "helper.pid", NULL);
  TapiConn c = tapi_connect("hello tapi_1");
  int before = shell_count(&app);
  char *answer, *polite, *rough, *request, *text = NULL;

  request = g_strdup_printf("terminal-open Polite -- sh -c 'read line; printf %%s \"$line\" > %s'", out);
  answer = tapi(&c, request);
  g_assert_true(g_str_has_prefix(answer, "ok "));
  polite = g_strdup(answer + 3);
  g_free(answer);
  g_free(request);
#ifdef G_OS_WIN32 /* MSYS2's $! is its own number: the process's Windows pid is in /proc */
  request =
      g_strdup_printf("terminal-open Rough -- sh -c 'setsid sleep 300 & cat /proc/$!/winpid > %s; wait'", pidfile);
#else
  request = g_strdup_printf("terminal-open Rough -- sh -c 'setsid sleep 300 & echo $! > %s; wait'", pidfile);
#endif
  answer = tapi(&c, request);
  rough = g_strdup(answer + 3);
  g_free(answer);
  g_free(request);
  request = g_strdup_printf("terminal-close-text %s quit please", polite);
  tapi_expect(&c, request, "ok");
  g_free(request);
  tapi_expect(&c, "terminal-close-text 9999 exit", "error bad-argument no terminal tab with that id is yours");
  run_until(line_written, pidfile);
  g_assert_true(g_file_get_contents(pidfile, &text, NULL, NULL));
  int helper = atoi(text);
  g_free(text);
  g_assert_cmpint(helper, >, 0);
  g_assert_true(process_runs(helper));
  run_for(300); /* the programs' sessions are known once their spawns are done */

  gint64 start = g_get_monotonic_time();
  programs_ended = FALSE;
  end_programs(&app, on_programs_ended);
  run_until(flag_set, &programs_ended);
  g_assert_true(programs_ended);
  g_assert_cmpint(g_get_monotonic_time() - start, <, time_scale() * 2 * G_USEC_PER_SEC);
  g_assert_true(g_file_get_contents(out, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "quit please");
  g_free(text);
  for (int i = 0; i < 100 && process_runs(helper); i++)
    run_for(20);
  g_assert_false(process_runs(helper));

  run_until(shells_are, GINT_TO_POINTER(before));
  g_assert_cmpint(shell_count(&app), ==, before);

  /* typed before the program started (no main loop turn in between): written once it has */
  char *cat[] = { "cat", NULL };
  VteTerminal *late = open_program(&app, "Late", cat);
  shell_type(late, "typed early\r", -1);
  char *late_index = g_strdup_printf("%d", before);
  run_until(terminal_shows, (const char *const[]){ late_index, "typed early" });
  g_assert_true(terminal_shows((const char *const[]){ late_index, "typed early" }));
  close_shell_tab(&app, late);
  g_free(late_index);

  tapi_close(&c);
  g_unlink(out);
  g_unlink(pidfile);
  g_free(polite);
  g_free(rough);
  g_free(pidfile);
  g_free(out);
}

static gboolean no_socket_event_clients(gconstpointer data G_GNUC_UNUSED);

/* Word Count subscribes too, whenever its program is up: it is stopped while a test counts the
 * subscribers. Returns whether it ran (for word_count_back()). */
static gboolean word_count_away(void)
{
  Plugin *p = plugin_find(&app, "word-count");
  gboolean ran = p && p->running;

  if (ran)
    plugin_stop(p);
  run_until(no_socket_event_clients, NULL);
  g_assert_true(no_socket_event_clients(NULL));
  return ran;
}

static void word_count_back(gboolean ran)
{
  if (ran)
    g_assert_true(plugin_start(&app, plugin_find(&app, "word-count")));
}

/* A connection to t-code's socket that programs t-code starts meanwhile do not hold open. */
static GSocketConnection *connect_own(GSocketClient *client, GSocketAddress *address)
{
  GSocketConnection *conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);

  g_assert_nonnull(conn);
#ifdef G_OS_WIN32
  win32_socket_own(g_socket_connection_get_socket(conn));
#endif
  return conn;
}

/* The next event called name on a subscribed connection (the others before it are skipped). */
static char *next_event(GDataInputStream *input, const char *name)
{
  char *prefix = g_strdup_printf("{\"event\":\"%s\"", name);

  for (;;) {
    char *message = read_socket_line(input);
    if (g_str_has_prefix(message, prefix)) {
      g_free(prefix);
      return message;
    }
    g_free(message);
  }
}

/* An event's line for path, with "by":"plugin" when by_plugin. */
static char *event_line(const char *name, const char *path, gboolean by_plugin)
{
  return g_strdup_printf("{\"event\":\"%s\",\"path\":\"%s\"%s}", name, path, by_plugin ? ",\"by\":\"plugin\"" : "");
}

/* A subscriber hears a file become active, load, change (once typing pauses), save and close; what a
 * socket request caused is "by":"plugin". */
static void test_socket_events(void)
{
  char *path = file("socket-events.c");
  GSocketClient *client = g_socket_client_new();
  GSocketAddress *address = g_unix_socket_address_new(app.paths.socket);
  gboolean counted = word_count_away();
  GSocketConnection *conn = connect_own(client, address), *plugin = connect_own(client, address);
  GDataInputStream *input, *plugin_input;
  char *message, *expected;
  GOutputStream *out;

  out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
  input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
  plugin_input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(plugin)));
  g_assert_true(g_output_stream_write_all(out, "subscribe\n", 10, NULL, NULL, NULL));
  message = read_socket_line(input);
  g_assert_cmpstr(message, ==, "{\"event\":\"subscribed\"}");
  g_free(message);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  g_assert_nonnull(tab);
  run_until(loaded, tab);
  message = next_event(input, "active_changed");
  expected = event_line("active_changed", path, FALSE);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);
  message = next_event(input, "did_open");
  expected = event_line("did_open", path, FALSE);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);

  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "edited", -1); /* typed */
  message = next_event(input, "did_change");
  expected = event_line("did_change", path, FALSE);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);

  g_free(tapi_ask(plugin, plugin_input, "hello tapi_1\n"));
  message = tapi_ask(plugin, plugin_input, "insert !\n"); /* a plugin's edit, then its save */
  g_assert_cmpstr(message, ==, "ok");
  g_free(message);
  message = next_event(input, "did_change");
  expected = event_line("did_change", path, TRUE);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);
  message = tapi_ask(plugin, plugin_input, "save\n");
  g_assert_cmpstr(message, ==, "ok");
  g_free(message);
  message = next_event(input, "did_save");
  expected = event_line("did_save", path, TRUE);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);

  save_editor(tab); /* the user's own save */
  run_until(saved, tab);
  message = next_event(input, "did_save");
  expected = event_line("did_save", path, FALSE);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);

  close_everything();
  message = next_event(input, "did_close");
  expected = event_line("did_close", path, FALSE);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);

  g_io_stream_close(G_IO_STREAM(plugin), NULL, NULL);
  g_object_unref(plugin_input);
  g_object_unref(plugin);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  g_object_unref(input);
  g_object_unref(conn);
  g_object_unref(address);
  g_object_unref(client);
  run_until(no_socket_event_clients, NULL);
  g_assert_true(no_socket_event_clients(NULL)); /* its end was seen */
  word_count_back(counted);
  close_everything();
  g_free(path);
}
static gboolean no_socket_event_clients(gconstpointer data G_GNUC_UNUSED)
{
  return !app.socket_events || app.socket_events->len == 0;
}

/* A plugin that subscribes and then never reads its events: t-code is not held up (the events used to
 * be written with blocking calls on the main loop, which froze it once the socket's buffer filled),
 * and once its unread output passes the limit it is dropped and its connection closed. */
static void test_socket_stalled_subscriber(void)
{
  GSocketClient *client = g_socket_client_new();
  GSocketAddress *address = g_unix_socket_address_new(app.paths.socket);
  gboolean counted = word_count_away();
  GSocketConnection *conn = connect_own(client, address);
  GInputStream *input;
  char *path = g_strdup_printf("%s/%0200d.c", app.project.root, 0), buffer[4096], *line;
  gsize received = 0;
  gssize got;
  int sent = 0;

  g_assert_true(
      g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), "subscribe\n", 10, NULL, NULL, NULL));
  GDataInputStream *lines = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
  g_filter_input_stream_set_close_base_stream(G_FILTER_INPUT_STREAM(lines), FALSE);
  line = read_socket_line(lines);
  g_assert_cmpstr(line, ==, "{\"event\":\"subscribed\"}");
  g_free(line);
  g_object_unref(lines);
  g_assert_cmpuint(app.socket_events->len, ==, 1);

  /* About 2 MB of events, more than the socket's buffer and the limit together. */
  for (; sent < 8000 && app.socket_events->len > 0; sent++) {
    socket_did_save(&app, path);
    if (sent % 100 == 0)
      run_for(1); /* the writes in flight go on */
  }
  g_assert_cmpuint(app.socket_events->len, ==, 0); /* dropped */
  g_assert_cmpint(sent, <, 8000);

  run_for(100); /* its connection is closed */
  input = g_io_stream_get_input_stream(G_IO_STREAM(conn));
  while ((got = g_input_stream_read(input, buffer, sizeof buffer, NULL, NULL)) > 0)
    received += got;
  g_assert_cmpint(got, ==, 0); /* the end, not an error */
  g_assert_cmpuint(received, <, (gsize)sent * (strlen(path) + 32));

  word_count_back(counted);
  g_object_unref(conn);
  g_object_unref(address);
  g_object_unref(client);
  g_free(path);
}

static gboolean no_second_window(gconstpointer data G_GNUC_UNUSED)
{
  return app.editors.second == NULL;
}

/* "Open in New Window": the file's tab goes to a second window (one tab per file still); closing that
 * window brings its tabs back, and the session remembers them. */
static void test_second_window(void)
{
  char *a = file("w1.txt"), *b = file("w2.txt");
  Tab *tab;

  open_kept("w1.txt");
  open_in_new_window(&app, a); /* already open: its tab moves */
  run_for(50);
  g_assert_nonnull(app.editors.second);
  g_assert_cmpint(tab_count(&app), ==, 1);
  tab = find_tab(&app, TAB_EDITOR, a);
  g_assert_cmpint(group_window(&app, tab_group(tab)), ==, 1);
  g_assert_true(tab_window(tab) == app.editors.second);
  open_file(&app, a); /* still one tab */
  g_assert_cmpint(tab_count(&app), ==, 1);

  open_kept("w2.txt");
  move_to_new_window(&app); /* the current tab: w2.txt, opened in the active group (the window's) */
  g_assert_cmpint(group_window(&app, tab_group(find_tab(&app, TAB_EDITOR, b))), ==, 1);

  session_save(&app);
  gtk_window_close(app.editors.second); /* the tabs come back */
  run_until(no_second_window, NULL);
  g_assert_null(app.editors.second);
  g_assert_cmpint(tab_count(&app), ==, 2);
  g_assert_cmpint(group_window(&app, tab_group(find_tab(&app, TAB_EDITOR, a))), ==, 0);
  g_assert_cmpint(group_window(&app, tab_group(find_tab(&app, TAB_EDITOR, b))), ==, 0);

  close_everything();
  session_restore_tabs(&app); /* as saved: both in the second window */
  run_for(100);
  g_assert_nonnull(app.editors.second);
  g_assert_cmpint(group_window(&app, tab_group(find_tab(&app, TAB_EDITOR, a))), ==, 1);
  g_assert_cmpint(group_window(&app, tab_group(find_tab(&app, TAB_EDITOR, b))), ==, 1);

  remove_tab(find_tab(&app, TAB_EDITOR, a));
  remove_tab(find_tab(&app, TAB_EDITOR, b)); /* the last one: the window goes */
  run_until(no_second_window, NULL);
  g_assert_null(app.editors.second);
  g_assert_true(app.editors.active == window_first_group(&app, 0));
  close_everything();
  session_save(&app);
  g_free(a);
  g_free(b);
}

/* The tab of a file opened by name. */
static Tab *named_tab(const char *name)
{
  char *path = file(name);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);

  g_free(path);
  return tab;
}

/* The group number of a file's tab. */
static int group_of(const char *name)
{
  return group_index(&app, tab_group(named_tab(name)));
}

/* A window's layout without its shares: "h(,g,v(,g,g))". */
static char *layout_shape(int window)
{
  char *layout = groups_layout(&app, window);
  GString *shape = g_string_new(NULL);

  for (const char *c = layout; c && *c; c++)
    if (!g_ascii_isdigit(*c))
      g_string_append_c(shape, *c);
  g_free(layout);
  return g_string_free(shape, FALSE);
}

static void assert_shape(const char *want)
{
  char *shape = layout_shape(0);

  g_assert_cmpstr(shape, ==, want);
  g_free(shape);
}

static gboolean groups_are(gconstpointer data)
{
  return group_count(&app) == GPOINTER_TO_INT(data);
}

/* Whether the keyboard is in the group's empty page. */
static gboolean in_empty_group(GtkNotebook *group)
{
  GtkWidget *page = find_widget(tab_group_widget(group), G_TYPE_NONE, NULL, "tcode-empty-group");

  return page && gtk_widget_get_visible(page) && gtk_widget_has_focus(page) && app.editors.active == group;
}

static gboolean one_group(gconstpointer data G_GNUC_UNUSED)
{
  return group_count(&app) == 1;
}

/* The keys between groups: an empty group gets the keyboard itself (it used to go to another group's tab), a
 * file opens there, tabs move both ways round, and closing a group hands its tabs on. */
static void test_group_focus(void)
{
  GtkNotebook *left, *right;
  Tab *one, *two;

  close_everything();
  run_until(one_group, NULL);
  open_kept("gf1.txt");
  open_kept("gf2.txt");
  one = named_tab("gf1.txt");
  two = named_tab("gf2.txt");
  left = tab_group(one);

  run_command(&app, "Split Editor");
  right = app.editors.active;
  g_assert_true(right != left);
  run_for(50);
  g_assert_true(in_empty_group(right));
  run_command(&app, "Move Tab to Next Group"); /* it has none: another group's tab stays where it is */
  g_assert_true(tab_group(two) == left);

  run_command(&app, "Focus Next Editor Group"); /* round to the first */
  g_assert_true(app.editors.active == left);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(two->source)));
  run_command(&app, "Focus Previous Editor Group"); /* ... and back round to the last */
  g_assert_true(in_empty_group(right));

  open_kept("gf3.txt");
  g_assert_true(tab_group(named_tab("gf3.txt")) == right);
  g_assert_false(in_empty_group(right));
  select_tab(two);
  run_command(&app, "Move Tab to Next Group");
  g_assert_true(tab_group(two) == right);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(two->source)));
  run_command(&app, "Move Tab to Previous Group");
  g_assert_true(tab_group(two) == left);

  /* the last tab of a group leaves it: no empty page flashes up before the group goes */
  select_tab(named_tab("gf3.txt"));
  run_command(&app, "Move Tab to Next Group");
  g_assert_false(gtk_widget_get_visible(find_widget(tab_group_widget(right), G_TYPE_NONE, NULL, "tcode-empty-group")));
  run_until(one_group, NULL);
  g_assert_cmpint(group_count(&app), ==, 1);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(named_tab("gf3.txt")->source)));

  run_command(&app, "Move Tab to Previous Group"); /* one group: a new one on its left */
  g_assert_cmpint(group_count(&app), ==, 2);
  g_assert_true(tab_group(named_tab("gf3.txt")) == group_nth(&app, 0));
  run_command(&app, "Close Editor Group");
  g_assert_cmpint(group_count(&app), ==, 1);
  g_assert_cmpint(tab_count(&app), ==, 3);

  run_command(&app, "Split Editor");
  run_for(50);
  g_assert_true(in_empty_group(app.editors.active));
  run_command(&app, "Close Editor Group"); /* an empty one: the keyboard goes back to the tab */
  g_assert_cmpint(group_count(&app), ==, 1);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(current_tab(&app)->source)));
  close_everything();
}

/* The editor area splits into any number of groups, side by side and one over another; a group goes
 * with its last tab, Ctrl+\ splits and closes an empty group again, and the session keeps the tree. */
static void test_group_tree(void)
{
  open_kept("g1.txt");
  open_kept("g2.txt");
  open_kept("g3.txt");
  open_kept("g4.txt");
  GtkNotebook *first = window_first_group(&app, 0), *right, *third, *below;
  right = split_group(first, SPLIT_RIGHT);
  move_tab(named_tab("g2.txt"), right);
  third = split_group(right, SPLIT_RIGHT);
  move_tab(named_tab("g3.txt"), third);
  below = split_group(third, SPLIT_DOWN);
  move_tab(named_tab("g4.txt"), below);
  run_for(50);
  g_assert_cmpint(group_count(&app), ==, 4);
  assert_shape("h(,g,h(,g,v(,g,g)))");
  g_assert_cmpint(group_of("g1.txt"), ==, 0);
  g_assert_cmpint(group_of("g2.txt"), ==, 1);
  g_assert_cmpint(group_of("g3.txt"), ==, 2);
  g_assert_cmpint(group_of("g4.txt"), ==, 3);

  /* "to the side": the next group, or from the last one the one before it */
  app.editors.active = first;
  g_assert_true(side_group(&app) == right);
  app.editors.active = below;
  g_assert_true(side_group(&app) == third);

  /* g2's group goes with its last tab: the other side of its split takes the split's place */
  remove_tab(named_tab("g2.txt"));
  run_until(groups_are, GINT_TO_POINTER(3));
  assert_shape("h(,g,v(,g,g))");
  g_assert_cmpint(group_of("g3.txt"), ==, 1);

  /* the session keeps the tree and each group's tabs */
  session_save(&app);
  close_everything();
  g_assert_cmpint(group_count(&app), ==, 1);
  session_restore_tabs(&app);
  run_for(100);
  g_assert_cmpint(group_count(&app), ==, 3);
  assert_shape("h(,g,v(,g,g))");
  g_assert_cmpint(group_of("g1.txt"), ==, 0);
  g_assert_cmpint(group_of("g3.txt"), ==, 1);
  g_assert_cmpint(group_of("g4.txt"), ==, 2);

  /* Ctrl+\ splits the active group; pressed again in the new (empty) group, it closes it */
  focus_group(&app, group_nth(&app, 0));
  run_command(&app, "Split Editor");
  g_assert_cmpint(group_count(&app), ==, 4);
  g_assert_cmpint(group_index(&app, app.editors.active), ==, 1);
  run_command(&app, "Split Editor");
  g_assert_cmpint(group_count(&app), ==, 3);

  /* Close Editor Group: its tabs go to the other side of its split */
  close_group(tab_group(named_tab("g4.txt")));
  g_assert_cmpint(group_count(&app), ==, 2);
  g_assert_cmpint(group_of("g4.txt"), ==, 1);
  join_groups(&app);
  g_assert_cmpint(group_count(&app), ==, 1);
  g_assert_cmpint(tab_count(&app), ==, 3);
  close_everything();

  /* layouts that are not one change nothing */
  g_assert_false(set_groups_layout(&app, 0, "h(500,g"));
  g_assert_false(set_groups_layout(&app, 0, "h(500,g,g)x"));
  g_assert_false(set_groups_layout(&app, 0, "h(0,g,g)"));
  g_assert_false(set_groups_layout(&app, 0, "x"));
  g_assert_cmpint(group_count(&app), ==, 1);
  g_assert_true(set_groups_layout(&app, 0, "v(250,g,h(500,g,g))"));
  g_assert_cmpint(group_count(&app), ==, 3);
  prune_empty_groups(&app, 0); /* one always stays */
  g_assert_cmpint(group_count(&app), ==, 1);
  session_save(&app);
}

/* The drop markers: the cross over a group (its side squares only when the group has room), the edge
 * squares, and the space each would give the tab. */
static void test_drop_markers(void)
{
  graphene_rect_t group = GRAPHENE_RECT_INIT(0, 0, 400, 300), area = GRAPHENE_RECT_INIT(0, 0, 800, 600), out;
  graphene_rect_t small = GRAPHENE_RECT_INIT(0, 0, 100, 100);
  DropMarkers markers;

  drop_markers_place(&markers, &group, &area, TRUE, TRUE);
  g_assert_cmpint(drop_marker_at(&markers, 200, 150), ==, DROP_CENTER);
  g_assert_cmpint(drop_marker_at(&markers, 200 - 42, 150), ==, DROP_LEFT);
  g_assert_cmpint(drop_marker_at(&markers, 200 + 42, 150), ==, DROP_RIGHT);
  g_assert_cmpint(drop_marker_at(&markers, 200, 150 - 42), ==, DROP_TOP);
  g_assert_cmpint(drop_marker_at(&markers, 200, 150 + 42), ==, DROP_BOTTOM);
  g_assert_cmpint(drop_marker_at(&markers, 10 + 18, 300), ==, DROP_EDGE_LEFT);
  g_assert_cmpint(drop_marker_at(&markers, 400, 600 - 10 - 18), ==, DROP_EDGE_BOTTOM);
  g_assert_cmpint(drop_marker_at(&markers, 5, 5), ==, DROP_NONE);
  drop_zone_preview(DROP_RIGHT, &group, &area, &out);
  g_assert_true(graphene_rect_equal(&out, &GRAPHENE_RECT_INIT(200, 0, 200, 300)));
  drop_zone_preview(DROP_EDGE_BOTTOM, &group, &area, &out);
  g_assert_cmpfloat_with_epsilon(out.origin.y, 400, 0.01);
  g_assert_cmpfloat_with_epsilon(out.size.height, 200, 0.01);

  drop_markers_place(&markers, &small, &area, TRUE, FALSE); /* no room for the sides, no edges */
  g_assert_true(markers.shown[DROP_CENTER]);
  g_assert_false(markers.shown[DROP_LEFT]);
  g_assert_false(markers.shown[DROP_EDGE_LEFT]);
  drop_markers_place(&markers, &group, &area, FALSE, TRUE); /* the group's only tab: nothing to split off */
  g_assert_false(markers.shown[DROP_RIGHT]);
  g_assert_true(markers.shown[DROP_EDGE_RIGHT]);
}

/* A group laid out with room for the markers' cross. */
static gboolean has_room(gconstpointer widget)
{
  return gtk_widget_get_width((GtkWidget *)widget) > 150 && gtk_widget_get_height((GtkWidget *)widget) > 150;
}

/* A tab dropped on a marker: on a side square it gets a new group there; its own group's sides do not
 * show while it is that group's only tab. */
static void test_drop_split(void)
{
  GtkWidget *view = app.editors.view;
  graphene_rect_t room;
  double x, y;

  gtk_widget_set_size_request(view, 600, 400); /* the tests before may leave the side panels wide */
  open_kept("d1.txt");
  open_kept("d2.txt");
  run_until(has_room, tab_group_widget(window_first_group(&app, 0)));
  g_assert_true(gtk_widget_compute_bounds(tab_group_widget(window_first_group(&app, 0)), view, &room));
  g_assert_cmpint(drop_view_hover(view, named_tab("d2.txt"), room.origin.x + room.size.width / 2,
                                  room.origin.y + room.size.height / 2),
                  ==, DROP_CENTER);
  g_assert_true(drop_view_marker(view, DROP_RIGHT, &x, &y));
  g_assert_cmpint(drop_view_hover(view, named_tab("d2.txt"), x, y), ==, DROP_RIGHT);
  g_assert_true(drop_view_drop(view, named_tab("d2.txt"), x, y));
  run_for(50);
  g_assert_cmpint(group_count(&app), ==, 2);
  assert_shape("h(,g,g)");
  g_assert_cmpint(group_of("d2.txt"), ==, 1);
  g_assert_true(current_tab(&app) == named_tab("d2.txt"));

  GtkNotebook *side = tab_group(named_tab("d2.txt"));
  run_until(has_room, tab_group_widget(side));
  g_assert_true(gtk_widget_compute_bounds(tab_group_widget(side), view, &room));
  drop_view_hover(view, named_tab("d2.txt"), room.origin.x + room.size.width / 2, room.origin.y + room.size.height / 2);
  g_assert_false(drop_view_marker(view, DROP_LEFT, &x, &y)); /* alone in its group */
  g_assert_true(drop_view_marker(view, DROP_CENTER, &x, &y));
  drop_view_leave(view);
  /* not on a marker (nor a strip): nothing happens */
  g_assert_false(drop_view_drop(view, named_tab("d1.txt"), room.origin.x + room.size.width * 0.75,
                                room.origin.y + room.size.height - 15));
  g_assert_cmpint(group_count(&app), ==, 2);

  /* d1 dropped on the middle of d2's group joins it; its own group goes */
  g_assert_true(drop_view_drop(view, named_tab("d1.txt"), room.origin.x + room.size.width / 2,
                               room.origin.y + room.size.height / 2));
  run_until(groups_are, GINT_TO_POINTER(1));
  g_assert_cmpint(gtk_notebook_get_n_pages(window_first_group(&app, 0)), ==, 2);
  gtk_widget_set_size_request(view, -1, -1);
  close_everything();
}

/* The tab names in a group's strip, in order: "a.txt b.txt". */
static char *strip_names(int group)
{
  GtkWidget *strip = gtk_widget_get_parent(tab_nth(&app, 0)->item);
  GString *text = g_string_new(NULL);

  for (int i = 0; i < tab_count(&app); i++)
    if (group_index(&app, tab_group(tab_nth(&app, i))) == group)
      strip = gtk_widget_get_parent(tab_nth(&app, i)->item);
  for (GtkWidget *w = gtk_widget_get_first_child(strip); w; w = gtk_widget_get_next_sibling(w)) {
    Tab *tab = NULL;
    for (int i = 0; i < tab_count(&app); i++)
      if (tab_nth(&app, i)->item == w)
        tab = tab_nth(&app, i);
    char *name = g_path_get_basename(tab->path);
    g_string_append_printf(text, "%s%s%s", text->len ? " " : "", name,
                           gtk_widget_get_state_flags(w) & GTK_STATE_FLAG_CHECKED ? "!" : "");
    g_free(name);
  }
  return g_string_free(text, FALSE);
}

typedef struct {
  int group;
  const char *want;
} Strip;

static gboolean strip_is(gconstpointer data)
{
  const Strip *strip = data;
  char *now = strip_names(strip->group);
  gboolean same = g_strcmp0(now, strip->want) == 0;

  g_free(now);
  return same;
}

/* The strip shows want, once its updates have run (the main loop may be slow under load). */
static void assert_strip(int group, const char *want)
{
  Strip strip = { group, want };
  char *now;

  run_until(strip_is, &strip);
  now = strip_names(group);
  g_assert_cmpstr(now, ==, want);
  g_free(now);
}

static gboolean laid_out(gconstpointer item)
{
  return gtk_widget_get_width((GtkWidget *)item) > 30;
}

/* Each group's tab strip follows its tabs: their order, the current one ("!"), a tab moved to the
 * other group or dropped among the tabs, a comparison (one tab). */
static void test_tab_strip(void)
{
  open_kept("s1.txt");
  open_kept("s2.txt");
  open_kept("s3.txt");
  assert_strip(0, "s1.txt s2.txt s3.txt!");
  select_tab(tab_nth(&app, 0));
  run_for(20);
  assert_strip(0, "s1.txt! s2.txt s3.txt");

  /* s3 dropped before s1 in the same strip (through the drop markers' view) */
  GtkWidget *strip = gtk_widget_get_parent(tab_nth(&app, 0)->item);
  for (GtkWidget *w = gtk_widget_get_first_child(strip); w; w = gtk_widget_get_next_sibling(w))
    run_until(laid_out, w); /* the drop is placed by the tabs' places */
  graphene_point_t at;      /* on s1's left edge, wherever the strip is scrolled to (s3, the last opened) */
  GtkWidget *first = gtk_widget_get_first_child(strip);
  g_assert_true(gtk_widget_compute_point(first, app.editors.view,
                                         &GRAPHENE_POINT_INIT(1, gtk_widget_get_height(first) / 2.0), &at));
  g_assert_cmpint(drop_view_hover(app.editors.view, tab_nth(&app, 2), at.x, at.y), ==, DROP_STRIP);
  g_assert_true(drop_view_drop(app.editors.view, tab_nth(&app, 2), at.x, at.y));
  run_for(20);
  assert_strip(0, "s3.txt! s1.txt s2.txt");
  assert_tabs("s3.txt s1.txt s2.txt");

  move_tab(tab_nth(&app, 1), split_group(window_first_group(&app, 0), SPLIT_RIGHT)); /* s1 to the right */
  run_for(20);
  assert_strip(0, "s3.txt! s2.txt");
  assert_strip(1, "s1.txt!");
  close_everything();
}

/* The right-click menu shown on widget. */
static GtkPopoverMenu *shown_menu(GtkWidget *widget)
{
  GtkWidget *popover = NULL;

  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER_MENU(child))
      popover = child;
  g_assert_nonnull(popover);
  return GTK_POPOVER_MENU(popover);
}

/* The action of the item labelled label in the menu shown on widget, or NULL (free it). */
static char *menu_action(GtkWidget *widget, const char *label)
{
  GMenuModel *model = gtk_popover_menu_get_menu_model(shown_menu(widget));
  char *action = NULL;

  for (int s = 0; s < g_menu_model_get_n_items(model) && !action; s++) {
    GMenuModel *section = g_menu_model_get_item_link(model, s, G_MENU_LINK_SECTION);
    for (int i = 0; i < g_menu_model_get_n_items(section) && !action; i++) {
      char *text = NULL;
      if (g_menu_model_get_item_attribute(section, i, G_MENU_ATTRIBUTE_LABEL, "s", &text) && !g_strcmp0(text, label))
        g_menu_model_get_item_attribute(section, i, G_MENU_ATTRIBUTE_ACTION, "s", &action);
      g_free(text);
    }
    g_object_unref(section);
  }
  return action;
}

/* Whether widget holds no right-click menu any more (it went once it closed and its item ran). */
static gboolean menu_shown(gconstpointer widget)
{
  for (GtkWidget *child = gtk_widget_get_first_child((GtkWidget *)widget); child;
       child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER_MENU(child) && gtk_widget_get_visible(child))
      return TRUE;
  return FALSE;
}

static gboolean menu_gone(gconstpointer widget)
{
  for (GtkWidget *child = gtk_widget_get_first_child((GtkWidget *)widget); child;
       child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER_MENU(child))
      return FALSE;
  return TRUE;
}

/* Chooses the item labelled label in the right-click menu shown on widget, as a click would. The item
 * runs once the menu has closed, in an idle: waited for (a fixed 20 ms was too short on a busy CI
 * machine). */
static void choose_menu_item(GtkWidget *widget, const char *label)
{
  char *action = menu_action(widget, label);

  g_assert_nonnull(action);
  g_assert_true(gtk_widget_activate_action(widget, action, NULL));
  g_free(action);
  gtk_popover_popdown(GTK_POPOVER(shown_menu(widget)));
  run_until(menu_gone, widget);
  g_assert_true(menu_gone(widget));
  run_for(20);
}

static void count_run(gpointer data)
{
  (*(int *)data)++;
}

static int menu_freed;

static void count_free(gpointer data G_GNUC_UNUSED)
{
  menu_freed++;
}

static void on_clipboard_text(GObject *clipboard, GAsyncResult *result, gpointer data)
{
  char **text = data;

  *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(clipboard), result, NULL);
  if (!*text)
    *text = g_strdup("");
}

static gboolean has_text(gconstpointer text)
{
  return *(char *const *)text != NULL;
}

/* The clipboard's text (to free). */
static char *clipboard_text(void)
{
  char *text = NULL;

  gdk_clipboard_read_text_async(gdk_display_get_clipboard(gdk_display_get_default()), NULL, on_clipboard_text, &text);
  run_until(has_text, &text);
  return text;
}

/* A right-click menu runs the chosen item once it closed and frees its data, chosen or not; a
 * tab's menu closes the tabs right of it, moves a tab to the other group, and previews a Markdown
 * file (only a Markdown file). */
static void test_context_menus(void)
{
  int ran = 0;
  MenuItem items[] = { { "First", count_run }, { NULL, NULL }, { "Second", count_run } };

  open_kept("m1.txt");
  open_kept("m2.txt");
  open_kept("m3.txt");
  run_for(20);
  GtkWidget *widget = tab_nth(&app, 0)->item;

  menu_freed = 0;
  context_menu(widget, 1, 1, items, G_N_ELEMENTS(items), &ran, count_free);
  choose_menu_item(widget, "Second");
  g_assert_cmpint(ran, ==, 1);
  g_assert_cmpint(menu_freed, ==, 1);
  context_menu(widget, 1, 1, items, G_N_ELEMENTS(items), &ran, count_free);
  run_until(menu_shown, widget); /* it shows in an idle, after GTK's lines between its sections */
  g_assert_true(menu_shown(widget));
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER_MENU(child))
      gtk_popover_popdown(GTK_POPOVER(child)); /* closed without a choice */
  run_until(menu_gone, widget);
  g_assert_cmpint(ran, ==, 1);
  g_assert_cmpint(menu_freed, ==, 2);

  /* a list whose menu was opened empties (its popover is a child too: remove_all never ended) */
  GtkWidget *window = gtk_window_new();
  GtkListBox *list = GTK_LIST_BOX(gtk_list_box_new());
  gtk_window_set_child(GTK_WINDOW(window), GTK_WIDGET(list));
  gtk_list_box_append(list, gtk_label_new("row"));
  gtk_window_present(GTK_WINDOW(window));
  run_for(20);
  context_menu(GTK_WIDGET(list), 1, 1, items, G_N_ELEMENTS(items), &ran, count_free);
  context_menu_clear_list(list);
  g_assert_null(gtk_list_box_get_row_at_index(list, 0));
  gtk_popover_popdown(GTK_POPOVER(shown_menu(GTK_WIDGET(list))));
  run_until(menu_gone, list);

  /* its widget left the window before the menu showed (a tab closed right after the click): the menu
   * goes as if closed, never shown outside a window */
  GtkWidget *label = g_object_ref(gtk_label_new("gone"));
  gtk_window_set_child(GTK_WINDOW(window), label);
  run_for(20);
  context_menu(label, 1, 1, items, G_N_ELEMENTS(items), &ran, count_free);
  menu_freed = 0; /* (the list's menu, if still waiting for its idle, went just now) */
  gtk_window_set_child(GTK_WINDOW(window), NULL);
  run_until(menu_gone, label);
  g_assert_true(menu_gone(label));
  g_assert_cmpint(menu_freed, ==, 1);
  g_object_unref(label);
  gtk_window_destroy(GTK_WINDOW(window));

  tab_menu(tab_nth(&app, 0), widget, 1, 1);
  choose_menu_item(widget, "Close to the Right");
  assert_tabs("m1.txt");

  open_kept("m2.txt");
  run_for(20);
  widget = tab_nth(&app, 1)->item;
  tab_menu(tab_nth(&app, 1), widget, 1, 1);
  choose_menu_item(widget, "Move to Other Group");
  assert_strip(0, "m1.txt!");
  assert_strip(1, "m2.txt!");
  close_everything();

  /* "Open Preview" on a Markdown file's tab only */
  open_kept("m1.txt");
  open_kept("notes.md");
  run_for(20);
  widget = tab_nth(&app, 0)->item;
  tab_menu(tab_nth(&app, 0), widget, 1, 1);
  char *none = menu_action(widget, "Open Preview");
  g_assert_null(none);
  gtk_popover_popdown(GTK_POPOVER(shown_menu(widget)));
  run_for(20);
  widget = tab_nth(&app, 1)->item;
  tab_menu(tab_nth(&app, 1), widget, 1, 1);
  choose_menu_item(widget, "Open Preview");
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_PREVIEW);
  g_assert_true(g_str_has_suffix(current_tab(&app)->path, "notes.md"));
  close_everything();

  /* "Open in Browser" on an HTML file's tab only (not chosen here: it would start the browser) */
  char *page = file("page.html");
  g_assert_true(g_file_set_contents(page, "<p>page</p>\n", -1, NULL));
  open_kept("m1.txt");
  open_kept("page.html");
  run_for(20);
  widget = tab_nth(&app, 0)->item;
  tab_menu(tab_nth(&app, 0), widget, 1, 1);
  none = menu_action(widget, "Open in Browser");
  g_assert_null(none);
  gtk_popover_popdown(GTK_POPOVER(shown_menu(widget)));
  run_for(20);
  widget = tab_nth(&app, 1)->item;
  tab_menu(tab_nth(&app, 1), widget, 1, 1);
  char *browser = menu_action(widget, "Open in Browser");
  g_assert_nonnull(browser);
  g_free(browser);
  gtk_popover_popdown(GTK_POPOVER(shown_menu(widget)));
  run_for(20);
  close_everything();
  g_unlink(page);
  g_free(page);

  /* "Copy Relative Path": from the project's folder; the whole path when no project is open */
  open_kept("m1.txt");
  run_for(20);
  widget = tab_nth(&app, 0)->item;
  tab_menu(tab_nth(&app, 0), widget, 1, 1);
  choose_menu_item(widget, "Copy Relative Path");
  char *copied = clipboard_text();
  g_assert_cmpstr(copied, ==, "m1.txt");
  g_free(copied);
  char *root = g_steal_pointer(&app.project.root);
  tab_menu(tab_nth(&app, 0), widget, 1, 1);
  choose_menu_item(widget, "Copy Relative Path");
  copied = clipboard_text();
  g_assert_cmpstr(copied, ==, tab_nth(&app, 0)->path);
  g_free(copied);
  app.project.root = root;
  close_everything();
}

static gboolean current_is(gconstpointer name)
{
  Tab *tab = current_tab(&app);

  return tab && g_str_has_suffix(tab->path, name);
}

/* Alt+O goes from a source file to its header and back (clangd, else the file beside it). */
static void test_switch_source_header(void)
{
  g_free(file("pair.h"));
  open_kept("pair.c");
  switch_source_header(current_tab(&app));
  run_until(current_is, "/pair.h");
  switch_source_header(current_tab(&app));
  run_until(current_is, "/pair.c");
  g_assert_true(current_is("/pair.c"));
  close_everything();
}

/* The Open Tabs list at the top of the Files panel (its first child). */
static GtkListBox *open_tabs_list(void)
{
  GtkWidget *section = gtk_widget_get_first_child(app.files);
  GtkWidget *scrolled = gtk_widget_get_last_child(section);

  return GTK_LIST_BOX(gtk_widget_get_first_child(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scrolled))));
}

static int list_rows(GtkListBox *list)
{
  int n = 0;

  while (gtk_list_box_get_row_at_index(list, n))
    n++;
  return n;
}

/* Whether every tab row of the list is a tab open now: rows left from before a refill may hold closed ones. */
static gboolean rows_are_open_tabs(GtkListBox *list)
{
  GtkListBoxRow *row;

  for (int i = 0; (row = gtk_list_box_get_row_at_index(list, i)); i++) {
    Tab *tab = g_object_get_data(G_OBJECT(row), "t-code-tab");
    gboolean open = tab == NULL; /* a group heading */
    for (int j = 0; j < tab_count(&app) && !open; j++)
      open = tab_nth(&app, j) == tab;
    if (!open)
      return FALSE;
  }
  return TRUE;
}

/* Runs the main loop until the list has n rows of open tabs (it refills on idle) or 5 seconds pass. */
static void wait_rows(GtkListBox *list, int n)
{
  gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;

  while ((list_rows(list) != n || !rows_are_open_tabs(list)) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  run_for(20);
}

/* Open Tabs lists every group's tabs (with group headings once two groups have tabs), the current
 * one selected; a click shows a tab; it folds, and the session keeps that. */
static void test_open_tabs(void)
{
  GtkListBox *list = open_tabs_list();
  GtkListBoxRow *row;

  open_kept("o1.txt");
  open_kept("o2.txt");
  wait_rows(list, 2);
  g_assert_cmpint(list_rows(list), ==, 2);
  g_assert_true(gtk_list_box_get_selected_row(list) == gtk_list_box_get_row_at_index(list, 1)); /* o2 */

  row = gtk_list_box_get_row_at_index(list, 0);
  g_signal_emit_by_name(list, "row-activated", row);
  for (int i = 0; i < 100 && current_tab(&app) != tab_nth(&app, 0); i++)
    run_for(50);
  g_assert_true(current_tab(&app) == tab_nth(&app, 0)); /* o1 */

  move_tab(tab_nth(&app, 1), split_group(window_first_group(&app, 0), SPLIT_RIGHT));
  wait_rows(list, 4);
  g_assert_cmpint(list_rows(list), ==, 4); /* GROUP 1, o1, GROUP 2, o2 */

  open_tabs_show(FALSE);
  g_assert_false(open_tabs_shown());
  session_save(&app);
  open_tabs_show(TRUE);
  session_apply_window(&app); /* as saved: folded */
  g_assert_false(open_tabs_shown());
  open_tabs_show(TRUE);
  session_save(&app);
  close_everything();
  wait_rows(list, 0);
  g_assert_cmpint(list_rows(list), ==, 0);
}

/* The picker's entry key controller (the arrows go through it). */
static GtkEventController *picker_keys(GtkWidget *entry)
{
  GListModel *controllers = gtk_widget_observe_controllers(entry);
  GtkEventController *keys = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !keys; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
      keys = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  return keys;
}

static GtkWidget *focused_entry(void)
{
  GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(app.window));

  return focus ? gtk_widget_get_ancestor(focus, GTK_TYPE_SEARCH_ENTRY) : NULL;
}

static gboolean entry_focused(gconstpointer data G_GNUC_UNUSED)
{
  return focused_entry() != NULL;
}

/* The picker's first row's label, NULL when it has none. */
static const char *first_row_label(GtkListBox *list)
{
  GtkListBoxRow *row = gtk_list_box_get_row_at_index(list, 0);
  GtkWidget *label = row ? find_widget(GTK_WIDGET(row), GTK_TYPE_LABEL, NULL, NULL) : NULL;

  return label ? gtk_label_get_text(GTK_LABEL(label)) : NULL;
}

/* The search bar has been laid out at the width it asks for now: a width it wanted earlier can still be
 * its allocation for a frame or two after the window's size settles. */
static gboolean search_bar_settled(gconstpointer bar)
{
  int natural = 0;

  gtk_widget_measure(GTK_WIDGET(bar), GTK_ORIENTATION_HORIZONTAL, -1, NULL, &natural, NULL, NULL);
  return gtk_widget_get_mapped(GTK_WIDGET(bar)) && gtk_widget_get_width(GTK_WIDGET(bar)) > 0 &&
         gtk_widget_get_width(GTK_WIDGET(bar)) <= natural;
}

/* The title bar's search, a third of the window wide, opens Go to File as its own dropdown; '#' first
 * finds commands, and Ctrl+Shift+P opens it with "# " typed. Enter on a command runs it. With the bar
 * off, the same picker opens over the window's content. */
static void test_search_bar(void)
{
  GtkWidget *entry, *bar = app.layout.search_bar, *popover = NULL;
  GtkListBox *list;
  GListModel *controllers = gtk_widget_observe_controllers(bar);
  GtkEventController *click = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !click; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller))
      click = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  for (GtkWidget *child = gtk_widget_get_first_child(bar); child; child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER(child))
      popover = child;

  /* the bar is the picker's entry, empty, a third of the window wide */
  run_for(100); /* its size after the window's */
  run_until(search_bar_settled, bar);
  g_assert_true(gtk_widget_get_visible(bar));
  entry = find_widget(bar, GTK_TYPE_SEARCH_ENTRY, NULL, NULL);
  g_assert_nonnull(entry);
  g_assert_nonnull(popover);
  g_assert_nonnull(click);
  list = GTK_LIST_BOX(find_widget(popover, GTK_TYPE_LIST_BOX, NULL, NULL));
  g_assert_nonnull(list);
  int width = gtk_widget_get_width(GTK_WIDGET(app.window)), bar_width = gtk_widget_get_width(bar);
  g_assert_cmpint(bar_width, <=, width / 3); /* a third at most, its border included */
  g_assert_cmpint(bar_width, >=, 160 - 2);   /* (the width here is without it) */
  /* only its natural width follows the window: its minimum stays small, so the window's does not grow
   * with it and the window can still be tiled to half the screen */
  int bar_min = 0, bar_natural = 0;
  gtk_widget_measure(bar, GTK_ORIENTATION_HORIZONTAL, -1, &bar_min, &bar_natural, NULL, NULL);
  g_assert_cmpint(bar_min, <=, 160 + 2); /* its border included */
  g_assert_cmpint(bar_natural, >=, bar_width);
  graphene_rect_t box, menus;
  g_assert_true(gtk_widget_compute_bounds(bar, GTK_WIDGET(app.window), &box));
  g_assert_true(gtk_widget_compute_bounds(app.layout.menu_bar, GTK_WIDGET(app.window), &menus));
  g_assert_cmpfloat(box.origin.x, >=, menus.origin.x + menus.size.width); /* beside the menus */
  g_assert_true(gtk_widget_compute_bounds(app.layout.side_buttons[0], GTK_WIDGET(app.window), &menus));
  g_assert_cmpfloat(box.origin.x + box.size.width, <=, menus.origin.x); /* and the buttons */

  /* a click: Go to File, typed into the bar, the results dropping down from it as wide as it */
  g_signal_emit_by_name(click, "pressed", 1, 10.0, 10.0);
  run_for(100);
  g_assert_true(focused_entry() == entry);
  g_assert_true(gtk_widget_get_visible(popover));
  g_assert_true(gtk_widget_has_css_class(bar, "open"));
  g_assert_cmpint(gtk_widget_get_width(gtk_popover_get_child(GTK_POPOVER(popover))), ==, bar_width - 8);
  g_signal_emit_by_name(entry, "stop-search");
  run_for(50);
  g_assert_false(gtk_widget_get_visible(popover));
  g_assert_false(gtk_widget_has_css_class(bar, "open"));

  /* a click anywhere else in the window closes it; one on the bar does not */
  GtkEventController *window_click = NULL;
  controllers = gtk_widget_observe_controllers(GTK_WIDGET(app.window));
  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller) &&
        gtk_event_controller_get_propagation_phase(GTK_EVENT_CONTROLLER(controller)) == GTK_PHASE_CAPTURE &&
        gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(controller)) == 0)
      window_click = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(window_click);
  graphene_point_t in_bar;
  g_assert_true(gtk_widget_compute_point(bar, GTK_WIDGET(app.window), &GRAPHENE_POINT_INIT(10, 10), &in_bar));
  run_command(&app, "Go to File…");
  run_for(50);
  g_signal_emit_by_name(window_click, "pressed", 1, (double)in_bar.x, (double)in_bar.y);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(popover));
  g_signal_emit_by_name(window_click, "pressed", 1, (double)width / 2, 400.0); /* the editors */
  run_for(50);
  g_assert_false(gtk_widget_get_visible(popover));
  g_assert_false(gtk_widget_has_css_class(bar, "open"));

  /* the bar off: the picker over the content, with its own entry */
  app.settings.search_bar = FALSE;
  apply_interface(&app);
  run_command(&app, "Go to File…");
  run_for(50);
  g_assert_false(gtk_widget_is_ancestor(focused_entry(), bar));
  g_assert_true(gtk_widget_get_ancestor(GTK_WIDGET(list), GTK_TYPE_POPOVER) == NULL);
  g_signal_emit_by_name(focused_entry(), "stop-search");
  run_for(50);
  app.settings.search_bar = TRUE;
  apply_interface(&app);
  run_for(50);
  g_assert_true(gtk_widget_is_ancestor(entry, bar));

  run_command(&app, "Command Palette…");
  run_for(50);
  entry = focused_entry();
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "# ");
  g_assert_cmpint(gtk_editable_get_position(GTK_EDITABLE(entry)), ==, 2); /* typing goes after it */
  g_assert_cmpstr(first_row_label(list), ==, "Save");                     /* the table's order */

  gtk_editable_set_text(GTK_EDITABLE(entry), "#toggle line comment");
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_cmpstr(first_row_label(list), ==, "Toggle Line Comment");
  gtk_editable_set_text(GTK_EDITABLE(entry), "# toggle line comment"); /* spaces after '#' are not searched */
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_cmpstr(first_row_label(list), ==, "Toggle Line Comment");

  gtk_editable_set_text(GTK_EDITABLE(entry), "toggle line comment"); /* without '#': files, none of them */
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_null(first_row_label(list));

  gtk_editable_set_text(GTK_EDITABLE(entry), "#Command Palette");
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_cmpstr(first_row_label(list), ==, "Command Palette…");
  g_signal_emit_by_name(entry, "activate"); /* runs it: the palette opens again, "# " typed */
  run_for(50);
  entry = focused_entry();
  g_assert_nonnull(entry);
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "# ");
  g_signal_emit_by_name(entry, "stop-search");
  run_for(50);
}

/* "Preferences: Color Theme": the arrows show each theme at once, unsaved; Escape goes back to the
 * saved one, Enter keeps the one shown. */
static void test_theme_preview(void)
{
  char *saved = g_strdup(app.settings.color_theme);
  gboolean handled = FALSE;
  GtkWidget *entry;

  color_theme_pick(&app);
  run_until(entry_focused, NULL); /* the first window takes a moment to have the focus */
  entry = focused_entry();
  g_assert_nonnull(entry);
  g_signal_emit_by_name(picker_keys(entry), "key-pressed", GDK_KEY_Down, 0, 0, &handled);
  run_for(50);
  g_assert_true(handled);
  g_assert_cmpstr(palette_id(), !=, saved);             /* the second theme, shown */
  g_assert_cmpstr(app.settings.color_theme, ==, saved); /* not saved */
  g_signal_emit_by_name(entry, "stop-search");          /* Escape */
  run_for(50);
  g_assert_cmpstr(palette_id(), ==, saved);

  color_theme_pick(&app);
  run_for(50);
  entry = focused_entry();
  g_signal_emit_by_name(picker_keys(entry), "key-pressed", GDK_KEY_Down, 0, 0, &handled);
  g_signal_emit_by_name(entry, "activate"); /* Enter */
  run_for(50);
  g_assert_cmpstr(app.settings.color_theme, ==, palette_id());
  g_assert_cmpstr(palette_id(), !=, saved);

  g_set_str(&app.settings.color_theme, saved); /* back, for the other tests */
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* A plugin's "styles" folder: each style scheme in it is a color theme, its panels worked out from the
 * scheme's colors and its metadata, its editors using the scheme itself; it goes with the folder. */
static void test_plugin_themes(void)
{
  static const char scheme[] =
      "<?xml version=\"1.0\"?>\n"
      "<style-scheme id=\"test-oak\" name=\"Test Oak\" version=\"1.0\">\n"
      "  <metadata><property name=\"t-code-accent\">#ff8800</property>\n"
      "    <property name=\"t-code-terminal\">#000001 #000002 #000003 #000004 #000005 #000006 #000007 #000008\n"
      "      #000009 #00000a #00000b #00000c #00000d #00000e #00000f #000010</property>\n"
      "    <property name=\"t-code-link\">#123456</property></metadata>\n"
      "  <style name=\"text\" foreground=\"#e0d0c0\" background=\"#302010\"/>\n"
      "  <style name=\"selection\" background=\"#605040\"/>\n"
      "  <style name=\"def:comment\" foreground=\"#889988\"/>\n"
      "  <style name=\"def:keyword\" foreground=\"#cc6633\"/>\n"
      "</style-scheme>\n";
  char *saved = g_strdup(app.settings.color_theme), *dir = g_dir_make_tmp("tcode-styles-XXXXXX", NULL);
  char *file = g_build_filename(dir, "oak.xml", NULL);
  const char *dirs[] = { dir, NULL };
  int built_in = palette_count();

  g_assert_true(g_file_set_contents(file, scheme, -1, NULL));
  g_assert_false(palette_set_styles(dirs, saved)); /* nothing shown changes */
  g_assert_cmpint(palette_count(), ==, built_in + 1);
  g_assert_cmpstr(palette_nth_id(built_in), ==, "test-oak");
  g_assert_cmpstr(palette_nth_name(built_in), ==, "Test Oak");

  color_theme_apply(&app, "test-oak");
  g_assert_cmpstr(palette_id(), ==, "test-oak");
  g_assert_false(palette_light());
  g_assert_cmpstr(palette_hex(PAL_PANEL), ==, "#302010");
  g_assert_cmpstr(palette_hex(PAL_FG), ==, "#e0d0c0");
  g_assert_cmpstr(palette_hex(PAL_ACCENT), ==, "#ff8800");           /* t-code-accent */
  g_assert_cmpstr(palette_hex(PAL_LINK), ==, "#123456");             /* t-code-<color> */
  g_assert_cmpstr(palette_hex(PAL_EDITOR_SELECTION), ==, "#605040"); /* the scheme's selection */
  g_assert_cmpstr(palette_hex(PAL_COMMENT), ==, "#889988");
  g_assert_cmpstr(palette_hex(PAL_CONTROL), ==, "#cc6633"); /* def:statement falls back to def:keyword */
  g_assert_cmpstr(palette_hex(PAL_STRING), ==, "#e0d0c0");  /* not set: the text's */
  g_assert_cmpfloat_with_epsilon(palette_terminal()[15].blue, 16 / 255.0, 0.001);
  g_assert_cmpstr(gtk_source_style_scheme_get_id(palette_scheme(&app)), ==, "test-oak");

  g_assert_true(palette_set_styles(dirs, saved)); /* a plugin's theme is shown: maybe changed */
  g_assert_cmpstr(palette_id(), ==, "test-oak");
  g_assert_true(palette_set_styles(NULL, saved)); /* the plugin went */
  g_assert_cmpint(palette_count(), ==, built_in);
  g_assert_cmpstr(palette_id(), ==, "dark-classic");
  color_theme_apply(&app, saved);

  g_unlink(file);
  g_rmdir(dir);
  g_free(file);
  g_free(dir);
  g_free(saved);
}

/* What a Build or Run command prints, run by sh as the shell would; on Windows it is a cmd script
 * (batch.c), run by cmd from a file. */
static char *shell_output(const char *command)
{
#ifdef G_OS_WIN32
  if (g_str_has_prefix(command, "@echo off")) {
    char *script = g_strdup_printf("%s/test-run.cmd", g_get_user_runtime_dir()), *text = NULL;
    char *cmd[] = { "cmd", "/d", "/c", g_strdelimit(g_strdup(script), "/", '\\'), NULL };

    g_assert_true(g_file_set_contents(script, command, -1, NULL));
    g_assert_true(g_spawn_sync(NULL, cmd, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &text,
                               NULL, NULL, NULL));
    char **lines = g_strsplit(text, "\r\n", -1);
    g_free(text);
    text = g_strjoinv("\n", lines);
    g_strfreev(lines);
    g_unlink(script);
    g_free(cmd[3]);
    g_free(script);
    return text;
  }
#endif
  char *argv[] = { "sh", "-c", (char *)command, NULL }, *out = NULL;

  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL,
                             NULL, NULL));
  return out;
}

static char *command_for(const char *path, gboolean and_run)
{
  open_file(&app, path);
  run_for(200);
  return project_command(&app, and_run);
}

static char *test_command_for(const char *path)
{
  open_file(&app, path);
  run_for(200);
  return project_test_command(&app);
}

/* The Memory View's dump: eight bytes a line with their address and characters, and the bytes that
 * changed since the last pause under it. */
static void test_memory_dump(void)
{
  const guchar now[10] = { 'h', 'i', 0, 0, 6, 0, 0, 0, 0xff, 'z' },
               before[10] = { 'h', 'i', 0, 0, 5, 0, 0, 0, 0xff, 'z' };
  char *text = memory_dump_text("p", 0x1000, now, sizeof now, before);

  g_assert_cmpstr(text, ==,
                  "p at 0x1000: 10 bytes, read again at each pause\n\n"
                  "0x000000001000  68 69 00 00  06 00 00 00  hi......\n"
                  "0x000000001008  ff 7a                     .z\n"
                  "\nChanged since the last pause:\n"
                  "  0x000000001004  05 -> 06\n");
  g_free(text);
  text = memory_dump_text("p", 0x1000, now, sizeof now, NULL);
  g_assert_null(strstr(text, "Changed"));
  g_free(text);
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo",
                  G_FILE_TEST_EXISTS)) { /* in Turkish, the bytes as they are */
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    text = memory_dump_text("p", 0x1000, now, sizeof now, before);
    g_assert_true(g_str_has_prefix(text, "p, adres 0x1000: 10 bayt, her duraklamada yeniden okunur\n\n"
                                         "0x000000001000  68 69 00 00  06 00 00 00  hi......\n"));
    g_assert_nonnull(strstr(text, "\nSon duraklamadan beri değişenler:\n  0x000000001004  05 -> 06\n"));
    g_free(text);
    i18n_load_file(NULL);
  }

  /* the address a value names: a pointer's, never a struct member's */
  g_assert_cmpuint(memory_value_address("0x7ffd1230"), ==, 0x7ffd1230);
  g_assert_cmpuint(memory_value_address("(int *) 0x5555a0 <arr>"), ==, 0x5555a0);
  g_assert_cmpuint(memory_value_address("{p = 0x5555a0, n = 3}"), ==, 0);
  g_assert_cmpuint(memory_value_address("3"), ==, 0);
  g_assert_cmpuint(memory_value_address(NULL), ==, 0);
}

/* How F5 debugs the current file's project. */
static DebugWay debug_way(void)
{
  DebugPlan plan = project_debug_plan(&app);
  DebugWay way = plan.way;

  debug_plan_clear(&plan);
  return way;
}

/* A script runs with its interpreter (a Python file in a folder with a Makefile too), Build checks
 * its syntax; an executable with "#!" runs itself; C still goes to make. */
static void test_run_scripts(void)
{
  char *dir = g_build_filename(app.project.root, "run scripts", NULL); /* a space: the paths are quoted */
  char *makefile = g_build_filename(dir, "Makefile", NULL), *py = g_build_filename(dir, "it's.py", NULL);
  char *bad = g_build_filename(dir, "bad.py", NULL), *tool = g_build_filename(dir, "tool", NULL);
  char *c = g_build_filename(dir, "main.c", NULL), *command, *out, *summary;

  g_mkdir_with_parents(dir, 0755);
  g_assert_true(g_file_set_contents(makefile, "all:\n\techo made\n", -1, NULL));
  g_assert_true(g_file_set_contents(py, "import os\nprint('ran in', os.path.basename(os.getcwd()))\n", -1, NULL));
  g_assert_true(g_file_set_contents(bad, "def f(:\n", -1, NULL));
  g_assert_true(g_file_set_contents(tool, "#!/bin/sh\necho tool ran\n", -1, NULL));
  g_chmod(tool, 0755);
  g_assert_true(g_file_set_contents(c, "int main(void) { return 0; }\n", -1, NULL));

  command = command_for(py, TRUE);
  DebugPlan plan = project_debug_plan(&app); /* debugpy runs it in its folder, no build */
  g_assert_cmpint(plan.way, ==, DEBUG_PYTHON);
  g_assert_cmpstr(plan.program, ==, py);
  g_assert_null(plan.module);
  g_assert_cmpstr(plan.cwd, ==, dir);
  debug_plan_clear(&plan);
  summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "python3: it's.py");
  g_free(summary);
  if (g_find_program_in_path("python3")) {
    out = shell_output(command);
    g_assert_cmpstr(out, ==, "ran in run scripts\n"); /* in the file's folder */
    g_free(out);
    g_free(command);
    command = project_command(&app, FALSE);
    out = shell_output(command);
    g_assert_cmpstr(out, ==, "t-code: no syntax errors\n");
    g_free(out);
    g_free(command);
    command = command_for(bad, FALSE);
    out = shell_output(command);
    g_assert_cmpstr(out, ==, ""); /* the error goes to stderr */
    g_free(out);
  }
  g_free(command);

#ifndef G_OS_WIN32 /* no executable bit there: a file without an extension is no program */
  command = command_for(tool, TRUE);
  out = shell_output(command);
  g_assert_cmpstr(out, ==, "tool ran\n");
  g_free(out);
  g_free(command);
#endif

  command = command_for(c, TRUE);
  g_assert_cmpint(debug_way(), ==, DEBUG_BUILT);
  g_assert_nonnull(strstr(command, "make"));
  g_free(command);

  close_all_tabs(&app);
  run_for(100);
  for (const char *const *f = (const char *const[]){ makefile, py, bad, tool, c, NULL }; *f; f++)
    g_unlink(*f);
  g_rmdir(dir);
  g_free(c);
  g_free(tool);
  g_free(bad);
  g_free(py);
  g_free(makefile);
  g_free(dir);
}

/* A fake program is a script: Windows runs no "#!" line, so there path.cmd runs it through the program on
 * that line, for what looks programs up by PATHEXT (GLib, Python's which() and subprocess); an sh still
 * finds the script itself. Nothing elsewhere. */
static void add_cmd(const char *path)
{
#ifdef G_OS_WIN32
  char **interpreter = win32_script_argv(path), *name = g_path_get_basename(path);
  GString *line = g_string_new("@");
  for (int i = 0; interpreter && interpreter[i]; i++)
    g_string_append_printf(line, "\"%s\" ", interpreter[i]);
  g_string_append_printf(line, "\"%%~dp0%s\" %%*\r\n", name);
  char *cmd = g_strconcat(path, ".cmd", NULL);
  g_assert_true(g_file_set_contents(cmd, line->str, -1, NULL));
  g_free(cmd);
  g_free(name);
  g_string_free(line, TRUE);
  g_strfreev(interpreter);
#else
  (void)path;
#endif
}

/* Whether GLib finds the program name in the folder bin: on Windows it looks in the system's folders before
 * PATH, so a fake curl in front of PATH still loses to System32's curl.exe. */
static gboolean found_in(const char *bin, const char *name)
{
  char *found = g_find_program_in_path(name);
  gboolean in = found && g_str_has_prefix(found, bin);

  g_free(found);
  return in;
}

/* Writes text to root/name, making its folders (mode: its permissions). */
static char *put(const char *root, const char *name, const char *text, int mode)
{
  return write_at(root, name, text, -1, mode);
}

/* Configured and conventional project test commands run in the integrated shell's working tree. */
static void test_run_tests(void)
{
#ifdef G_OS_WIN32
  g_test_skip("the sh commands: Windows' cmd scripts are test_batch.c's");
  return;
#endif
  char *root = g_build_filename(app.project.root, "run tests", NULL);
  char *task_root = g_build_filename(root, "task project", NULL);
  char *make_root = g_build_filename(root, "make project", NULL);
  char *cmake_root = g_build_filename(root, "cmake project", NULL);
  char *meson_root = g_build_filename(root, "meson project", NULL);
  char *node_root = g_build_filename(root, "node project", NULL);
  char *go_root = g_build_filename(root, "go project", NULL);
  char *cargo_root = g_build_filename(root, "cargo project", NULL);
  char *python_root = g_build_filename(root, "python project", NULL);
  char *maven_root = g_build_filename(root, "maven project", NULL);
  char *gradle_root = g_build_filename(root, "gradle project", NULL);
  char *node_empty_root = g_build_filename(root, "node without tests", NULL);
  char *fake_bin = g_build_filename(root, "bin", NULL);
  char *saved_path = g_strdup(g_getenv("PATH")), *path_env;
  char *path, *command, *output, *work_dir;

  work_dir = g_build_filename(task_root, "work", NULL);
  g_mkdir_with_parents(work_dir, 0755);
  g_free(work_dir);
  g_free(put(task_root, ".t-code/tasks.json",
             "{\"default\":\"tests\",\"profiles\":{\"tests\":{\"test\":\"pwd\",\"cwd\":\"work\"}}}", 0644));
  path = put(task_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  output = shell_output(command);
  char *expected = g_strdup_printf("%s/work\n", task_root);
  g_assert_cmpstr(output, ==, expected);
  g_free(expected);
  char *folder = project_run_folder(&app); /* F5's program starts where Run's does: the profile's cwd */
  expected = g_strdup_printf("%s/work", task_root);
  g_assert_cmpstr(folder, ==, expected);
  g_free(expected);
  g_free(folder);
  g_free(output);
  g_free(command);
  g_free(path);
  path = put(root, "single.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "no test runner detected for this file"));
  g_assert_nonnull(strstr(command, "; false"));
  g_free(command);
  g_free(path);

  g_free(put(make_root, "Makefile", "test:\n\t@echo make-test\n", 0644));
  path = put(make_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  output = shell_output(command);
  g_assert_cmpstr(output, ==, "make-test\n");
  g_free(output);
  g_free(command);
  g_free(path);
  g_free(put(fake_bin, "ctest", "#!/bin/sh\nexit 0\n", 0755));
  g_free(put(fake_bin, "meson", "#!/bin/sh\nexit 0\n", 0755));
  path_env = g_strdup_printf("%s" G_SEARCHPATH_SEPARATOR_S "%s", fake_bin, saved_path ? saved_path : "");
  g_setenv("PATH", path_env, TRUE);

  g_free(put(cmake_root, "CMakeLists.txt", "cmake_minimum_required(VERSION 3.16)\nproject(test_runner NONE)\n", 0644));
  path = put(cmake_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "cmake --build"));
  g_assert_nonnull(strstr(command, "ctest -N"));
  g_assert_nonnull(strstr(command, "ctest --output-on-failure"));
  g_assert_nonnull(strstr(command, "Total Tests: [1-9]"));
  g_free(command);
  g_free(path);
  g_free(put(meson_root, "meson.build", "project('demo', 'c')\nexecutable('demo', 'src/main.c')\n", 0644));
  path = put(meson_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = command_for(path, FALSE);
  g_assert_nonnull(strstr(command, "meson setup"));
  g_assert_nonnull(strstr(command, "meson compile -C"));
  g_assert_nonnull(strstr(command, "--buildtype=debug"));
  g_free(command);
  command = command_for(path, TRUE);
  g_assert_nonnull(strstr(command, "No executable in Meson build/"));
  g_assert_nonnull(strstr(command, "meson-private"));
  g_free(command);
  char *summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "Meson: meson project");
  g_free(summary);
  g_assert_cmpint(debug_way(), ==, DEBUG_BUILT);
  command = project_test_command(&app);
  g_assert_nonnull(strstr(command, "meson test -C"));
  g_free(command);
  g_setenv("PATH", saved_path ? saved_path : "", TRUE);
  g_free(path_env);
  g_free(path);

  g_free(put(node_root, "package.json", "{\"scripts\":{\"test\":\"echo node-test\"}}\n", 0644));
  path = put(node_root, "src/index.js", "console.log('app')\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "npm test"));
  g_free(command);
  g_free(path);
  g_free(put(node_empty_root, "package.json", "{\"name\":\"without-tests\"}\n", 0644));
  path = put(node_empty_root, "index.js", "console.log('app')\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "no test script in package.json"));
  g_assert_nonnull(strstr(command, "; false"));
  g_free(command);
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) { /* its quotes reach the shell */
    g_free(put(fake_bin, "npm", "#!/bin/sh\n", 0755));                            /* it may not be installed */
    path_env = g_strdup_printf("%s" G_SEARCHPATH_SEPARATOR_S "%s", fake_bin, saved_path ? saved_path : "");
    g_setenv("PATH", path_env, TRUE);
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    command = test_command_for(path);
    i18n_load_file(NULL);
    output = shell_output(command);
    g_setenv("PATH", saved_path ? saved_path : "", TRUE);
    g_free(path_env);
    g_assert_cmpstr(output, ==, "t-code: package.json'da test script'i yok\n");
    g_free(output);
    g_free(command);
  }
  g_free(path);

  g_free(put(go_root, "go.mod", "module example.test/demo\n\ngo 1.22\n", 0644));
  path = put(go_root, "main.go", "package main\nfunc main() {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "go test ./..."));
  g_free(command);
  g_free(path);

  g_free(put(cargo_root, "Cargo.toml", "[package]\nname=\"demo\"\nversion=\"0.1.0\"\n", 0644));
  path = put(cargo_root, "src/main.rs", "fn main() {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "cargo test"));
  g_free(command);
  g_free(path);

  g_free(put(python_root, "pyproject.toml", "[project]\nname = \"demo\"\n", 0644));
  path = put(python_root, "main.py", "print('app')\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "-m pytest"));
  g_free(command);
  g_free(path);
  g_free(put(maven_root, "pom.xml", "<project><modelVersion>4.0.0</modelVersion></project>\n", 0644));
  path = put(maven_root, "src/main/java/App.java", "class App {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "mvn test"));
  g_free(command);
  g_free(path);

  g_free(put(gradle_root, "build.gradle", "", 0644));
  path = put(gradle_root, "src/main/java/App.java", "class App {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "gradle test"));
  g_free(command);
  g_free(path);

  close_all_tabs(&app);
  run_for(100);
  char *argv[] = { "rm", "-rf", root, NULL };
  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(python_root);
  g_free(cargo_root);
  g_free(go_root);
  g_free(node_root);
  g_free(gradle_root);
  g_free(maven_root);
  g_free(node_empty_root);
  g_free(cmake_root);
  g_free(make_root);
  g_free(task_root);
  g_free(meson_root);
  g_free(saved_path);
  g_free(fake_bin);
  g_free(root);
}

/* Whether Run's command for path contains part (and, when program is installed, what running it
 * prints contains output); F5 debugs Rust as it is built, Python and Go with their own debuggers. */
static void check_run(const char *path, const char *part, const char *program, const char *output)
{
  char *command = command_for(path, TRUE), *found = program ? g_find_program_in_path(program) : NULL;

  g_assert_cmpint(debug_way(), ==,
                  g_str_has_suffix(path, ".rs")   ? DEBUG_BUILT
                  : g_str_has_suffix(path, ".py") ? DEBUG_PYTHON
                  : g_str_has_suffix(path, ".go") ? DEBUG_GO
                                                  : DEBUG_CANNOT);
  if (!strstr(command, part))
    g_error("%s: no \"%s\" in: %s", path, part, command);
  if (found && output) {
    char *out = shell_output(command);
    if (!strstr(out, output))
      g_error("%s printed \"%s\", not \"%s\"", command, out, output);
    g_free(out);
  }
  g_free(found);
  g_free(command);
}

/* Other languages' files run in their own projects: Python from its root (its packages import, its
 * venv's python), Node's start script, Cargo's binary, Go's package, Maven's class, Gradle's wrapper. */
static void test_run_projects(void)
{
#ifdef G_OS_WIN32
  g_test_skip("the sh commands: Windows' cmd scripts are test_batch.c's");
  return;
#endif
  char *root = g_build_filename(app.project.root, "run projects", NULL), *path, *summary;
  char *py = g_build_filename(root, "py", NULL), *node = g_build_filename(root, "node", NULL);
  char *cargo = g_build_filename(root, "cargo", NULL), *other = g_build_filename(root, "other", NULL);

  g_free(put(py, "pyproject.toml", "[project]\nname = \"demo\"\n", 0644));
  g_free(put(py, "mypkg/__init__.py", "", 0644));
  g_free(put(py, "mypkg/util.py", "NAME = 'util'\n", 0644));
  path = put(py, "scripts/main.py",
             "import os\nfrom mypkg import util\nprint(util.NAME, os.path.basename(os.getcwd()))\n", 0644);
  check_run(path, "PYTHONPATH=", "python3", "util py\n"); /* from the root, its package found */
  g_free(path);
  /* in a package: as a module, so its relative imports work */
  path = put(py, "mypkg/tool.py", "from .util import NAME\nprint('tool', NAME)\n", 0644);
  check_run(path, "-m 'mypkg.tool'", "python3", "tool util\n");
  g_free(path);
  path = g_build_filename(py, "scripts", "main.py", NULL);
  g_free(put(py, ".venv/pyvenv.cfg", "home = /usr/bin\n", 0644));
  g_free(put(py, ".venv/bin/python", "#!/bin/sh\necho venv python\n", 0755));
  check_run(path, ".venv/bin/python", "sh", "venv python\n");
  summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "python (.venv): main.py");
  g_free(summary);
  /* the interpreter picked for the project wins ("Python: Select Interpreter…") */
  g_free(put(py, "tools/pyvenv.cfg", "home = /usr/bin\n", 0644));
  char *picked = put(py, "tools/bin/python", "#!/bin/sh\necho picked python\n", 0755);
  toolchain_set(&app, "python", picked);
  check_run(path, "tools/bin/python", "sh", "picked python\n");
  summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "python (tools): main.py");
  g_free(summary);
  toolchain_set(&app, "python", NULL);
  g_free(picked);
  g_free(path);

  g_free(put(node, "package.json", "{ \"scripts\": { \"start\": \"node index.js\" } }\n", 0644));
  g_free(put(node, "index.js", "console.log('started')\n", 0644));
  path = put(node, "lib/util.js", "module.exports = 1\n", 0644); /* not the program: the start script runs */
  check_run(path, "npm run start", "npm", "started\n");
  g_free(put(node, "pnpm-lock.yaml", "", 0644));
  check_run(path, "pnpm run start", NULL, NULL);
  g_free(path);
  path = put(other, "plain/package.json", "{ \"name\": \"plain\" }\n", 0644);
  g_free(path);
  path = put(other, "plain/tool.js", "console.log('tool')\n", 0644); /* no start script: the file */
  check_run(path, "node ", "node", "tool\n");
  g_free(path);

  g_free(put(cargo, "Cargo.toml", "[package]\nname = \"demo\"\nversion = \"0.1.0\"\nedition = \"2021\"\n", 0644));
  g_free(put(cargo, "src/main.rs", "fn main() { println!(\"main ran\"); }\n", 0644));
  path = put(cargo, "src/bin/other.rs", "fn main() { println!(\"other ran\"); }\n", 0644);
  check_run(path, "cargo run --bin 'other'", "cargo", "other ran\n");
  /* the picked features and target ("Rust: Select Features…" / "Select Target…") */
  toolchain_set(&app, "rust-features", "json,tls");
  toolchain_set(&app, "rust-target", "wasm32-unknown-unknown");
  check_run(path, "cargo run --bin 'other' --features 'json,tls' --target 'wasm32-unknown-unknown'", NULL, NULL);
  toolchain_set(&app, "rust-features", "all");
  toolchain_set(&app, "rust-target", NULL);
  check_run(path, "cargo run --bin 'other' --all-features)", NULL, NULL);
  toolchain_set(&app, "rust-features", NULL);
  g_free(path);
  /* a library in a workspace: cargo runs the workspace's program */
  g_free(put(other, "ws/Cargo.toml", "[workspace]\nmembers = [\"app\", \"lib\"]\nresolver = \"2\"\n", 0644));
  g_free(put(other, "ws/app/Cargo.toml", "[package]\nname = \"app\"\nversion = \"0.1.0\"\nedition = \"2021\"\n", 0644));
  g_free(put(other, "ws/app/src/main.rs", "fn main() { println!(\"app ran\"); }\n", 0644));
  g_free(put(other, "ws/lib/Cargo.toml", "[package]\nname = \"lib\"\nversion = \"0.1.0\"\nedition = \"2021\"\n", 0644));
  path = put(other, "ws/lib/src/lib.rs", "pub fn f() {}\n", 0644);
  check_run(path, "/ws' && cargo run", "cargo", "app ran\n");
  g_free(path);
  path = put(other, "alone.rs", "fn main() { println!(\"alone ran\"); }\n", 0644);
  check_run(path, "rustc", "rustc", "alone ran\n");
  g_free(path);

  g_free(put(other, "go/go.mod", "module demo\n\ngo 1.22\n", 0644));
  path = put(other, "go/cmd/demo/main.go", "package main\n\nfunc main() {}\n", 0644);
  check_run(path, "go run .", NULL, NULL);
  g_free(path);
  g_free(put(other, "maven/pom.xml", "<project/>\n", 0644));
  path = put(other, "maven/src/main/java/com/example/App.java", "package com.example;\n\npublic class App {}\n", 0644);
  check_run(path, "java -cp target/classes 'com.example.App'", NULL, NULL);
  g_free(path);
  g_free(put(other, "gradle/build.gradle", "", 0644));
  g_free(put(other, "gradle/gradlew", "#!/bin/sh\n", 0755));
  path = put(other, "gradle/src/main/java/App.java", "public class App {}\n", 0644);
  check_run(path, "./gradlew run", NULL, NULL);
  g_free(path);

  close_all_tabs(&app);
  run_for(100);
  char *argv[] = { "rm", "-rf", root, NULL };
  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(other);
  g_free(cargo);
  g_free(node);
  g_free(py);
  g_free(root);
}

static gboolean preview_rendered(gconstpointer buffer)
{
  return gtk_text_buffer_get_char_count((GtkTextBuffer *)buffer) > 0;
}

/* Opens a preview and waits for its text: it is rendered once the view has its width. */
static void open_preview_rendered(const char *path)
{
  open_preview(&app, path);
  GtkWidget *page = current_tab(&app)->page;
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(page)));
  run_until(preview_rendered, gtk_text_view_get_buffer(view));
  run_for(100);
}

static gboolean lines_are(gconstpointer data)
{
  const char *path = ((const char *const *)data)[0];
  int want = GPOINTER_TO_INT(((const void *const *)data)[1]), n = 0;
  char *text = NULL;

  if (g_file_get_contents(path, &text, NULL, NULL))
    for (char *c = text; *c; c++)
      n += *c == '\n';
  g_free(text);
  return n == want;
}

/* A README with many web images fetches four at a time (the rest wait for one to end), and none with
 * "Web images in previews" off. curl is a script that notes each start and fails after a moment. */
static void test_preview_web_images(void)
{
  char *bin = g_build_filename(app.project.root, "web-bin", NULL), *log = g_build_filename(bin, "started", NULL);
  char *saved_path = g_strdup(g_getenv("PATH")),
       *path_env = g_strdup_printf("%s" G_SEARCHPATH_SEPARATOR_S "%s", bin, saved_path ? saved_path : "");
  int tenths = 4 * time_scale(); /* each fetch outlasts starting the four (slower under a sanitizer) */
  char *script = g_strdup_printf("#!/bin/sh\necho x >> '%s'\nsleep %d.%d\nexit 22\n", log, tenths / 10, tenths % 10);
  GString *readme = g_string_new("# Badges\n\n");
  char *path;
  const void *wait[2] = { log, NULL };

  for (int i = 0; i < 10; i++)
    g_string_append_printf(readme, "![b%d](https://example.invalid/b%d.svg)\n", i, i);
  char *curl = put(bin, "curl", script, 0755);
  add_cmd(curl);
  g_free(curl);
  path = put(app.project.root, "BADGES.md", readme->str, 0644);
  g_setenv("PATH", path_env, TRUE);
  if (!found_in(bin, "curl")) {
    g_test_skip("another curl is found before the fake one");
    g_setenv("PATH", saved_path, TRUE);
    g_string_free(readme, TRUE);
    g_free(path);
    g_free(script);
    g_free(path_env);
    g_free(saved_path);
    g_free(log);
    g_free(bin);
    return;
  }
  app.settings.web_images = TRUE; /* the default */

  open_preview_rendered(path);
  wait[1] = GINT_TO_POINTER(4);
  run_until(lines_are, wait);
  run_for(150); /* still four: the others wait */
  g_assert_true(lines_are(wait));
  wait[1] = GINT_TO_POINTER(10);
  run_until(lines_are, wait); /* then the rest, as each ends */
  close_everything();

  g_unlink(log);
  app.settings.web_images = FALSE;
  open_preview_rendered(path);
  run_for(300);
  g_assert_false(g_file_test(log, G_FILE_TEST_EXISTS));
  app.settings.web_images = TRUE;
  close_everything();

  g_setenv("PATH", saved_path, TRUE);
  g_string_free(readme, TRUE);
  g_free(path);
  g_free(script);
  g_free(path_env);
  g_free(saved_path);
  g_free(log);
  g_free(bin);
}

/* The window's shortcut whose trigger is trigger ("<Control>w"), run as its key would: whether it was handled. */
static gboolean press_shortcut(const char *trigger)
{
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(app.window));
  gboolean handled = FALSE, found = FALSE;

  for (guint i = 0; !found && i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    for (guint j = 0;
         GTK_IS_SHORTCUT_CONTROLLER(controller) && !found && j < g_list_model_get_n_items(G_LIST_MODEL(controller));
         j++) {
      GtkShortcut *shortcut = g_list_model_get_item(G_LIST_MODEL(controller), j);
      char *triggers = gtk_shortcut_trigger_to_string(gtk_shortcut_get_trigger(shortcut));
      char **each = g_strsplit(triggers, "|", -1);
      if (g_strv_contains((const char *const *)each, trigger)) {
        found = TRUE;
        handled = gtk_shortcut_action_activate(gtk_shortcut_get_action(shortcut), GTK_SHORTCUT_ACTION_EXCLUSIVE,
                                               GTK_WIDGET(app.window), gtk_shortcut_get_arguments(shortcut));
      }
      g_strfreev(each);
      g_free(triggers);
      g_object_unref(shortcut);
    }
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_true(found);
  return handled;
}

/* Listens on 127.0.0.1 alone: listening on every address asks Windows' firewall. */
static guint16 listen_loopback(GSocketListener *listener, GError **error)
{
  GSocketAddress *local = g_inet_socket_address_new_from_string("127.0.0.1", 0), *effective = NULL;
  guint16 port = 0;

  if (g_socket_listener_add_address(listener, local, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, NULL, &effective,
                                    error)) {
    port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective));
    g_object_unref(effective);
  }
  g_object_unref(local);
  return port;
}

#ifdef HAVE_WEBKIT
static int preview_tabs(void)
{
  int n = 0;

  for (int i = 0; i < tab_count(&app); i++)
    n += tab_nth(&app, i)->kind == TAB_PREVIEW;
  return n;
}

static gboolean web_title_is(gconstpointer title)
{
  Tab *tab = current_tab(&app);
  const char *shown = tab && tab->preview && tab->preview->webkit
                          ? webkit_web_view_get_title(WEBKIT_WEB_VIEW(tab->preview->webkit))
                          : NULL;
  return g_strcmp0(shown, title) == 0;
}

/* HTML previews are WebKit views: one tab shows them in turn (another file's preview takes it over), "Open
 * Preview in New Tab" and the "HTML previews in new tabs" setting open tabs of their own, which are never taken
 * over; an HTML file still opens in an editor. */
static void test_preview_html(void)
{
  char *a = put(app.project.root, "a.html", "<html><head><title>Page A</title></head><body>A</body></html>", 0644);
  char *b = put(app.project.root, "b.htm", "<title>Page B</title><p>B", 0644);
  char *c = put(app.project.root, "c.html", "<title>Page C</title><p>C", 0644);
  char *d = put(app.project.root, "d.html", "<title>Page D</title><p>D", 0644);

  /* CI's containers cannot start WebKit's bubblewrap sandbox; the pages here are the test's own */
  g_setenv("WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS", "1", TRUE);
  g_assert_true(has_preview(a) && has_preview(b) && is_html(b) && !is_html(app.project.root));
  open_file(&app, a);
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);

  open_preview(&app, a);
  Tab *shared = current_tab(&app);
  g_assert_cmpint(shared->kind, ==, TAB_PREVIEW);
  g_assert_nonnull(shared->preview->webkit);
  run_until(web_title_is, "Page A");

  open_preview(&app, b); /* takes the tab over */
  g_assert_cmpint(preview_tabs(), ==, 1);
  g_assert_true(current_tab(&app) == shared);
  g_assert_cmpstr(shared->path, ==, b);
  g_assert_null(find_tab(&app, TAB_PREVIEW, a));
  run_until(web_title_is, "Page B");

  open_preview_in_new_tab(&app, c); /* a tab of its own */
  Tab *own = current_tab(&app);
  g_assert_cmpint(preview_tabs(), ==, 2);
  g_assert_true(own != shared);
  open_preview(&app, a); /* the shared tab again, not c's */
  g_assert_true(current_tab(&app) == shared);
  g_assert_cmpstr(own->path, ==, c);
  g_assert_cmpstr(shared->path, ==, a);
  open_preview_in_new_tab(&app, c); /* shown already: switched to */
  g_assert_true(current_tab(&app) == own);
  g_assert_cmpint(preview_tabs(), ==, 2);

  app.settings.html_new_tabs = TRUE;
  open_preview(&app, d);
  g_assert_cmpint(preview_tabs(), ==, 3);
  g_assert_cmpstr(shared->path, ==, a);
  app.settings.html_new_tabs = FALSE;

  open_file(&app, b); /* the shared tab follows the HTML file shown in an editor */
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(shared->path, ==, b);
  g_assert_cmpstr(own->path, ==, c);
  select_tab(own); /* the page's right-click menu opens its file as text */
  g_assert_true(gtk_widget_activate_action(own->preview->webkit, "preview.open-text", NULL));
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(current_tab(&app)->path, ==, c);

  /* HTML previews have their own size: the Markdown one leaves them, Ctrl+= in one changes only theirs. */
  set_preview_zoom_scale(&app, 1.5);
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(shared->preview->webkit)), ==, 1.0);
  set_preview_zoom_scale(&app, 1.0);
  set_html_preview_zoom_scale(&app, 1.5);
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(shared->preview->webkit)), ==, 1.5);
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(own->preview->webkit)), ==, 1.5);
  select_tab(own);
  run_command(&app, "Zoom In");
  g_assert_cmpfloat_with_epsilon(app.settings.html_preview_scale, 1.65, 1e-9);
  g_assert_cmpfloat(app.settings.preview_scale, ==, 1.0);
  run_command(&app, "Reset Zoom");
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(shared->preview->webkit)), ==, 1.0);
  select_tab(shared);
  gtk_widget_grab_focus(shared->page);
  run_for(50);
  g_assert_true(press_shortcut("<Control>w")); /* closes the WebKit view's tab as well */
  run_for(50);
  g_assert_cmpint(preview_tabs(), ==, 2);
  close_everything();

  g_free(a);
  g_free(b);
  g_free(c);
  g_free(d);
}
#endif

#ifdef HAVE_WEBKIT
/* The web view in a plugin view's page, or NULL. */
static WebKitWebView *page_web(GtkWidget *page)
{
  GtkWidget *web = find_widget(page, WEBKIT_TYPE_WEB_VIEW, NULL, NULL);
  return web ? WEBKIT_WEB_VIEW(web) : NULL;
}

static const char *web_want;
static gboolean page_titled(gconstpointer page)
{
  WebKitWebView *web = page_web((GtkWidget *)page);
  return web && g_strcmp0(webkit_web_view_get_title(web), web_want) == 0;
}

static void wait_title(GtkWidget *page, const char *title)
{
  web_want = title;
  run_until(page_titled, page);
  g_assert_true(page_titled(page));
}

/* A local HTTP server that counts the connections it gets (each answered with an empty page). */
static int web_hits;
static gboolean on_web_hit(GSocketService *service G_GNUC_UNUSED, GSocketConnection *conn,
                           GObject *source G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  const char *reply = "HTTP/1.0 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  web_hits++;
  g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), reply, strlen(reply), NULL, NULL, NULL);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  return TRUE;
}

static gboolean web_hit(gconstpointer data G_GNUC_UNUSED)
{
  return web_hits > 0;
}

/* Web views (tapi_1_3): HTML as text or from a file, replaced with view-set, never added to; a "view:" link
 * goes to the plugin; the HTML previews' zoom reaches them (Ctrl+= in their tab sets it); a text page's base folder; "features"; a plugin
 * without "network" reaches no web address; at most four are open. */
static void test_socket_tapi_web_views(void)
{
  char *dir = g_build_filename(app.project.root, "tapi-web", NULL);
  char *manifest = g_build_filename(dir, "webby", "plugin.json", NULL);
  char *run = g_build_filename(dir, "webby", "run.sh", NULL);
  char *page = put(app.project.root, "report.html", "<title>From a file</title><p>covered", 0644);
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  GSocketService *server = g_socket_service_new();
  guint16 port = listen_loopback(G_SOCKET_LISTENER(server), NULL);
  char *request, *message;

  g_setenv("WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS", "1", TRUE); /* as test_preview_html */
  g_signal_connect(server, "incoming", G_CALLBACK(on_web_hit), NULL);
  tapi_expect(&events, "subscribe", "ok");

  /* the socket's own connection may use the network: the page's picture reaches the server */
  request = g_strdup_printf("view-open {\"id\":\"cov\",\"title\":\"Coverage\",\"where\":\"editor\",\"web\":true,"
                            "\"text\":\"<title>One</title><img src='http://127.0.0.1:%u/a.png'>"
                            "<a id='l' href='view:open/7'>open</a>\"}",
                            port);
  tapi_expect(&c, request, "ok");
  g_free(request);
  Tab *tab = find_tab(&app, TAB_VIEW, "view:socket/cov");
  g_assert_nonnull(tab);
  g_assert_cmpstr(gtk_label_get_text(tab->label), ==, "Coverage");
  wait_title(tab->page, "One");
  run_until(web_hit, NULL);
  g_assert_cmpint(web_hits, >, 0);

  webkit_web_view_evaluate_javascript(page_web(tab->page), "document.getElementById('l').click()", -1, NULL, NULL, NULL,
                                      NULL, NULL);
  message = next_event(events.input, "view_link");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_link\",\"plugin\":\"socket\",\"id\":\"cov\",\"link\":\"open/7\"}");
  g_free(message);

  tapi_expect(&c, "view-set cov <title>Two</title>", "ok");
  wait_title(tab->page, "Two");
  message = tapi(&c, "view-append cov more");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  request = g_strdup_printf("view-open {\"id\":\"cov\",\"web\":true,\"file\":\"%s\"}", page);
  tapi_expect(&c, request, "ok"); /* an open web view loads the file */
  g_free(request);
  wait_title(tab->page, "From a file");

  /* the HTML previews' zoom reaches open web views */
  double scale = app.settings.html_preview_scale;
  set_html_preview_zoom_scale(&app, 1.5);
  g_assert_cmpfloat_with_epsilon(webkit_web_view_get_zoom_level(page_web(tab->page)), 1.5, 0.001);
  set_html_preview_zoom_scale(&app, scale);
  g_assert_cmpfloat_with_epsilon(webkit_web_view_get_zoom_level(page_web(tab->page)), scale, 0.001);
  double font = app.settings.font_scale;
  g_assert_true(current_tab(&app) == tab);
  run_command(&app, "Zoom In"); /* in the web view's tab: the HTML size, not the text's */
  g_assert_cmpfloat(app.settings.html_preview_scale, >, scale);
  g_assert_cmpfloat_with_epsilon(app.settings.font_scale, font, 0.001);
  set_html_preview_zoom_scale(&app, scale);

  /* a text page with a base folder reads its script from there; view-set keeps the folder */
  tapi_expect(&c, "features", "ok web-views");
  char *script = put(app.project.root, "based.js", "document.title = 'Based';\n", 0644);
  request = g_strdup_printf("view-open {\"id\":\"cov\",\"web\":true,\"base\":\"%s\","
                            "\"text\":\"<title>Unbased</title><script src='based.js'></script>\"}",
                            app.project.root);
  tapi_expect(&c, request, "ok");
  g_free(request);
  wait_title(tab->page, "Based");
  tapi_expect(&c, "view-set cov <title>Plain</title>", "ok");
  wait_title(tab->page, "Plain");
  tapi_expect(&c, "view-set cov <title>Again</title><script src='based.js'></script>", "ok");
  wait_title(tab->page, "Based");
  message = tapi(&c, "view-open {\"id\":\"cov\",\"web\":true,\"base\":\"/no/such/folder\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"plainbase\",\"base\":\"/tmp\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);

  message = tapi(&c, "view-open {\"id\":\"both\",\"web\":true,\"markdown\":true}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"nofile\",\"web\":true,\"file\":\"/no/such/page.html\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"plain\",\"file\":\"/tmp\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);

  /* a plugin without "network": its page loads, its picture never reaches the server */
  g_mkdir_with_parents(g_path_get_dirname(manifest), 0755);
  g_assert_true(g_file_set_contents(manifest,
                                    "{\"api\":\"tapi_1_3\",\"name\":\"Webby\",\"executable\":\"run.sh\","
                                    "\"commands\":[{\"id\":\"go\",\"name\":\"Go\"}]}",
                                    -1, NULL));
  g_assert_true(g_file_set_contents(run, "#!/bin/sh\n", -1, NULL));
  g_chmod(run, 0755);
  plugins_scan_dir(&app, dir);
  Plugin *webby = plugin_find(&app, "webby");
  g_assert_nonnull(webby);
  char *hello = g_strdup_printf("hello tapi_1 %s", webby->token);
  TapiConn plugin = tapi_connect(hello);
  g_free(hello);
  web_hits = 0;
  request = g_strdup_printf("view-open {\"id\":\"closed\",\"where\":\"editor\",\"web\":true,"
                            "\"text\":\"<img src='http://127.0.0.1:%u/b.png' onerror=\\\"document.title='Closed'\\\">"
                            "\"}",
                            port);
  tapi_expect(&plugin, request, "ok");
  g_free(request);
  Tab *closed = find_tab(&app, TAB_VIEW, "view:webby/closed");
  g_assert_nonnull(closed);
  wait_title(closed->page, "Closed"); /* the picture failed */
  run_for(300);
  g_assert_cmpint(web_hits, ==, 0);

  /* at most four web views over all plugins */
  tapi_expect(&c, "view-open {\"id\":\"w3\",\"where\":\"right\",\"web\":true,\"show\":false}", "ok");
  tapi_expect(&c, "view-open {\"id\":\"w4\",\"where\":\"right\",\"web\":true,\"show\":false}", "ok");
  message = tapi(&c, "view-open {\"id\":\"w5\",\"where\":\"right\",\"web\":true}");
  g_assert_true(g_str_has_prefix(message, "error too-many "));
  g_free(message);
  tapi_expect(&c, "view-close w4", "ok");
  run_for(50);
  tapi_expect(&c, "view-open {\"id\":\"w5\",\"where\":\"right\",\"web\":true,\"show\":false}", "ok");

  tapi_expect(&c, "view-close w3", "ok");
  tapi_expect(&c, "view-close w5", "ok");
  tapi_expect(&c, "view-close cov", "ok");
  tapi_expect(&plugin, "view-close closed", "ok");
  tapi_close(&plugin);
  tapi_close(&c);
  tapi_close(&events);
  g_socket_service_stop(server);
  g_socket_listener_close(G_SOCKET_LISTENER(server));
  g_object_unref(server);
  close_everything();
  g_unlink(run);
  g_unlink(manifest);
  g_unlink(page);
  g_unlink(script);
  g_free(script);
  g_free(page);
  g_free(run);
  g_free(manifest);
  g_free(dir);
}
#endif

/* The status bar's "not installed" notice going while a tab is being added (its file's server is there) starts
 * the servers for the open tabs: the new tab, not built yet, is left to open its document once loaded. */
static void test_no_lsp_gone_while_opening(void)
{
  char *source = put(app.project.root, "notice.c", "int main(void) { return 0; }\n", 0644);

  close_everything();
  gtk_widget_set_visible(app.status.no_lsp, TRUE); /* left by a file whose server is missing */
  open_file(&app, source);
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  close_everything();
  g_free(source);
}

static Preview *shown_preview; /* preview_shows()'s */

/* Whether shown_preview's text has text in it. */
static gboolean preview_shows(gconstpointer text)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(shown_preview->buffer, &start, &end);
  char *all = gtk_text_buffer_get_text(shown_preview->buffer, &start, &end, FALSE);
  gboolean found = strstr(all, text) != NULL;
  g_free(all);
  return found;
}

/* "Markdown previews in one tab" (off by default): another Markdown file's preview takes that tab over, and it
 * follows the Markdown file shown in an editor; "Open Preview in New Tab" opens one of its own, never taken over.
 * A preview tab's menu opens its file as text. */
static void test_preview_one_tab(void)
{
  char *first = put(app.project.root, "first.md", "# First heading\n", 0644);
  char *second = put(app.project.root, "second.md", "# Second heading\n", 0644);
  char *third = put(app.project.root, "third.md", "# Third heading\n", 0644);

  open_preview_rendered(first); /* off: each in a tab of its own */
  open_preview_rendered(second);
  g_assert_nonnull(find_tab(&app, TAB_PREVIEW, first));
  close_everything();

  app.settings.markdown_single = TRUE;
  open_preview_rendered(first);
  Tab *shared = current_tab(&app);
  shown_preview = shared->preview;
  open_preview(&app, second); /* takes the tab over */
  g_assert_true(current_tab(&app) == shared);
  g_assert_cmpstr(shared->path, ==, second);
  g_assert_null(find_tab(&app, TAB_PREVIEW, first));
  run_until(preview_shows, "Second heading");

  open_preview_in_new_tab(&app, first); /* a tab of its own */
  Tab *own = current_tab(&app);
  g_assert_true(own != shared && own->preview->own_tab);

  open_file(&app, third); /* the shared tab follows the editor, not the own one */
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(shared->path, ==, third);
  g_assert_cmpstr(own->path, ==, first);
  run_until(preview_shows, "Third heading");
  open_file(&app, first); /* shown in a preview of its own already: the shared tab stays */
  g_assert_cmpstr(shared->path, ==, third);

  select_tab(shared); /* "Open as Text", from the tab's menu */
  run_for(20);
  tab_menu(shared, shared->item, 1, 1);
  choose_menu_item(shared->item, "Open as Text");
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(current_tab(&app)->path, ==, third);

  select_tab(own); /* and from the preview's own right-click menu */
  run_for(20);
  GMenuModel *extra = gtk_text_view_get_extra_menu(own->preview->view);
  char *action = NULL;
  g_assert_true(extra && g_menu_model_get_n_items(extra) == 1);
  g_assert_true(g_menu_model_get_item_attribute(extra, 0, G_MENU_ATTRIBUTE_ACTION, "s", &action));
  g_assert_cmpstr(action, ==, "preview.open-text");
  g_free(action);
  g_assert_true(gtk_widget_activate_action(GTK_WIDGET(own->preview->view), "preview.open-text", NULL));
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(current_tab(&app)->path, ==, first);
  app.settings.markdown_single = FALSE;
  close_everything();

  g_free(first);
  g_free(second);
  g_free(third);
}

/* Ctrl+W closes a preview tab with the keyboard in it, as it does an editor; the other editing keys (Ctrl+F) still
 * go on to the preview. Tabs show their file's icon, the one the Files panel shows. */
static void test_preview_close_key(void)
{
  char *readme = put(app.project.root, "KEYS.md", "# Keys\n\ntext\n", 0644);
  char *source = put(app.project.root, "keys.c", "int x;\n", 0644);

  open_file(&app, source);
  Tab *editor = current_tab(&app);
  g_assert_cmpstr(gtk_image_get_icon_name(editor->icon), ==, file_icon("keys.c", FALSE, FALSE)->name[palette_light()]);
  g_assert_true(gtk_widget_get_visible(GTK_WIDGET(editor->icon)));

  open_preview_rendered(readme);
  Tab *preview = current_tab(&app);
  g_assert_cmpint(preview->kind, ==, TAB_PREVIEW);
  g_assert_cmpstr(gtk_image_get_icon_name(preview->icon), ==,
                  file_icon("KEYS.md", FALSE, FALSE)->name[palette_light()]);
  GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(preview->page));
  gtk_widget_grab_focus(view);
  run_for(50);
  g_assert_false(press_shortcut("<Control>f")); /* an editor's key: not here */
  g_assert_true(press_shortcut("<Control>w"));
  run_for(50);
  g_assert_null(find_tab(&app, TAB_PREVIEW, readme));
  g_assert_nonnull(find_tab(&app, TAB_EDITOR, source));
  close_everything();

  g_free(source);
  g_free(readme);
}

/* Two windows: A opened, then B. B closes first, A last: the app menu opens A next time, since every
 * project's session save moves it to the top of the recent folders. Files alone stay out of it. */
static void test_recent_last_closed(void)
{
  char *other = g_build_filename(app.project.root, "other-project", NULL);
  GKeyFile *kf = g_key_file_new();
  char *session = g_build_filename(g_get_user_config_dir(), "t-code", "session.ini", NULL);
  const char *list[] = { other, app.project.root };

  g_assert_true(g_key_file_load_from_file(kf, session, G_KEY_FILE_KEEP_COMMENTS, NULL));
  g_key_file_set_string_list(kf, "recent", "folders", list, 2); /* B opened after A, closed already */
  g_assert_true(g_key_file_save_to_file(kf, session, NULL));
  app.project.files_only = TRUE;
  session_save(&app);
  char **recent = session_recent();
  g_assert_cmpstr(recent[0], ==, other);
  g_strfreev(recent);
  app.project.files_only = FALSE;
  session_save(&app); /* A closes */
  recent = session_recent();
  g_assert_cmpstr(recent[0], ==, app.project.root);
  g_assert_cmpstr(recent[1], ==, other);
  g_assert_null(recent[2]);
  g_strfreev(recent);

#ifdef G_OS_WIN32
  /* the same folders with '\\', as an older t-code kept them: each is listed once */
  char *root_back = g_strdelimit(g_strdup(app.project.root), "/", '\\');
  char *other_back = g_strdelimit(g_strdup(other), "/", '\\');
  const char *twice[] = { other_back, root_back, other, app.project.root };
  g_key_file_set_string_list(kf, "recent", "folders", twice, 4);
  g_assert_true(g_key_file_save_to_file(kf, session, NULL));
  recent = session_recent();
  g_assert_cmpstr(recent[0], ==, other);
  g_assert_cmpstr(recent[1], ==, app.project.root);
  g_assert_null(recent[2]);
  g_strfreev(recent);
  session_save(&app); /* and is kept once */
  recent = g_key_file_load_from_file(kf, session, G_KEY_FILE_NONE, NULL)
               ? g_key_file_get_string_list(kf, "recent", "folders", NULL, NULL)
               : NULL;
  g_assert_nonnull(recent);
  g_assert_cmpstr(recent[0], ==, app.project.root);
  g_assert_cmpstr(recent[1], ==, other);
  g_assert_null(recent[2]);
  g_strfreev(recent);
  open_project(&app, root_back); /* the open project: no switch to its other spelling */
  g_assert_null(strchr(app.project.root, '\\'));
  g_free(root_back);
  g_free(other_back);
#endif

  g_key_file_free(kf);
  g_free(session);
  g_free(other);
}

/* Instead of the window's own close-request handler (it would close the shared test window). */
static gboolean count_close(GtkWindow *window G_GNUC_UNUSED, int *closes)
{
  (*closes)++;
  return TRUE;
}

/* Files alone (t-code main.c): no side panels, no terminal, never maximized; the session keeps only
 * the window's size (the project's tabs and panels stay as they were); Ctrl+Q closes tabs, and on
 * the last one the window. */
static void test_files_only(void)
{
  char *one = put(app.project.root, "alone1.c", "int a;\n", 0644);
  char *two = put(app.project.root, "alone2.c", "int b;\n", 0644);
  char *session = g_build_filename(g_get_user_config_dir(), "t-code", "session.ini", NULL), *before = NULL;
  char *after = NULL;
  gboolean left = gtk_widget_get_visible(app.layout.left), bottom = gtk_widget_get_visible(app.layout.bottom);
  gboolean right = gtk_widget_get_visible(app.layout.right);
  int closes = 0;

  session_save(&app);
  g_assert_true(g_file_get_contents(session, &before, NULL, NULL));
  app.project.files_only = TRUE;
  session_apply_window(&app);
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.right));
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));
  g_assert_false(gtk_window_is_maximized(app.window));
  app.settings.files_terminal = TRUE; /* Settings: the terminal shows too */
  session_apply_window(&app);
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  app.settings.files_terminal = FALSE;

  open_file(&app, one);
  run_until(loaded, find_tab(&app, TAB_EDITOR, one));
  GtkWidget *tab_bar = g_object_get_data(G_OBJECT(app.editors.active), "t-code-tab-bar");
  g_assert_false(gtk_widget_get_visible(tab_bar)); /* one file: its name in the title bar, no tabs */
  g_assert_false(gtk_widget_get_visible(app.layout.search_bar));
  g_assert_true(gtk_widget_get_visible(app.layout.file_title));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(app.layout.file_title)), ==, "alone1.c");
  g_assert_cmpstr(gtk_window_get_title(app.window), ==, "alone1.c"); /* the window is named after it */
  /* no autosave: saved when asked, as a terminal editor does */
  gboolean autosave = app.settings.autosave;
  int autosave_ms = app.settings.autosave_ms;
  app.settings.autosave = TRUE;
  app.settings.autosave_ms = 50;
  Tab *first = find_tab(&app, TAB_EDITOR, one);
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(first->buffer), "int c;\n", -1);
  run_for(300);
  g_assert_true(first->modified);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(app.layout.file_title)), ==, "● alone1.c"); /* unsaved */
  char *disk = NULL;
  g_assert_true(g_file_get_contents(one, &disk, NULL, NULL));
  g_assert_cmpstr(disk, ==, "int a;\n");
  g_free(disk);
  app.settings.autosave = autosave;
  app.settings.autosave_ms = autosave_ms;
  gtk_widget_grab_focus(GTK_WIDGET(first->source));
  run_for(50);
  g_assert_true(press_shortcut("<Control>s"));
  run_until(saved, first);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(app.layout.file_title)), ==, "alone1.c");
  g_assert_false(gtk_widget_get_visible(app.layout.menu_bar)); /* its menus from t-code's icon */
  g_assert_true(gtk_widget_get_visible(app.layout.logo_menu));
  apply_interface(&app); /* a setting changed meanwhile keeps it so */
  g_assert_false(gtk_widget_get_visible(app.layout.menu_bar));
  open_file(&app, two);
  run_until(loaded, find_tab(&app, TAB_EDITOR, two));
  g_assert_true(gtk_widget_get_visible(tab_bar)); /* two: the tabs and the search come back */
  g_assert_true(gtk_widget_get_visible(app.layout.search_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.file_title));
  g_assert_true(gtk_widget_get_visible(app.layout.menu_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.logo_menu));
  g_assert_cmpstr(gtk_window_get_title(app.window), ==, "alone2.c");
  session_save(&app); /* no tabs, no panels: the project's session stays */
  g_assert_true(g_file_get_contents(session, &after, NULL, NULL));
  g_assert_null(strstr(after, "alone2.c"));
  GKeyFile *kept = g_key_file_new(); /* [window]'s: Insane Minimal mode has its own */
  g_assert_true(g_key_file_load_from_data(kept, after, -1, G_KEY_FILE_NONE, NULL));
  g_assert_true(g_key_file_get_boolean(kept, "window", "files-visible", NULL));
  g_key_file_free(kept);

  gulong handler = g_signal_connect(app.window, "close-request", G_CALLBACK(count_close), &closes);
  g_signal_handlers_block_matched(app.window, G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DATA,
                                  g_signal_lookup("close-request", GTK_TYPE_WINDOW), 0, NULL, NULL, &app);
  gtk_widget_grab_focus(GTK_WIDGET(find_tab(&app, TAB_EDITOR, two)->source));
  run_for(50);
  g_assert_true(press_shortcut("<Control>q")); /* two tabs: the current one closes */
  run_for(50);
  g_assert_null(find_tab(&app, TAB_EDITOR, two));
  g_assert_cmpint(closes, ==, 0);
  gtk_widget_grab_focus(GTK_WIDGET(find_tab(&app, TAB_EDITOR, one)->source));
  run_for(50);
  g_assert_true(press_shortcut("<Control>q")); /* the last one: t-code closes */
  run_for(50);
  g_assert_cmpint(closes, ==, 1);
  GAction *close_action = g_action_map_lookup_action(G_ACTION_MAP(app.window), "close-project");
  update_close_project(&app);
  g_assert_false(g_action_get_enabled(close_action)); /* files alone: File > Close Project is hidden */
  close_project(&app);                                /* and from the palette it does nothing */
  run_for(50);
  g_assert_false(app.closing);
  app.project.files_only = FALSE;
  update_close_project(&app);
  g_assert_true(g_action_get_enabled(close_action));
  update_editor_area(&app); /* a project: the tab bar and the search even for one tab */
  update_title(&app);
  g_assert_cmpstr(gtk_window_get_title(app.window), ==, "project"); /* the folder's name */
  g_assert_true(gtk_widget_get_visible(tab_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.file_title));
  g_assert_true(press_shortcut("<Control>q")); /* in a project: only the tab */
  run_for(50);
  g_assert_cmpint(closes, ==, 1);
  g_assert_null(find_tab(&app, TAB_EDITOR, one));
  g_signal_handlers_unblock_matched(app.window, G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DATA,
                                    g_signal_lookup("close-request", GTK_TYPE_WINDOW), 0, NULL, NULL, &app);
  g_signal_handler_disconnect(app.window, handler);

  g_assert_true(g_file_set_contents(session, before, -1, NULL));
  session_apply_window(&app);
  gtk_widget_set_visible(app.layout.left, left);
  gtk_widget_set_visible(app.layout.right, right);
  gtk_widget_set_visible(app.layout.bottom, bottom);
  close_everything();
  g_free(after);
  g_free(before);
  g_free(session);
  g_free(two);
  g_free(one);
}

/* The text in the preview's buffer from where needle starts. */
static GtkTextIter preview_find(GtkTextBuffer *buffer, const char *needle)
{
  GtkTextIter start, at;

  gtk_text_buffer_get_start_iter(buffer, &start);
  g_assert_true(gtk_text_iter_forward_search(&start, needle, 0, &at, NULL, NULL));
  return at;
}

static gboolean has_tag(GtkTextIter *iter, const char *name)
{
  return gtk_text_iter_has_tag(
      iter, gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(gtk_text_iter_get_buffer(iter)), name));
}

/* The Markdown preview looks: quotes are not italic, <sub> text is smaller and lower, a link is
 * underlined only under the pointer, and nothing scrolls sideways. */
static void test_preview_look(void)
{
  char *path = g_build_filename(app.project.root, "look.md", NULL);
  GtkEventController *motion = NULL;
  GtkTextIter iter;
  GdkRectangle where;
  int x, y;

  g_assert_true(
      g_file_set_contents(path,
                          "# Title\n\n"
                          "> quoted **bold**\n\n"
                          "<sub>a caption</sub>\n\n"
                          "see [the link](https://example.com) here\n\n"
                          "```c\nint a_very_long_line_of_code_that_is_much_wider_than_the_view = 1; // and more\n```\n",
                          -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkPolicyType hpolicy;

  gtk_scrolled_window_get_policy(GTK_SCROLLED_WINDOW(tab->page), &hpolicy, NULL);
  g_assert_cmpint(hpolicy, ==, GTK_POLICY_EXTERNAL);

  iter = preview_find(buffer, "quoted");
  g_assert_true(has_tag(&iter, "quote"));
  GSList *tags = gtk_text_iter_get_tags(&iter);
  for (GSList *each = tags; each; each = each->next) {
    gboolean italic;
    g_object_get(each->data, "style-set", &italic, NULL);
    g_assert_false(italic);
  }
  g_slist_free(tags);
  iter = preview_find(buffer, "a caption");
  g_assert_true(has_tag(&iter, "sub")); /* smaller and lowered */

  iter = preview_find(buffer, "the link");
  g_assert_true(has_tag(&iter, "link"));
  g_assert_false(has_tag(&iter, "link-hover"));
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(view));
  for (guint i = 0; !motion && i < g_list_model_get_n_items(controllers); i++) {
    GtkEventController *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_MOTION(controller))
      motion = controller;
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(motion);
  gtk_text_iter_forward_chars(&iter, 2);
  /* Where the link is once the view is laid out (under load that takes a while): the point found
   * must lead back to the link. */
  gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  GtkTextIter back;
  do {
    run_for(20);
    gtk_text_view_get_iter_location(view, &iter, &where);
    gtk_text_view_get_iter_at_location(view, &back, where.x + 1, where.y + where.height / 2);
  } while ((where.height <= 0 || !has_tag(&back, "link")) && g_get_monotonic_time() < end);
  if (where.height > 0) {
    gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, where.x + 1, where.y + where.height / 2, &x,
                                          &y);
    g_signal_emit_by_name(motion, "motion", (double)x, (double)y);
    iter = preview_find(buffer, "the link");
    gtk_text_iter_forward_chars(&iter, 2);
    g_assert_true(has_tag(&iter, "link-hover"));
    g_signal_emit_by_name(motion, "leave");
    iter = preview_find(buffer, "the link");
    gtk_text_iter_forward_chars(&iter, 2);
    g_assert_false(has_tag(&iter, "link-hover"));
  }

  iter = preview_find(buffer, "int a_very_long");
  g_assert_true(has_tag(&iter, "pre"));
  GtkWrapMode wrap;
  g_object_get(gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), "pre"), "wrap-mode", &wrap, NULL);
  g_assert_cmpint(wrap, !=, GTK_WRAP_NONE); /* a long line wraps: the preview does not scroll sideways */

  /* Ctrl+= in a preview tab sizes the previews' text only, not the editors'; Ctrl+0 brings it back. */
  GtkTextTag *base = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), "base");
  double before, after;
  g_object_get(base, "size-points", &before, NULL);
  run_command(&app, "Zoom In");
  g_object_get(base, "size-points", &after, NULL);
  g_assert_cmpfloat_with_epsilon(app.settings.preview_scale, 1.1, 1e-9);
  g_assert_cmpfloat(app.settings.font_scale, ==, 1.0);
  g_assert_cmpfloat_with_epsilon(after, before * 1.1, 0.01); /* Pango keeps 1/1024 points */
  run_command(&app, "Reset Zoom");
  g_assert_cmpfloat(app.settings.preview_scale, ==, 1.0);
  g_assert_cmpfloat(app.settings.font_scale, ==, 1.0);

  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* The paintables (formulas) in the preview's buffer, in order; the caller frees the array. */
static GPtrArray *preview_formulas(GtkTextBuffer *buffer, GArray *offsets)
{
  GPtrArray *formulas = g_ptr_array_new();
  GtkTextIter iter;

  for (gtk_text_buffer_get_start_iter(buffer, &iter); !gtk_text_iter_is_end(&iter); gtk_text_iter_forward_char(&iter)) {
    GdkPaintable *paintable = gtk_text_iter_get_paintable(&iter);
    if (paintable) {
      int offset = gtk_text_iter_get_offset(&iter);
      g_ptr_array_add(formulas, paintable);
      g_array_append_val(offsets, offset);
    }
  }
  return formulas;
}

/* How far a tag at the iter lowers the text (a formula's depth), in Pango units. */
static int lowered(GtkTextIter *iter)
{
  GSList *tags = gtk_text_iter_get_tags(iter);
  int rise = 0;

  for (GSList *each = tags; each; each = each->next) {
    gboolean set;
    int value;
    g_object_get(each->data, "rise-set", &set, "rise", &value, NULL);
    if (set)
      rise = value;
  }
  g_slist_free(tags);
  return -rise;
}

/* TeX math in the preview: $...$ inline on the baseline (a fraction reaches below it), $$...$$ and
 * ```math centered on lines of their own, prices stay text, broken TeX still shows (too deep: nothing); a quote that
 * starts with [!WARNING] is an alert. Images and links with an empty target (half typed) show their text. */
static void test_preview_math(void)
{
  char *path = g_build_filename(app.project.root, "math.md", NULL);
  GString *deep = g_string_new("$");
  GArray *offsets = g_array_new(FALSE, FALSE, sizeof(int));
  GtkTextIter iter;

  for (int i = 0; i < 300; i++)
    g_string_append_c(deep, '{');
  g_string_append(deep, "x$\n\n");
  GString *sqrts = g_string_new("$"); /* nested through commands, no "{": cut, not a stack overflow */
  for (int i = 0; i < 100000; i++)
    g_string_append(sqrts, "\\sqrt");
  g_string_append(sqrts, " x$\n\n");
  char *text =
      g_strconcat("Empty targets ![alt]() and [a link]().\n\n| h |\n|---|\n| ![c]() [d]() |\n\n"
                  "Inline $x^2$ and $\\frac{a}{b}$ here.\n\n"
                  "$$\\sum_{i=1}^n i = \\frac{n(n+1)}{2}$$\n\n"
                  "```math\n\\begin{aligned} a &= b \\\\ c &= \\left( \\sqrt[3]{d} \\right) \\end{aligned}\n```\n\n"
                  "Broken $\\frac{\\left( {x \\foo$ and ",
                  deep->str,
                  "> [!WARNING]\n> careful [link](#x)\n\n"
                  "Costs $5 and $10.\n\n",
                  sqrts->str, "$\\hspace{1e999em}x$\n", NULL);
  g_assert_true(g_file_set_contents(path, text, -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);

  GPtrArray *formulas = preview_formulas(buffer, offsets);
  g_assert_cmpuint(formulas->len, ==, 7); /* the one 300 groups deep shows nothing, without crashing */
  g_assert_cmpint(gdk_paintable_get_intrinsic_width(g_ptr_array_index(formulas, 6)), <, 100000); /* 1e999em */
  GdkPaintable *square = g_ptr_array_index(formulas, 0), *fraction = g_ptr_array_index(formulas, 1);
  g_assert_cmpint(gdk_paintable_get_intrinsic_height(fraction), >, gdk_paintable_get_intrinsic_height(square));
  gtk_text_buffer_get_iter_at_offset(buffer, &iter, g_array_index(offsets, int, 1));
  g_assert_cmpint(lowered(&iter), >, 0); /* the denominator goes below the baseline */
  g_assert_false(has_tag(&iter, "math-display"));
  for (guint i = 2; i <= 3; i++) {
    gtk_text_buffer_get_iter_at_offset(buffer, &iter, g_array_index(offsets, int, i));
    g_assert_true(has_tag(&iter, "math-display"));
    g_assert_true(gtk_text_iter_starts_line(&iter));
  }
  GdkPaintable *aligned = g_ptr_array_index(formulas, 3);
  g_assert_cmpint(gdk_paintable_get_intrinsic_height(aligned), >, 2 * gdk_paintable_get_intrinsic_height(square));

  iter = preview_find(buffer, "Costs $5 and $10.");
  iter = preview_find(buffer, "Warning");
  g_assert_true(has_tag(&iter, "alert4"));
  g_assert_false(has_tag(&iter, "quote"));
  gtk_text_buffer_get_start_iter(buffer, &iter);
  g_assert_false(gtk_text_iter_forward_search(&iter, "[!WARNING]", 0, NULL, NULL, NULL));
  iter = preview_find(buffer, "link");
  g_assert_true(has_tag(&iter, "link"));

  g_ptr_array_free(formulas, TRUE);
  g_array_free(offsets, TRUE);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
  g_free(text);
  g_string_free(deep, TRUE);
  g_string_free(sqrts, TRUE);
}

/* The preview shows what GitHub shows: every HTML5 entity, :emoji:, raw HTML (formatting, <sub> and <sup>
 * raised, <kbd>, links, anchors, images, comments over several lines left out, GFM's filtered tags as
 * text), footnotes, <details> that a click on their summary opens, math and images in table cells, and a
 * caption over a diagram it cannot draw. */
static void test_preview_github(void)
{
  char *path = g_build_filename(app.project.root, "github.md", NULL);
  char *svg = g_build_filename(app.project.root, "badge.svg", NULL);
  GtkTextIter iter;
  GdkRectangle where;
  int x, y, pictures = 0;

  g_assert_true(g_file_set_contents(svg,
                                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"10\">"
                                    "<rect width=\"40\" height=\"10\" fill=\"#08c\"/></svg>",
                                    -1, NULL));
  g_assert_true(g_file_set_contents(
      path,
      "Entities &frac12; &NotEqualTilde; &#x1F600; &bogus; and :tada: but :no_such_emoji:\n\n"
      "Tags <ins>under</ins> H<sub>2</sub>O E=mc<sup>2</sup> <kbd>Ctrl</kbd> <a href=\"#end\">html link</a>\n\n"
      "<!-- a comment\nover > lines -->\n\n"
      "<p align=\"center\"><a href=\"https://example.com\"><img src=\"badge.svg\" alt=\"logo\"></a></p>\n\n"
      "A note[^n].\n\n"
      "<details>\n<summary>More</summary>\n\nsecret text\n\n</details>\n\n"
      "| a | b |\n|---|---|\n| $x^2$ | ![c](badge.svg) |\n\n"
      "```mermaid\ngraph TD; A-->B;\n```\n\n"
      "<script>alert(1)</script>\n\n"
      "<a name=\"end\"></a>The end.\n\n"
      "[^n]: The note's text.\n",
      -1, NULL));
  open_preview(&app, path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  gtk_widget_set_size_request(tab->page, 900, -1); /* the tests before may leave the preview narrow */
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(preview_rendered, buffer); /* once the view has its new width */
  iter = preview_find(buffer, "Entities ½ ≂̸ 😀 &bogus; and 🎉 but :no_such_emoji:");
  iter = preview_find(buffer, "under");
  g_assert_true(has_tag(&iter, "underline"));
  iter = preview_find(buffer, "2O");
  g_assert_true(has_tag(&iter, "sub"));
  iter = preview_find(buffer, "2 Ctrl");
  g_assert_true(has_tag(&iter, "sup"));
  iter = preview_find(buffer, "Ctrl");
  g_assert_true(has_tag(&iter, "code"));
  iter = preview_find(buffer, "html link");
  g_assert_true(has_tag(&iter, "link"));
  gtk_text_buffer_get_start_iter(buffer, &iter);
  g_assert_false(gtk_text_iter_forward_search(&iter, "comment", 0, NULL, NULL, NULL));
  g_assert_false(gtk_text_iter_forward_search(&iter, "lines", 0, NULL, NULL, NULL));
  g_assert_false(gtk_text_iter_forward_search(&iter, "[^n]", 0, NULL, NULL, NULL));
  iter = preview_find(buffer, "<script>alert(1)</script>");
  iter = preview_find(buffer, "Mermaid diagram");
  g_assert_true(has_tag(&iter, "caption"));
  iter = preview_find(buffer, "The note's text. ↩");
  iter = preview_find(buffer, "↩");
  g_assert_true(has_tag(&iter, "link"));

  for (gtk_text_buffer_get_start_iter(buffer, &iter); !gtk_text_iter_is_end(&iter); gtk_text_iter_forward_char(&iter)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    guint n = 0;
    GtkWidget **widgets = anchor ? gtk_text_child_anchor_get_widgets(anchor, &n) : NULL;
    if (n && GTK_IS_PICTURE(widgets[0]) && ++pictures == 1)
      g_assert_true(has_tag(&iter, "center")); /* <p align="center"> */
    g_free(widgets);
  }
  g_assert_cmpint(pictures, ==, 2);      /* the SVG drawn, and the one in the table's text */
  iter = preview_find(buffer, "a\tb\n"); /* the table's header: text, its cells at tab stops */
  g_assert_true(has_tag(&iter, "bold"));
  gtk_text_iter_forward_chars(&iter, 4); /* the row below: $x^2$ as a formula */
  g_assert_nonnull(gtk_text_iter_get_paintable(&iter));
  /* shown again (the theme changed, the file was saved): the table's tag is the one made before */
  int tags = gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer));
  preview_restyle(current_tab(&app));
  preview_restyle(current_tab(&app));
  g_assert_cmpint(gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer)), ==, tags);
  iter = preview_find(buffer, "a\tb\n");

  /* <details> is closed: its text is hidden until its summary is clicked. */
  iter = preview_find(buffer, "secret text");
  g_assert_true(has_tag(&iter, "hidden"));
  iter = preview_find(buffer, "▶  More");
  GtkGesture *click = NULL;
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(view));
  for (guint i = 0; !click && i < g_list_model_get_n_items(controllers); i++) {
    GtkEventController *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller))
      click = GTK_GESTURE(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(click);
  /* Wait until the summary stays put: pictures above it load late (slower still under ASan), and
     the lines they sit on grow after the summary has a first place. Found again each time: a picture
     that comes changes the text, and an iterator from before it is not valid any more. */
  gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  int still = 0;
  GdkRectangle before = { 0 };
  do {
    run_for(20);
    iter = preview_find(buffer, "▶  More");
    gtk_text_iter_forward_chars(&iter, 4);
    gtk_text_view_get_iter_location(view, &iter, &where);
    gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, where.x + 1, where.y + where.height / 2, &x,
                                          &y);
    still = where.height > 0 && where.y == before.y && where.height == before.height ? still + 1 : 0;
    before = where;
  } while (still < 5 && g_get_monotonic_time() < end);
  g_signal_emit_by_name(click, "released", 1, (double)x, (double)y);
  iter = preview_find(buffer, "secret text");
  g_assert_false(has_tag(&iter, "hidden"));
  iter = preview_find(buffer, "▼  More");

  gtk_widget_set_size_request(tab->page, -1, -1);
  remove_tab(tab);
  g_unlink(path);
  g_unlink(svg);
  g_free(svg);
  g_free(path);
}

#define LONG_CELL                                                                                                      \
  "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron pi rho sigma tau upsilon phi chi psi omega"

/* The long cell is laid out over several lines (the table is wider than the view). */
static gboolean long_cell_wrapped(gconstpointer buffer)
{
  GtkTextIter start;

  gtk_text_buffer_get_start_iter((GtkTextBuffer *)buffer, &start);
  return gtk_text_iter_forward_search(&start, "omega\n", 0, NULL, NULL, NULL) &&
         !gtk_text_iter_forward_search(&start, LONG_CELL, 0, NULL, NULL, NULL);
}

/* A table's cells as lines: one that fits is one line, a <br> breaks one in two, and a cell wider than the
 * view wraps over several (only then are its words measured). */
static void test_preview_table_lines(void)
{
  char *path = g_build_filename(app.project.root, "table-lines.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "| h1 | h2 |\n|---|---|\n| one<br>two | x |\n\n"
                                    "| w |\n|---|\n| " LONG_CELL " |\n",
                                    -1, NULL));
  open_preview(&app, path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  gtk_widget_set_size_request(tab->page, 300, -1);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(long_cell_wrapped, buffer);
  g_assert_true(long_cell_wrapped(buffer));
  preview_find(buffer, "h1\th2\n");
  preview_find(buffer, "one\tx\ntwo\t\n");
  gtk_widget_set_size_request(tab->page, -1, -1);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* The tab stops (as text) of the line at the n-th needle in the preview: its table's column edges. Free it. */
static char *table_tabs(GtkTextBuffer *buffer, const char *needle, int n)
{
  GtkTextIter iter, end;
  char *tabs = NULL;

  gtk_text_buffer_get_start_iter(buffer, &iter);
  for (int i = 0; i <= n; i++) {
    g_assert_true(gtk_text_iter_forward_search(&iter, needle, 0, &iter, &end, NULL));
    if (i < n)
      iter = end;
  }
  GSList *tags = gtk_text_iter_get_tags(&iter);
  for (GSList *each = tags; each && !tabs; each = each->next) {
    gboolean set;
    PangoTabArray *array = NULL;
    g_object_get(each->data, "tabs-set", &set, "tabs", &array, NULL);
    if (set && array)
      tabs = pango_tab_array_to_string(array);
    if (array)
      pango_tab_array_free(array);
  }
  g_slist_free(tags);
  g_assert_nonnull(tabs);
  return tabs;
}

/* Cells measured once per render for the same text and styles: an identical table gets the same columns, the
 * same text in code (another font) or in a header (bold) gets its own width. */
static void test_preview_table_widths(void)
{
  char *path = g_build_filename(app.project.root, "table-widths.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "| h | v |\n|---|---|\n| wwwwwwww | one |\n\n"
                                    "| h | v |\n|---|---|\n| wwwwwwww | two |\n\n"
                                    "| h | v |\n|---|---|\n| `wwwwwwww` | three |\n\n"
                                    "| wwwwwwww | v |\n|---|---|\n| h | four |\n",
                                    -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextBuffer *buffer =
      gtk_text_view_get_buffer(GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page))));
  char *one = table_tabs(buffer, "wwwwwwww\tone", 0), *two = table_tabs(buffer, "wwwwwwww\ttwo", 0);
  char *code = table_tabs(buffer, "\tthree", 0), *head = table_tabs(buffer, "h\tfour", 0);
  g_assert_cmpstr(one, ==, two);
  g_assert_cmpstr(one, !=, code);
#ifndef G_OS_WIN32 /* its hinted letters are whole pixels wide, a bold w as wide as a regular one */
  g_assert_cmpstr(one, !=, head);
#endif
  g_free(one);
  g_free(two);
  g_free(code);
  g_free(head);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* The foreground of each of the preview's characters up to the text "end of it", as one string. Free it. */
static char *preview_foregrounds(GtkTextBuffer *buffer)
{
  GtkTextIter iter, end;
  GString *all = g_string_new(NULL);

  gtk_text_buffer_get_start_iter(buffer, &iter);
  g_assert_true(gtk_text_iter_forward_search(&iter, "end of it", 0, &end, NULL, NULL));
  for (; !gtk_text_iter_equal(&iter, &end); gtk_text_iter_forward_char(&iter)) {
    GSList *tags = gtk_text_iter_get_tags(&iter);
    char *color = NULL;
    for (GSList *each = tags; each; each = each->next) { /* the last one with a color wins */
      GdkRGBA *rgba = NULL;
      gboolean set;
      g_object_get(each->data, "foreground-set", &set, "foreground-rgba", &rgba, NULL);
      if (set && rgba) {
        g_free(color);
        color = gdk_rgba_to_string(rgba);
      }
      g_clear_pointer(&rgba, gdk_rgba_free);
    }
    g_string_append_printf(all, "%x %s\n", gtk_text_iter_get_char(&iter), color ? color : "-");
    g_free(color);
    g_slist_free(tags);
  }
  return g_string_free(all, FALSE);
}

static gboolean says_more(gconstpointer buffer)
{
  GtkTextIter start;

  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER((gpointer)buffer), &start);
  return gtk_text_iter_forward_search(&start, "one more line", 0, NULL, NULL, NULL);
}

/* Rendered again, a preview reuses its code's colors and its cells' widths: they are the same as the first
 * time, and none is kept once the code is another. */
static void test_preview_again(void)
{
#define AGAIN_CODE "```c\n/* ğüş */ int a = 1; /* ğ */\nreturn \"x\";\n```\n\n"
#define AGAIN_TABLE "| h | v |\n|---|---|\n| wwwwwwww | one |\n\nend of it\n\n"
  char *path = g_build_filename(app.project.root, "again.md", NULL);

  g_assert_true(g_file_set_contents(path, AGAIN_CODE AGAIN_CODE AGAIN_TABLE, -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextBuffer *buffer =
      gtk_text_view_get_buffer(GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page))));
  char *first = preview_foregrounds(buffer), *tabs = table_tabs(buffer, "wwwwwwww\tone", 0);
  char **lines = g_strsplit(first, "\n", -1);
  g_assert_cmpstr(strchr(lines[0], ' '), !=, strchr(lines[10], ' ')); /* a comment and "int" */
  g_strfreev(lines);

  g_assert_true(g_file_set_contents(path, AGAIN_CODE AGAIN_CODE AGAIN_TABLE "one more line\n", -1, NULL));
  run_until(says_more, buffer);
  g_assert_true(says_more(buffer));
  char *again = preview_foregrounds(buffer), *tabs_again = table_tabs(buffer, "wwwwwwww\tone", 0);
  g_assert_cmpstr(again, ==, first);
  g_assert_cmpstr(tabs_again, ==, tabs);
  g_free(again);
  g_free(tabs_again);

  preview_restyle(tab); /* nothing kept: the same colors from the start */
  again = preview_foregrounds(buffer);
  g_assert_cmpstr(again, ==, first);
  g_free(again);
  g_free(first);
  g_free(tabs);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* How many times needle is in the preview's text. */
static int count_text(GtkTextBuffer *buffer, const char *needle)
{
  GtkTextIter iter, end;
  int n = 0;

  gtk_text_buffer_get_start_iter(buffer, &iter);
  while (gtk_text_iter_forward_search(&iter, needle, 0, NULL, &end, NULL)) {
    n++;
    iter = end;
  }
  return n;
}

static gboolean all_tables_laid_out(gconstpointer buffer)
{
  return count_text((GtkTextBuffer *)buffer, "Key\tWhat\n") == 300 &&
         count_text((GtkTextBuffer *)buffer, "Ctrl+5\u2009\tdoes") == 300;
}

static gboolean picture_shown(gconstpointer view)
{
  return find_widget(GTK_WIDGET(view), GTK_TYPE_PICTURE, NULL, NULL) != NULL;
}

/* Whether the text at iter has a color of a code block's highlighting. */
static gboolean colored(const GtkTextIter *iter)
{
  GSList *tags = gtk_text_iter_get_tags(iter);
  gboolean found = FALSE;

  for (GSList *each = tags; each; each = each->next) {
    gboolean set;
    char *name;
    g_object_get(each->data, "foreground-set", &set, "name", &name, NULL);
    found |= set && !name; /* the copies of the style scheme's colors have no names */
    g_free(name);
  }
  g_slist_free(tags);
  return found;
}

/* The first picture's paintable in a preview, or NULL. */
static GdkPaintable *first_picture(GtkTextBuffer *buffer)
{
  GtkTextIter iter;

  for (gtk_text_buffer_get_start_iter(buffer, &iter); !gtk_text_iter_is_end(&iter); gtk_text_iter_forward_char(&iter)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    guint n = 0;
    GtkWidget **widgets = anchor ? gtk_text_child_anchor_get_widgets(anchor, &n) : NULL;
    GdkPaintable *paintable =
        n && GTK_IS_PICTURE(widgets[0]) ? gtk_picture_get_paintable(GTK_PICTURE(widgets[0])) : NULL;
    g_free(widgets);
    if (paintable)
      return paintable;
  }
  return NULL;
}

static gboolean picture_there(gconstpointer buffer)
{
  return first_picture((GtkTextBuffer *)buffer) != NULL;
}

/* An SVG's <text> is drawn (a badge's label): black letters on a white box. */
static void test_preview_svg_text(void)
{
  char *svg = g_build_filename(app.project.root, "label.svg", NULL);
  char *path = g_build_filename(app.project.root, "svg.md", NULL);

  g_assert_true(g_file_set_contents(svg,
                                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"30\">"
                                    "<rect width=\"80\" height=\"30\" fill=\"#fff\"/>"
                                    "<text x=\"6\" y=\"22\" font-size=\"20\" fill=\"#000\">SVG</text></svg>",
                                    -1, NULL));
  g_assert_true(g_file_set_contents(path, "![label](label.svg)\n", -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(picture_there, buffer); /* decoded in a thread */
  GdkPaintable *paintable = first_picture(buffer);
  g_assert_nonnull(paintable);

  GtkSnapshot *snapshot = gtk_snapshot_new();
  gdk_paintable_snapshot(paintable, snapshot, 80, 30);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 80, 30);
  cairo_t *cr = cairo_create(surface);
  gsk_render_node_draw(node, cr);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  int dark = 0, stride = cairo_image_surface_get_stride(surface);
  const guchar *data = cairo_image_surface_get_data(surface);
  for (int y = 0; y < 30; y++)
    for (int x = 0; x < 80; x++) {
      const guchar *px = data + y * stride + 4 * x; /* B, G, R, A */
      dark += px[3] > 200 && px[0] < 80 && px[1] < 80 && px[2] < 80;
    }
  g_assert_cmpint(dark, >, 30); /* the letters: without them the box is all white */
  cairo_surface_destroy(surface);
  gsk_render_node_unref(node);

  remove_tab(tab);
  g_unlink(path);
  g_unlink(svg);
  g_free(path);
  g_free(svg);
}

/* "Second" laid out below the line of "First": the text view lays its lines out a bit at a time when
 * idle, and gives a line not laid out yet a place that is a guess (under ASan, 100 ms after the preview
 * was rendered, 14 px below "First", which is 19 px high). */
static gboolean second_below_first(gconstpointer data)
{
  GtkTextView *view = (GtkTextView *)data;
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GdkRectangle first, second;
  GtkTextIter iter = preview_find(buffer, "First");

  gtk_text_view_get_iter_location(view, &iter, &first);
  iter = preview_find(buffer, "Second");
  gtk_text_view_get_iter_location(view, &iter, &second);
  return second.y >= first.y + first.height;
}

/* A list item's text lines up: its first line after the marker (a tab), its wrapped lines and its next
 * paragraphs all start at the same x, and a loose list's paragraphs are apart. */
static void test_preview_lists(void)
{
  char *path = g_build_filename(app.project.root, "lists.md", NULL);

  g_assert_true(
      g_file_set_contents(path,
                          "- First item.\n\n  Second paragraph.\n\n- Next item.\n\n"
                          "10. Ten\n11. Eleven\n\n"
                          "- Item:\n\n  <details>\n  <summary>Toggle</summary>\n\n  Hidden.\n\n  </details>\n",
                          -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GdkRectangle first, second, next, ten, eleven;
  run_until(second_below_first, view);
  GtkTextIter iter = preview_find(buffer, "First");

  gtk_text_view_get_iter_location(view, &iter, &first);
  iter = preview_find(buffer, "Second");
  gtk_text_view_get_iter_location(view, &iter, &second);
  iter = preview_find(buffer, "Next");
  gtk_text_view_get_iter_location(view, &iter, &next);
  g_assert_cmpint(second.x, ==, first.x);
  g_assert_cmpint(next.x, ==, first.x);
  g_assert_cmpint(second.y - first.y, >, first.height + 10); /* a gap between the item's paragraphs */
  iter = preview_find(buffer, "Ten");
  gtk_text_view_get_iter_location(view, &iter, &ten);
  iter = preview_find(buffer, "Eleven");
  gtk_text_view_get_iter_location(view, &iter, &eleven);
  g_assert_cmpint(ten.x, ==, eleven.x);
  GdkRectangle arrow;
  iter = preview_find(buffer, "▶  Toggle"); /* a <details> in an item: under the item's text */
  gtk_text_view_get_iter_location(view, &iter, &arrow);
  g_assert_cmpint(arrow.x, ==, first.x);

  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* Inline HTML left open ends with its Markdown block: a stray <b>, <i>, <a> or <h1> written in a raw HTML
 * block (one started by a custom tag) does not style the rest of the document, while a <div align>
 * around Markdown blocks still centers them. */
static void test_preview_html_scope(void)
{
  char *path = g_build_filename(app.project.root, "scope.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "<my-instructions>\n"
                                    "Use <b>bold, <i>italic, <a href=\"https://example.com\">links and <h1>titles\n"
                                    "</my-instructions>\n\n"
                                    "After the block.\n\n"
                                    "<other-block>\n"
                                    "A <b>stray tag, then <p> and <li> left open too\n"
                                    "</other-block>\n\n"
                                    "After the second block.\n\n"
                                    "<div align=\"center\">\n\n"
                                    "Centered text.\n\n"
                                    "</div>\n\n"
                                    "Plain again.\n",
                                    -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);

  GtkTextIter iter = preview_find(buffer, "titles");
  g_assert_true(has_tag(&iter, "bold"));
  g_assert_true(has_tag(&iter, "h1"));
  iter = preview_find(buffer, "After");
  static const char *const leaked[] = { "bold", "italic", "link", "h1" };
  for (gsize i = 0; i < G_N_ELEMENTS(leaked); i++)
    g_assert_false(has_tag(&iter, leaked[i]));
  iter = preview_find(buffer, "After the second block"); /* the <b> ends even under the <p> and <li> */
  g_assert_false(has_tag(&iter, "bold"));
  iter = preview_find(buffer, "Centered");
  g_assert_true(has_tag(&iter, "center"));
  iter = preview_find(buffer, "Plain again");
  g_assert_false(has_tag(&iter, "center"));

  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* One paragraph holding thousands of inline code spans (a long line of JSON, say) draws quickly: every
 * position asked of that paragraph's layout costs its whole length, so its code gets the text's own
 * background instead of the rounded box drawn below it, which short paragraphs keep. */
static void test_preview_long_paragraph(void)
{
  char *path = g_build_filename(app.project.root, "long.md", NULL);
  GString *text = g_string_new("# Long\n\nA short `pill` here.\n\n");

  for (int i = 0; i < 4000; i++)
    g_string_append_printf(text, "word `code_%d` and ", i);
  g_string_append(text, "the end.\n");
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  gint64 opened = g_get_monotonic_time();
  open_preview_rendered(path);
  g_test_message("rendered in %.1f s", (g_get_monotonic_time() - opened) / 1e6);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkTextIter iter = preview_find(buffer, "pill");
  g_assert_false(has_tag(&iter, "code-flat")); /* a short paragraph's code: a rounded box below the text */
  iter = preview_find(buffer, "code_2000");
  g_assert_true(has_tag(&iter, "code-flat")); /* the long one's: the text's own background */
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
  gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment) / 2);
  run_for(300);

  /* The view's own drawing, as a frame would ask for it. */
  g_assert_cmpint(gtk_widget_get_height(GTK_WIDGET(view)), >, 0);
  GtkSnapshot *snapshot = gtk_snapshot_new();
  gint64 start = g_get_monotonic_time();
  GTK_WIDGET_GET_CLASS(view)->snapshot(GTK_WIDGET(view), snapshot);
  gint64 took = g_get_monotonic_time() - start;
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  g_assert_nonnull(node);
  g_assert_cmpint(took, <, time_scale() * G_USEC_PER_SEC); /* drawing each letter's place took seconds */

  gsk_render_node_unref(node);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
  g_string_free(text, TRUE);
}

/* A big file opens without the window stopping: its hundreds of tables are text in the buffer, a local
 * image is decoded in a thread (its alt text shows meanwhile), and code blocks of several languages are
 * still colored. */
static void test_preview_big(void)
{
  static const guchar pixel[] = {
    /* a 1×1 PNG */
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00,
    0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x00, 0x05, 0x00, 0x01, 0xff,
    0x89, 0x99, 0x3d, 0x1d, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
  };
  char *png = g_build_filename(app.project.root, "shot.png", NULL);
  char *path = g_build_filename(app.project.root, "big.md", NULL);
  GString *text = g_string_new("![a shot](shot.png)\n\n");

  g_assert_true(g_file_set_contents(png, (const char *)pixel, sizeof pixel, NULL));
  for (int i = 0; i < 300; i++) {
    g_string_append_printf(text, "## Part %d\n\nSome `code` here.\n\n| Key | What |\n|---|---|\n", i);
    for (int row = 0; row < 6; row++)
      g_string_append_printf(text, "| `Ctrl+%d` | does thing %d with some longer words |\n", row, row);
    g_string_append(text, i % 2 ? "\n```python\nwhile True:\n    pass\n```\n\n" : "\n```c\nreturn 0;\n```\n\n");
  }
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  open_preview(&app, path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  g_assert_false(picture_shown(view)); /* being decoded */
  run_until(picture_shown, view);
  g_assert_true(picture_shown(view));

  /* the tables are text: all of them there, each row a line of its cells at tab stops */
  gtk_widget_set_size_request(tab->page, 900, -1); /* the tests before may leave the preview narrow */
  run_until(all_tables_laid_out, buffer);          /* laid out again for its new width */
  g_assert_cmpint(count_text(buffer, "Key\tWhat\n"), ==, 300);
  g_assert_cmpint(count_text(buffer, "Ctrl+5\u2009\tdoes"), ==, 300);

  GtkTextIter iter = preview_find(buffer, "return 0;");
  g_assert_true(colored(&iter));
  iter = preview_find(buffer, "while True:");
  g_assert_true(colored(&iter));

  gtk_widget_set_size_request(tab->page, -1, -1);
  remove_tab(tab);
  g_unlink(path);
  g_unlink(png);
  g_string_free(text, TRUE);
  g_free(path);
  g_free(png);
}

/* Images open in a tab that shows them (temporary from a single click, like editors), not as text; an
 * SVG opens in an editor and its preview draws it; a PDF or an archive does not open as text. */
static void test_open_images(void)
{
  char *png = g_build_filename(app.project.root, "pixel.png", NULL);
  char *svg = g_build_filename(app.project.root, "shape.svg", NULL);
  char *pdf = g_build_filename(app.project.root, "missing.pdf", NULL); /* missing: no app starts */
  char *zip = g_build_filename(app.project.root, "missing.tar.gz", NULL);
  static const guchar pixel[] = {
    /* a 1×1 PNG */
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00,
    0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x00, 0x05, 0x00, 0x01, 0xff,
    0x89, 0x99, 0x3d, 0x1d, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
  };
  GtkTextIter iter;

  g_assert_true(g_file_set_contents(png, (const char *)pixel, sizeof pixel, NULL));
  g_assert_true(g_file_set_contents(
      svg, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"4\"><rect width=\"8\" height=\"4\"/></svg>",
      -1, NULL));

  open_file_temporary(&app, png);
  run_for(100);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  g_assert_true(tab->temporary);
  g_assert_cmpstr(gtk_label_get_text(tab->label), ==, "pixel.png");
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  gtk_text_buffer_get_start_iter(buffer, &iter);
  g_assert_nonnull(gtk_text_iter_get_child_anchor(&iter));
  iter = preview_find(buffer, "1 × 1 · ");
  open_file(&app, png); /* opened on purpose: kept */
  g_assert_true(current_tab(&app) == tab);
  g_assert_false(tab->temporary);
  remove_tab(tab);

  open_file(&app, svg);
  tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_EDITOR); /* SVG is text */
  run_command(&app, "Markdown Preview");
  Tab *drawn = current_tab(&app);
  g_assert_true(drawn->kind == TAB_PREVIEW);
  view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(drawn->page)));
  iter = preview_find(gtk_text_view_get_buffer(view), "8 × 4 · ");
  remove_tab(drawn);
  remove_tab(tab);

  int tabs = tab_count(&app);
  open_file(&app, pdf);
  open_file_temporary(&app, zip);
  g_assert_cmpint(tab_count(&app), ==, tabs);

  g_unlink(png);
  g_unlink(svg);
  g_free(zip);
  g_free(pdf);
  g_free(svg);
  g_free(png);
}

/* A renamed theme's old id (in a settings.ini from before) gives its new one. */
static void test_theme_renamed(void)
{
  g_assert_cmpstr(palette_known_id("barbie"), ==, "pink");
  g_assert_cmpstr(palette_known_id("windows-95"), ==, "retro-gray");
  g_assert_cmpstr(palette_known_id("hotdog-stand"), ==, "hot-red");
  g_assert_cmpstr(palette_known_id("game-boy"), ==, "handheld-green");
  g_assert_cmpstr(palette_known_id("commodore-64"), ==, "8-bit-blue");
  g_assert_cmpstr(palette_known_id("matrix"), ==, "green-rain");
  g_assert_cmpstr(palette_known_id("dark-modern"), ==, "dark-classic");
  g_assert_cmpstr(palette_known_id("dracula"), ==, "dracula");
  g_assert_cmpstr(palette_known_id("no-such-theme"), ==, "dark-classic");
}

/* Insane Dark: pure black panels and frame, with its own cursor color in the editor's scheme. */
static void test_theme_insane_dark(void)
{
  char *saved = g_strdup(app.settings.color_theme);
  GtkSourceStyle *style;
  char *foreground = NULL;

  color_theme_apply(&app, "insane-dark");
  g_assert_cmpstr(palette_id(), ==, "insane-dark");
  g_assert_cmpstr(palette_hex(PAL_PANEL), ==, "#000000");
  g_assert_cmpstr(palette_hex(PAL_FRAME), ==, "#000000");
  style = gtk_source_style_scheme_get_style(palette_scheme(&app), "cursor");
  g_assert_nonnull(style);
  g_object_get(style, "foreground", &foreground, NULL);
  g_assert_cmpint(g_ascii_strcasecmp(foreground, "#ff9f1c"), ==, 0);
  g_free(foreground);
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* The color drawn in the middle of widget with the card it is on: the card is drawn here, as Broadway draws no
 * frames without a browser. Its alpha is 0 when nothing is drawn there. */
static GdkRGBA drawn_color(GtkWidget *widget)
{
  GtkWidget *card = widget, *window = GTK_WIDGET(app.window);
  graphene_point_t at;
  GdkRGBA color = { 0 };

  gtk_widget_measure(window, GTK_ORIENTATION_HORIZONTAL, -1, NULL, NULL, NULL, NULL);
  gtk_widget_allocate(window, 1400, 900, -1, NULL); /* nor does it lay anything out */
  graphene_point_t middle = { gtk_widget_get_width(widget) / 2.0f, gtk_widget_get_height(widget) / 2.0f };
  while (card && !gtk_widget_has_css_class(card, "tcode-card"))
    card = gtk_widget_get_parent(card);
  g_assert_nonnull(card);
  GtkWidget *parent = gtk_widget_get_parent(card);
  g_assert_true(gtk_widget_compute_point(widget, parent, &middle, &at));
  GtkSnapshot *snapshot = gtk_snapshot_new();
  gtk_widget_snapshot_child(parent, card, snapshot);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  if (node) {
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(surface);
    cairo_translate(cr, -(int)at.x, -(int)at.y);
    gsk_render_node_draw(node, cr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    const guchar *px = cairo_image_surface_get_data(surface); /* B, G, R, A */
    color = (GdkRGBA){ px[2] / 255.0f, px[1] / 255.0f, px[0] / 255.0f, px[3] / 255.0f };
    cairo_surface_destroy(surface);
    gsk_render_node_unref(node);
  }
  return color;
}

/* The terminal's background is the theme's panel color, not the one in VTE's own CSS (#1e1e1e). */
static void test_theme_terminal_background(void)
{
  char *saved = g_strdup(app.settings.color_theme);
  gboolean shown = gtk_widget_get_visible(app.shell.panel);

  set_pane_visible(&app, app.shell.panel, TRUE);
  color_theme_apply(&app, "ayu-dark");
  run_for(300);
  GdkRGBA drawn = drawn_color(GTK_WIDGET(app.shell.term));
  const GdkRGBA *panel = palette_rgba(PAL_PANEL);
  g_assert_cmpfloat_with_epsilon(drawn.alpha, 1, 0.01);
  g_assert_cmpfloat_with_epsilon(drawn.red, panel->red, 0.01);
  g_assert_cmpfloat_with_epsilon(drawn.green, panel->green, 0.01);
  g_assert_cmpfloat_with_epsilon(drawn.blue, panel->blue, 0.01);
  color_theme_apply(&app, saved);
  set_pane_visible(&app, app.shell.panel, shown);
  g_free(saved);
}

/* One page fades into the next; a page asked for while the card is hidden is the one it opens with. */
static void test_panel_fades(void)
{
  Dock *dock = panel_dock(&app, "outline");
  gboolean shown = panel_shown(&app, "outline");

  g_assert_nonnull(dock);
  g_assert_cmpint(gtk_stack_get_transition_type(dock->stack), ==, GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  g_assert_cmpuint(gtk_stack_get_transition_duration(dock->stack), ==, PANEL_FADE_MS);
  hide_dock(dock);
  g_assert_cmpfloat(gtk_widget_get_opacity(dock->card), ==, 1); /* hidden in the middle of a fade or not */
  show_sidebar_page(&app, "outline");
  g_assert_true(panel_shown(&app, "outline"));
  g_assert_false(gtk_stack_get_transition_running(dock->stack));
  if (!shown)
    hide_dock(dock);
}

/* The black and white themes after Insane Dark: each one applies with its own panel color and cursor. */
static void test_theme_extreme_family(void)
{
  static const char *const themes[][3] = { { "insane-light", "#ffffff", "#ff3d00" },
                                           { "ember-black", "#000000", "#ff6a00" },
                                           { "ultraviolet", "#05000a", "#ff2fd6" },
                                           { "abyss-blue", "#000510", "#00e0ff" } };
  char *saved = g_strdup(app.settings.color_theme);

  for (size_t i = 0; i < G_N_ELEMENTS(themes); i++) {
    GtkSourceStyle *style;
    char *foreground = NULL;

    color_theme_apply(&app, themes[i][0]);
    g_assert_cmpstr(palette_id(), ==, themes[i][0]);
    g_assert_cmpstr(palette_hex(PAL_PANEL), ==, themes[i][1]);
    style = gtk_source_style_scheme_get_style(palette_scheme(&app), "cursor");
    g_assert_nonnull(style);
    g_object_get(style, "foreground", &foreground, NULL);
    g_assert_cmpint(g_ascii_strcasecmp(foreground, themes[i][2]), ==, 0);
    g_free(foreground);
  }
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* The selection's color at the given point of a view, drawn as the screen would show it. */
static void view_pixel(GtkWidget *view, int x, int y, guchar pixel[4])
{
  int width = gtk_widget_get_width(view), height = gtk_widget_get_height(view);
  GdkPaintable *paintable = gtk_widget_paintable_new(view);
  GtkSnapshot *snapshot = gtk_snapshot_new();
  gdk_paintable_snapshot(paintable, snapshot, width, height);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  GskRenderer *renderer = gtk_native_get_renderer(gtk_widget_get_native(view));
  GdkTexture *texture = gsk_renderer_render_texture(renderer, node, &GRAPHENE_RECT_INIT(0, 0, width, height));
  GdkTextureDownloader *downloader = gdk_texture_downloader_new(texture);
  gsize stride;

  gdk_texture_downloader_set_format(downloader, GDK_MEMORY_R8G8B8A8);
  GBytes *bytes = gdk_texture_downloader_download_bytes(downloader, &stride);
  memcpy(pixel, (const guchar *)g_bytes_get_data(bytes, NULL) + y * stride + x * 4, 4);
  g_bytes_unref(bytes);
  gdk_texture_downloader_free(downloader);
  g_object_unref(texture);
  gsk_render_node_unref(node);
  g_object_unref(paintable);
}

/* The view has its size, and room for its last line. */
static gboolean last_line_in_view(gconstpointer data)
{
  GtkTextView *view = GTK_TEXT_VIEW(data);
  GtkTextIter end;
  GdkRectangle at;

  gtk_text_buffer_get_end_iter(gtk_text_view_get_buffer(view), &end);
  gtk_text_view_get_iter_location(view, &end, &at);
  return gtk_widget_get_width(GTK_WIDGET(view)) > 0 && at.y > 0 &&
         at.y + at.height <= gtk_widget_get_height(GTK_WIDGET(view));
}

/* A preview's alerts: each title has its icon drawn in the alert's color, in the wide space it starts with.
 * Task lists: a box drawn over each unseen ☐ or ☑. */
static void test_preview_alert_icons(void)
{
  static const char *const titles[] = { "Note", "Tip", "Important", "Warning", "Caution", "open", "done" };
  char *path = g_build_filename(app.project.root, "alerts.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "> [!NOTE]\n> one\n\n> [!TIP]\n> two\n\n> [!IMPORTANT]\n> three\n\n"
                                    "> [!WARNING]\n> four\n\n> [!CAUTION]\n> five\n\n- [ ] open\n- [x] done\n",
                                    -1, NULL));
  open_preview_rendered(path);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(current_tab(&app)->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(last_line_in_view, view); /* a slow runner has not given it a size yet */
  g_assert_true(last_line_in_view(view));

  /* what the view draws below its text, in the buffer's coordinates: the main window itself may not be drawn */
  int width = gtk_widget_get_width(GTK_WIDGET(view)), height = gtk_widget_get_height(GTK_WIDGET(view));
  GtkSnapshot *snapshot = gtk_snapshot_new();
  GTK_TEXT_VIEW_GET_CLASS(view)->snapshot_layer(view, GTK_TEXT_VIEW_LAYER_BELOW_TEXT, snapshot);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  g_assert_nonnull(node);
  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *cr = cairo_create(surface);
  gsk_render_node_draw(node, cr);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  gsk_render_node_unref(node);
  const guchar *data = cairo_image_surface_get_data(surface);
  int stride = cairo_image_surface_get_stride(surface);

  for (int i = 0; i < (int)G_N_ELEMENTS(titles); i++) {
    GtkTextIter iter = preview_find(buffer, titles[i]);
    GdkRectangle at;
    int colored = 0;

    gtk_text_iter_backward_chars(&iter, 2);
    g_assert_cmpuint(gtk_text_iter_get_char(&iter), ==, i < 5 ? 0x2003 : i == 5 ? 0x2610 : 0x2611);
    g_assert_true(i < 5 || has_tag(&iter, "unseen"));
    gtk_text_view_get_iter_location(view, &iter, &at);
    g_assert_cmpint(at.width, >, 0);
    int right = MIN(at.x + MAX(at.width, 16), width); /* a task's box is wider than its ☐ in some fonts */
    g_assert_cmpint(at.y + at.height, <=, height);
    const GdkRGBA *want = i < 5 ? preview_alert_color(i + 1) : palette_rgba(i == 5 ? PAL_FG_DIM : PAL_ACCENT);
    for (int y = at.y; y < at.y + at.height; y++)
      for (int x = at.x; x < right; x++) {
        const guchar *px = data + y * stride + 4 * x; /* B, G, R, times A */
        colored += px[3] > 100 && ABS(px[2] - want->red * px[3]) < 12 && ABS(px[1] - want->green * px[3]) < 12 &&
                   ABS(px[0] - want->blue * px[3]) < 12;
      }
    g_test_message("%s: %d pixels in its color, %d wide", titles[i], colored, at.width);
    g_assert_cmpint(colored, >, 15);
  }
  cairo_surface_destroy(surface);
  close_everything();
  g_unlink(path);
  g_free(path);
}

/* The view is shown with its size and the focus: view_pixel has something to render. */
static gboolean view_drawn(gconstpointer view)
{
  GtkWidget *widget = (GtkWidget *)view;

  return gtk_widget_get_mapped(widget) && gtk_widget_has_focus(widget) && gtk_widget_get_width(widget) > 0 &&
         gtk_widget_get_height(widget) > 0;
}

static void assert_pixel_near(const guchar pixel[4], GdkRGBA want)
{
  g_assert_cmpint(ABS(pixel[0] - (int)(want.red * 255 + .5)), <=, 3);
  g_assert_cmpint(ABS(pixel[1] - (int)(want.green * 255 + .5)), <=, 3);
  g_assert_cmpint(ABS(pixel[2] - (int)(want.blue * 255 + .5)), <=, 3);
}

/* An editor's selection drawn in a window of its own (the main window is not drawn here): the pixel at
 * the top of eight selected spaces, between two of them (no letter or space mark there), and the
 * unselected background under it. */
static void selection_pixel(guchar pixel[4], guchar background[4])
{
  GtkWidget *window = gtk_window_new();
  GtkTextView *view = GTK_TEXT_VIEW(gtk_source_view_new());
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkTextIter start, end;
  GdkRectangle at;

  gtk_widget_add_css_class(GTK_WIDGET(view), "tcode-source");
  gtk_source_buffer_set_style_scheme(GTK_SOURCE_BUFFER(buffer), palette_scheme(&app));
  gtk_text_buffer_set_text(buffer, "        x\ntwo\n", -1);
  gtk_window_set_default_size(GTK_WINDOW(window), 200, 100);
  gtk_window_set_child(GTK_WINDOW(window), GTK_WIDGET(view));
  gtk_window_present(GTK_WINDOW(window));
  gtk_text_buffer_get_start_iter(buffer, &start);
  end = start;
  gtk_text_iter_forward_chars(&end, 8);
  gtk_text_buffer_select_range(buffer, &start, &end);
  gtk_widget_grab_focus(GTK_WIDGET(view));
  run_for(100);
  run_until(view_drawn, view); /* a slow run (ASan) may need longer before there is anything to render */
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(view)));
  gtk_text_view_get_iter_location(view, &end, &at);
  gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, at.x / 2, at.y + 2, &at.x, &at.y);
  view_pixel(GTK_WIDGET(view), at.x, at.y, pixel);
  view_pixel(GTK_WIDGET(view), at.x, at.y + at.height, background); /* after "two", unselected */
  gtk_window_destroy(GTK_WINDOW(window)); /* no main loop turn here: the caller reads the theme's colors */
}

/* The editor's selection is the theme's accent color at the "Selection opacity" setting, over the text
 * (GtkSourceView alone draws its scheme's selection at 30%, too faint on dark themes). */
static void test_selection_opacity(void)
{
  static const int levels[] = { 100, 50, 0 };
  int opacity = app.settings.selection_opacity;
  guchar pixel[4], background[4];

  /* The theme stays: settings.ini, which earlier tests wrote, may set it back meanwhile. */
  open_kept("selected.txt"); /* the editors' CSS is there once one has opened */
  remove_tab(current_tab(&app));
  for (size_t i = 0; i < G_N_ELEMENTS(levels); i++) {
    double share = levels[i] / 100.0;
    /* drawn again when the theme changed meanwhile (settings.ini, which earlier tests wrote, sets it back,
     * and the opacity with it: set again on every try) */
    for (int tries = 0; tries < 5; tries++) {
      const char *theme = palette_id();
      app.settings.selection_opacity = levels[i];
      editor_view_set_selection(&app);
      selection_pixel(pixel, background);
      if (g_strcmp0(theme, palette_id()) == 0)
        break;
    }
    /* the accent as drawn: read after drawing, with no main loop turn between; the editor's background
     * as drawn too (a theme set back from settings.ini meanwhile changes it) */
    GdkRGBA accent = *palette_rgba(PAL_ACCENT);
    GdkRGBA panel = { background[0] / 255.0f, background[1] / 255.0f, background[2] / 255.0f, 1 };
    assert_pixel_near(pixel, (GdkRGBA){ panel.red + (accent.red - panel.red) * share,
                                        panel.green + (accent.green - panel.green) * share,
                                        panel.blue + (accent.blue - panel.blue) * share, 1 });
  }
  app.settings.selection_opacity = opacity;
  editor_view_set_selection(&app);
}

/* Every theme's editor scheme gets the theme's current line color (its key was misspelled once, so
 * every theme but Dark Classic kept Dark Classic's). */
static void test_theme_current_line(void)
{
  char *saved = g_strdup(app.settings.color_theme);

  for (int n = 1; n < palette_count(); n++) {
    GtkSourceStyle *style;
    char *background = NULL;

    color_theme_apply(&app, palette_nth_id(n));
    style = gtk_source_style_scheme_get_style(palette_scheme(&app), "current-line");
    g_assert_nonnull(style);
    g_object_get(style, "background", &background, NULL);
    g_assert_cmpint(g_ascii_strcasecmp(background, palette_hex(PAL_CURRENT_LINE)), ==, 0);
    g_free(background);
  }
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* A file opens at its left edge, also in a narrow view without word wrap (the cursor's reveal used to
 * scroll sideways by a few pixels, cutting off every line's first letters). */
static void test_opens_at_left_edge(void)
{
  char *path = g_build_filename(app.project.root, "long.txt", NULL);
  GString *text = g_string_new(NULL);
  gboolean wrap = app.settings.word_wrap;
  GtkAdjustment *sideways;

  for (int i = 0; i < 40; i++)
    g_string_append(text, "a line much longer than the view is wide, so that it could scroll sideways\n");
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  app.settings.word_wrap = FALSE;
  open_file(&app, path);
  run_for(300);
  sideways = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(tab_nth(&app, 0)->source));
  g_assert_cmpfloat(gtk_adjustment_get_value(sideways), ==, 0);
  close_everything();
  app.settings.word_wrap = wrap;
  g_string_free(text, TRUE);
  g_free(path);
}

/* The first run (no session.ini yet): Files shows on the left, the shell below the editors, Outline,
 * Hierarchy and Testing on the right. The bottom and the right side get their own size once their
 * paned has one (a position from the top squeezed the shell to nothing in a low window). */
static void test_first_run_layout(void)
{
  int max = 0;

  g_assert_cmpuint(app.layout.placed, ==, 7);
  g_object_get(app.layout.vpaned, "max-position", &max, NULL);
  g_assert_cmpint(max, >, 440);
  g_assert_cmpint(gtk_widget_get_height(app.layout.bottom), ==, 240);
  g_assert_cmpint(gtk_widget_get_width(app.layout.right), ==, 280);
  g_assert_true(panel_dock(&app, "files") == side_first_dock(&app, 0));
  g_assert_cmpstr(gtk_stack_get_visible_child_name(panel_stack(&app, "files")), ==, "files");
  g_assert_true(panel_dock(&app, "shell") == side_first_dock(&app, 1));
  g_assert_true(panel_dock(&app, "outline") == side_first_dock(&app, 2));
  g_assert_true(panel_dock(&app, "hierarchy") == side_first_dock(&app, 2));
  g_assert_true(panel_dock(&app, "testing") == side_first_dock(&app, 2));
  g_assert_true(gtk_widget_get_visible(app.layout.right));
}

/* A long path or command that holds the query is a match (score 0 or more), whatever its length. */
static void test_fuzzy_long(void)
{
  const char *path = "src/very/long/directory/names/that/go/on/and/on/for/a/while/x.c";

  g_assert_cmpint(fuzzy_score("y", path), >=, 0); /* one letter inside a word: 16 points, 63 characters */
  g_assert_cmpint(fuzzy_score("snip", "Preferences: Open User Snippets"), >=, 0);
  g_assert_cmpint(fuzzy_score("zq", path), ==, -1);
  g_assert_cmpint(fuzzy_score("xc", "x.c"), >, fuzzy_score("xc", path)); /* shorter still ranks first */
}

/* A font that is not installed falls back to monospace, not to a proportional one. */
static void test_font_fallback(void)
{
  const PangoFontDescription *font = vte_terminal_get_font(app.shell.term);

  g_assert_cmpstr(pango_font_description_get_family(font), ==, "Cascadia Code,monospace");
}

/* A commit message typed but not committed is kept with the project: closing t-code (or opening
 * another folder) saves it, and the project brings it back; once empty, it is gone from the session. */
static void test_commit_message_kept(void)
{
  char *message;

  scm_set_message("Fix the parser\n\nIt dropped the last token.");
  session_save(&app);
  scm_set_message("");
  session_load_project(&app);
  message = scm_message();
  g_assert_cmpstr(message, ==, "Fix the parser\n\nIt dropped the last token.");
  g_free(message);

  scm_reset(); /* another project: the draft stays until that project's own replaces it */
  message = scm_message();
  g_assert_cmpstr(message, ==, "Fix the parser\n\nIt dropped the last token.");
  g_free(message);

  scm_set_message("  ");
  session_save(&app);
  scm_set_message("left over");
  session_load_project(&app);
  message = scm_message();
  g_assert_cmpstr(message, ==, "");
  g_free(message);
}
/* The settings session.ini kept before 0.3 moved into settings.ini, each with its comment. */
static void test_settings_moved(void)
{
  char *path = settings_file(), *text = NULL;
  char *session = g_build_filename(g_get_user_config_dir(), "t-code", "session.ini", NULL), *old = NULL;

  g_assert_false(app.settings.minimap); /* main() wrote it to session.ini first */
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "minimap=false"));
  g_assert_nonnull(strstr(text, "# A small picture of the file next to the scrollbar\nminimap=false"));
  g_assert_nonnull(strstr(text, "theme=rounded"));
  g_assert_true(g_file_get_contents(session, &old, NULL, NULL));
  g_assert_null(strstr(old, "[settings]"));
  g_free(old);
  g_free(session);
  g_free(text);
  g_free(path);
}

/* settings.ini edited by another program applies at once; t-code's own saves change nothing. */
static void test_settings_edited(void)
{
  char *path = settings_file(), *text = NULL;

  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  char **parts = g_strsplit(text, "theme=rounded", -1);
  char *square = g_strjoinv("theme=square", parts);
  g_assert_true(g_file_set_contents(path, square, -1, NULL));
  for (int i = 0; i < 100 && !app.settings.square; i++)
    run_for(20);
  g_assert_true(app.settings.square);
  g_assert_true(app.settings.minimap == FALSE); /* the rest stays */

  app.settings.square = FALSE;
  session_save_settings(&app);
  run_for(400);
  g_assert_false(app.settings.square);
  g_strfreev(parts);
  g_free(square);
  g_free(text);
  g_free(path);
}

/* A typo in settings.ini changes nothing (the settings stay, none goes back to its default); the next save
 * keeps the typed text as settings.ini.bad before writing a good one. */
static void test_settings_typo(void)
{
  char *path = settings_file(), *bad = g_strconcat(path, ".bad", NULL), *text = NULL, *saved = NULL;

  g_assert_false(app.settings.square);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  char **parts = g_strsplit(text, "theme=rounded", -1);
  char *square = g_strjoinv("theme=square", parts);
  char *broken = g_strconcat(square, "\n[unclosed group\nfont=x\n", NULL);
  g_assert_true(g_file_set_contents(path, broken, -1, NULL));
  run_for(800); /* the reload after the change */
  g_assert_false(app.settings.square);

  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*settings.ini does not parse*");
  session_save_settings(&app);
  g_test_assert_expected_messages();
  g_assert_true(g_file_get_contents(bad, &saved, NULL, NULL));
  g_assert_cmpstr(saved, ==, broken);
  g_free(saved);
  char *problem = session_settings_problem();
  g_assert_null(problem);
  run_for(400);
  g_unlink(bad);
  g_free(broken);
  g_free(square);
  g_strfreev(parts);
  g_free(text);
  g_free(bad);
  g_free(path);
}

static int place_of(const char *name)
{
  return tab_position(named_tab(name));
}

/* Tabs without the mouse: moving one along its group and to the next, and going back to the last used. */
static void test_tab_keys(void)
{
  open_kept("k1.txt");
  open_kept("k2.txt");
  open_kept("k3.txt");
  int at = place_of("k3.txt");
  run_command(&app, "Move Tab Right"); /* the last one stays */
  g_assert_cmpint(place_of("k3.txt"), ==, at);
  run_command(&app, "Move Tab Left");
  g_assert_cmpint(place_of("k3.txt"), ==, at - 1);
  g_assert_cmpint(place_of("k2.txt"), ==, at);
  g_assert_true(current_tab(&app) == named_tab("k3.txt"));

  select_tab(named_tab("k1.txt"));
  run_command(&app, "Last Used Tab");
  g_assert_true(current_tab(&app) == named_tab("k3.txt"));
  run_command(&app, "Last Used Tab");
  g_assert_true(current_tab(&app) == named_tab("k1.txt"));

  g_assert_cmpint(group_count(&app), ==, 1);
  run_command(&app, "Move Tab to Next Group"); /* a new one */
  g_assert_cmpint(group_count(&app), ==, 2);
  g_assert_cmpint(group_of("k1.txt"), ==, 1);
  g_assert_true(current_tab(&app) == named_tab("k1.txt"));
  run_command(&app, "Last Used Tab"); /* in the other group */
  g_assert_true(current_tab(&app) == named_tab("k3.txt"));
  select_tab(named_tab("k1.txt"));
  run_command(&app, "Move Tab to Next Group"); /* back to the first; the empty one goes */
  run_until(groups_are, GINT_TO_POINTER(1));
  g_assert_cmpint(group_of("k1.txt"), ==, 0);
  close_everything();
}

static gboolean hints_have(gconstpointer text)
{
  return strstr(gtk_label_get_text(app.status.hints), text) != NULL;
}

/* Insane Minimal mode's key hints follow the keyboard, and Escape or q leaves Files and hides it. */
static void test_key_hints(void)
{
  gboolean handled = FALSE;

  settings_set_minimal(&app, TRUE);
  open_kept("k1.txt");
  open_kept("k2.txt");
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.hints))));
  run_until(hints_have, "Last File");
  g_assert_true(hints_have("Alt+1 Files"));
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), "word word", -1);
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), &start, &end);
  gtk_text_buffer_select_range(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), &start, &end);
  run_until(hints_have, "Ctrl+D");
  g_assert_false(hints_have("Last File"));

  show_sidebar_page(&app, "files");
  run_until(hints_have, "Back to Code");
  GtkWidget *focus = gtk_window_get_focus(app.window);
  g_assert_true(gtk_widget_is_ancestor(focus, app.files));
  files_on_key(NULL, GDK_KEY_q, 0, 0, NULL);
  g_assert_false(panel_shown(&app, "files"));
  run_until(hints_have, "Ctrl+D"); /* the code again */

  settings_set_minimal(&app, FALSE);
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.hints))));
  show_sidebar_page(&app, "files"); /* in the usual window the panel stays */
  handled = files_on_key(NULL, GDK_KEY_Escape, 0, 0, NULL);
  g_assert_true(handled && panel_shown(&app, "files"));
  g_assert_false(gtk_widget_is_ancestor(gtk_window_get_focus(app.window), app.files));
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), FALSE);
  close_everything();
}

/* A completion provider with one proposal, whatever is typed: the list opens without a language server. */
typedef GObject OneWord;
typedef GObjectClass OneWordClass;

static void one_word_populate(GtkSourceCompletionProvider *self, GtkSourceCompletionContext *context G_GNUC_UNUSED,
                              GCancellable *cancellable, GAsyncReadyCallback done, gpointer data)
{
  GTask *task = g_task_new(self, cancellable, done, data);
  GListStore *list = g_list_store_new(GTK_SOURCE_TYPE_COMPLETION_PROPOSAL);

  g_list_store_append(list, self); /* it is its proposal, too */
  g_task_return_pointer(task, list, g_object_unref);
  g_object_unref(task);
}

static GListModel *one_word_populated(GtkSourceCompletionProvider *self G_GNUC_UNUSED, GAsyncResult *result,
                                      GError **error)
{
  return g_task_propagate_pointer(G_TASK(result), error);
}

static void one_word_display(GtkSourceCompletionProvider *self G_GNUC_UNUSED,
                             GtkSourceCompletionContext *context G_GNUC_UNUSED,
                             GtkSourceCompletionProposal *proposal G_GNUC_UNUSED, GtkSourceCompletionCell *cell)
{
  if (gtk_source_completion_cell_get_column(cell) == GTK_SOURCE_COMPLETION_COLUMN_TYPED_TEXT)
    gtk_source_completion_cell_set_text(cell, "wordy");
}

static void one_word_provider(GtkSourceCompletionProviderInterface *iface)
{
  iface->populate_async = one_word_populate;
  iface->populate_finish = one_word_populated;
  iface->display = one_word_display;
}

static GType one_word_get_type(void);
G_DEFINE_TYPE_WITH_CODE(OneWord, one_word, G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(GTK_SOURCE_TYPE_COMPLETION_PROPOSAL, NULL)
                            G_IMPLEMENT_INTERFACE(GTK_SOURCE_TYPE_COMPLETION_PROVIDER, one_word_provider))

static void one_word_class_init(OneWordClass *klass G_GNUC_UNUSED)
{
}

static void one_word_init(OneWord *self G_GNUC_UNUSED)
{
}

static gboolean list_is_open(gconstpointer tab)
{
  return completion_list_open((Tab *)tab);
}

static gboolean list_hinted_or_closed(gconstpointer tab)
{
  return hints_have("Tab Insert") || !list_is_open(tab);
}

/* The completion list closed with Escape: Tab is a tab again, not the proposal, and the hints are the editor's.
 * GtkSourceView hides the list then without saying so. */
static void test_completion_closed(void)
{
  gboolean handled = TRUE;

  settings_set_minimal(&app, TRUE);
  open_kept("k1.txt");
  Tab *tab = named_tab("k1.txt");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  gtk_text_buffer_set_text(buffer, "wordy ", -1);
  run_until(hints_have, "Alt+1 Files");
  gtk_text_buffer_insert_at_cursor(buffer, "wor", -1);
  GObject *provider = g_object_new(one_word_get_type(), NULL);
  gtk_source_completion_add_provider(gtk_source_view_get_completion(tab->source),
                                     GTK_SOURCE_COMPLETION_PROVIDER(provider));
  g_object_unref(provider);
  completion_show(tab);
  run_until(list_is_open, tab);
  g_assert_true(completion_list_open(tab));
  run_until(list_hinted_or_closed, tab); /* GtkSourceView 5.18 closes it again at once here */
  g_assert_true(list_hinted_or_closed(tab));

  gtk_widget_set_visible(completion_list(tab), FALSE);
  g_assert_false(completion_list_open(tab));
  run_until(hints_have, "Alt+1 Files");
  g_assert_true(hints_have("Alt+1 Files"));
  g_assert_false(hints_have("Tab Insert"));
  GtkEventController *keys =
      g_object_get_data(G_OBJECT(gtk_widget_get_parent(GTK_WIDGET(tab->source))), "t-code-enter");
  g_assert_nonnull(keys);
  g_signal_emit_by_name(keys, "key-pressed", GDK_KEY_Tab, 0, 0, &handled); /* to the list: a critical */
  g_assert_false(handled);

  settings_set_minimal(&app, FALSE);
  gtk_text_buffer_set_modified(buffer, FALSE);
  close_everything();
}

/* Insane Minimal mode hides the panels and parts of the window with values of its own: what is changed in it
 * stays in it, and turning it off gives the usual ones back. */
static void test_minimal_mode(void)
{
  gboolean minimap = app.settings.minimap, menu_bar = app.settings.menu_bar, plain = app.settings.plain;
  gboolean square = app.settings.square, search_bar = app.settings.search_bar;
  char *path = settings_file(), *text = NULL;

  gtk_widget_set_visible(app.layout.left, TRUE);
  gtk_widget_set_visible(app.layout.bottom, TRUE);
  settings_set_minimal(&app, TRUE);
  g_assert_true(app.settings.minimal && app.settings.plain && app.settings.square);
  g_assert_true(app.settings.indent_dots);
  g_assert_false(app.settings.minimap || app.settings.menu_bar || app.settings.search_bar);
  g_assert_true(app.settings.status_bar);
  g_assert_true(status_item_off(&app, "branch"));
  g_assert_false(gtk_widget_get_visible(app.layout.menu_bar));
  for (int side = 0; side < 3; side++) /* the title bar's buttons still show the sides */
    g_assert_true(gtk_widget_get_visible(app.layout.side_buttons[side]));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));
  g_assert_false(gtk_widget_get_visible(app.layout.right));
  run_command(&app, "Toggle Right Sidebar"); /* Ctrl+Alt+B */
  g_assert_true(gtk_widget_get_visible(app.layout.right));
  run_command(&app, "Toggle Right Sidebar");
  g_assert_false(gtk_widget_get_visible(app.layout.right));

  app.settings.minimap = TRUE; /* turned on again in the mode, and a panel shown */
  session_save_settings(&app);
  gtk_widget_set_visible(app.layout.left, TRUE);
  session_save(&app);
  session_apply_window(&app); /* as after a restart */
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));

  settings_set_minimal(&app, FALSE);
  g_assert_cmpint(app.settings.minimap, ==, minimap);
  g_assert_cmpint(app.settings.menu_bar, ==, menu_bar);
  g_assert_cmpint(app.settings.search_bar, ==, search_bar);
  g_assert_cmpint(app.settings.plain, ==, plain);
  g_assert_cmpint(app.settings.square, ==, square);
  g_assert_false(status_item_off(&app, "branch"));
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));

  /* another t-code turned it on: settings.ini changed */
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  char **parts = g_strsplit(text, "insane-minimal=false", -1);
  char *on = g_strjoinv("insane-minimal=true", parts);
  g_assert_true(g_file_set_contents(path, on, -1, NULL));
  for (int i = 0; i < 100 && !app.settings.minimal; i++)
    run_for(20);
  g_assert_true(app.settings.minimal && app.settings.minimap);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));
  settings_set_minimal(&app, FALSE);
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));
  run_for(400); /* the file's own change is read */
  g_assert_false(app.settings.minimal);
  g_free(on);
  g_strfreev(parts);
  g_free(text);
  g_free(path);
}

/* The files to edit by hand open in tabs: theme.css made with its examples, a copy of the colors. */
static void test_open_user_files(void)
{
  char *theme = g_build_filename(g_get_user_config_dir(), "t-code", "theme.css", NULL), *text = NULL;
  char *colors = g_build_filename(g_get_user_config_dir(), "t-code", "styles", "dark-classic.xml", NULL);

  open_settings_file(&app);
  open_user_theme(&app);
  open_editor_colors(&app);
  run_for(100);
  assert_tabs("settings.ini theme.css dark-classic.xml");
  g_assert_true(g_file_get_contents(theme, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "Saving this file applies it at once"));
  g_free(text);
  g_assert_true(g_file_get_contents(colors, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "Your copy of t-code's editor colors"));
  g_assert_nonnull(strstr(text, "id=\"t-code-dark-classic\""));
  g_free(text);
  close_everything();
  g_free(colors);
  g_free(theme);
}

/* A comparison opens at its first change: the working file's cursor on that line, not on line 1. */
static void test_comparison_first_change(void)
{
  char *path = g_build_filename(app.project.root, "long.txt", NULL);
  GString *text = g_string_new(NULL);
  GtkTextIter cursor;
  Tab *tab;

  for (int i = 1; i <= 80; i++)
    g_string_append_printf(text, "line %d\n", i);
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  if (!git((const char *[]){ "init", "-q", NULL }) || !git((const char *[]){ "add", "long.txt", NULL }) ||
      !git((const char *[]){ "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "long", NULL })) {
    g_test_skip("no git");
    g_string_free(text, TRUE);
    g_free(path);
    return;
  }
  app.project.repo_top = g_canonicalize_filename(app.project.root, NULL);
  g_set_str(&app.project.scm_top, app.project.repo_top);
  char *changed = g_strstr_len(text->str, -1, "line 60\n");
  memcpy(changed, "LINE", 4); /* line 60 differs */
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));

  compare_with_head(&app, path);
  run_until(compared, path);
  run_for(500); /* both sides load, their differences are worked out */
  tab = tab_nth(&app, 0);
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &cursor,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
  g_assert_cmpint(gtk_text_iter_get_line(&cursor), ==, 59);
  quit_editor(tab);
  run_for(50);
  g_string_free(text, TRUE);
  g_free(path);
}

/* The Panels menu's action of page. */
static GAction *panel_action(const char *page)
{
  char *name = g_strconcat("panel-", page, NULL);
  GAction *action = g_action_map_lookup_action(G_ACTION_MAP(app.window), name);

  g_free(name);
  return action;
}

/* Whether the Panels menu checks page (turned on). */
static gboolean menu_checked(const char *action)
{
  GVariant *state = g_action_get_state(g_action_map_lookup_action(G_ACTION_MAP(app.window), action));
  gboolean on = g_variant_get_boolean(state);

  g_variant_unref(state);
  return on;
}

/* The Panels menu's checks follow in an idle: waited for (a fixed 50 ms was too short under ASan). */
static gboolean action_on(gconstpointer action)
{
  return menu_checked(action);
}

static gboolean action_off(gconstpointer action)
{
  return !menu_checked(action);
}

/* A panel's View command: hides it when it shows, else brings it from wherever it is. */
static void click_panel(const char *page)
{
  toggle_panel(&app, page);
  run_for(50);
}

static gboolean button_on(const char *page)
{
  return panel_shown(&app, page);
}

/* The interface uses t-code's own icons (assets/icons/ui, built in): the panels' tabs, the status
 * bar, the window controls GTK makes, whose theme icons titlebar.c swaps, and t-code's icon left of
 * the menus. */
static gboolean controls_owned(gconstpointer data G_GNUC_UNUSED)
{
  GtkWidget *close = find_widget(GTK_WIDGET(app.window), GTK_TYPE_BUTTON, NULL, "close");
  GtkWidget *image = close ? find_widget(close, GTK_TYPE_IMAGE, NULL, NULL) : NULL;

  return image && g_strcmp0(gtk_image_get_icon_name(GTK_IMAGE(image)), "tcode-window-close-symbolic") == 0;
}

/* The text of a plugin view's text view. */
static char *view_text(GtkWidget *view)
{
  GtkTextView *text = GTK_TEXT_VIEW(find_widget(view, GTK_TYPE_TEXT_VIEW, NULL, NULL));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(text);
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static void assert_view_text(GtkWidget *view, const char *want)
{
  char *text = view_text(view);

  g_assert_cmpstr(text, ==, want);
  g_free(text);
}

/* A plugin's views: a panel in a dock (its text set and added to, a line activated) and a tab in an
 * editor group (closed by the user: view_closed). */
static void test_socket_tapi_views(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/results";
  GtkWidget *panel;
  char *message;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c, "view-open {\"id\":\"results\",\"title\":\"Results\",\"where\":\"right\",\"text\":\"one\\ntwo\"}",
              "ok");
  run_for(50);
  g_assert_cmpint(panel_side(&app, name), ==, 2);
  g_assert_true(panel_shown(&app, name));
  panel = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  g_assert_cmpstr(gtk_stack_page_get_title(gtk_stack_get_page(panel_stack(&app, name), panel)), ==, "Results");
  assert_view_text(panel, "one\ntwo");
  tapi_expect(&c, "view-append results three", "ok");
  assert_view_text(panel, "one\ntwo\nthree");
  tapi_expect(&c, "view-set results fresh", "ok");
  assert_view_text(panel, "fresh");

  /* Enter on a line: the plugin hears which */
  GtkWidget *text = find_widget(panel, GTK_TYPE_TEXT_VIEW, NULL, NULL);
  GListModel *controllers = gtk_widget_observe_controllers(text);
  gboolean handled = FALSE;
  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller) && !handled)
      g_signal_emit_by_name(controller, "key-pressed", GDK_KEY_Return, 0, 0, &handled);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_true(handled);
  message = next_event(events.input, "view_activated");
  g_assert_cmpstr(message, ==,
                  "{\"event\":\"view_activated\",\"plugin\":\"socket\",\"id\":\"results\",\"line\":1,"
                  "\"text\":\"fresh\"}");
  g_free(message);

  /* a tab in the active editor group; the user closes it */
  tapi_expect(&c, "view-open {\"id\":\"log\",\"title\":\"Build Log\",\"where\":\"editor\",\"text\":\"started\"}", "ok");
  Tab *tab = find_tab(&app, TAB_VIEW, "view:socket/log");
  g_assert_nonnull(tab);
  g_assert_cmpstr(gtk_label_get_text(tab->label), ==, "Build Log");
  assert_view_text(tab->page, "started");
  remove_tab(tab);
  message = next_event(events.input, "view_closed");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_closed\",\"plugin\":\"socket\",\"id\":\"log\"}");
  g_free(message);

  message = tapi(&c, "view-set log again");
  g_assert_true(g_str_has_prefix(message, "error no-view "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"a/b\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"x\",\"where\":\"top\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);

  tapi_expect(&c, "view-close results", "ok");
  run_for(50);
  g_assert_cmpint(panel_side(&app, name), ==, -1);
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
}

/* Whether the first text view under data (a view's page) shows the text the test waits for. */
static const char *chat_want;
static gboolean chat_shows(gconstpointer data)
{
  char *text = view_text((GtkWidget *)data);
  gboolean found = text && strstr(text, chat_want);

  g_free(text);
  return found;
}

/* Presses Enter in a text view: its key controllers hear it. */
static gboolean press_enter(GtkWidget *text)
{
  GListModel *controllers = gtk_widget_observe_controllers(text);
  gboolean handled = FALSE;

  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller) && !handled)
      g_signal_emit_by_name(controller, "key-pressed", GDK_KEY_Return, 0, 0, &handled);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  return handled;
}

/* A chat view: Markdown text that grows as it is streamed (view-extend), an input whose Enter sends
 * view_input with the mode picked, a prompt whose choice sends view_choice, and the busy line's Stop;
 * a view opened with "show": false adds its tab without switching to it. */
static void test_socket_tapi_view_chat(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/chat";
  GtkWidget *page, *input, *button;
  char *message;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c,
              "view-open {\"id\":\"chat\",\"title\":\"Chat\",\"where\":\"right\",\"markdown\":true,"
              "\"input\":\"Ask…\",\"modes\":[\"Edit\",\"Ask\",\"Read\"],\"mode\":\"Ask\"}",
              "ok");
  run_for(50);
  g_assert_cmpint(panel_side(&app, name), ==, 2);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  input = find_widget(find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input"), GTK_TYPE_TEXT_VIEW, NULL, NULL);
  g_assert_nonnull(input);
  g_assert_true(gtk_widget_has_focus(input));

  /* streamed Markdown: **bold** shows without its stars */
  tapi_expect(&c, "view-set chat # Hello", "ok");
  tapi_expect(&c, "view-append chat Some **bo", "ok");
  tapi_expect(&c, "view-extend chat ld** text", "ok");
  chat_want = "Some bold text";
  run_until(chat_shows, page);

  /* Enter sends the input with the mode */
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "why?", -1);
  g_assert_true(press_enter(input));
  message = next_event(events.input, "view_input");
  g_assert_cmpstr(
      message, ==,
      "{\"event\":\"view_input\",\"plugin\":\"socket\",\"id\":\"chat\",\"text\":\"why?\",\"mode\":\"Ask\"}");
  g_free(message);
  g_assert_cmpint(gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input))), ==, 0);
  tapi_expect(&c, "view-input chat @src/main.c ", "ok");
  g_assert_cmpint(gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input))), ==,
                  12); /* a space after it */

  /* a prompt: its first choice sends view_choice and the prompt goes */
  tapi_expect(&c,
              "view-prompt {\"id\":\"chat\",\"prompt\":\"p1\",\"text\":\"Run ls?\",\"choices\":[\"Allow\",\"Deny\"]}",
              "ok");
  button = find_widget(page, GTK_TYPE_BUTTON, NULL, "suggested-action");
  g_assert_nonnull(button);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Allow");
  g_signal_emit_by_name(button, "clicked");
  message = next_event(events.input, "view_choice");
  g_assert_cmpstr(
      message, ==,
      "{\"event\":\"view_choice\",\"plugin\":\"socket\",\"id\":\"chat\",\"prompt\":\"p1\",\"choice\":\"Allow\"}");
  g_free(message);
  g_assert_null(find_widget(page, GTK_TYPE_BUTTON, NULL, "suggested-action"));
  tapi_expect(&c, "view-prompt {\"id\":\"chat\",\"prompt\":\"p2\",\"text\":\"Edit?\",\"choices\":[\"Yes\"]}", "ok");
  tapi_expect(&c, "view-prompt {\"id\":\"chat\",\"prompt\":\"p2\",\"choices\":[]}", "ok"); /* taken back */
  g_assert_null(find_widget(page, GTK_TYPE_BUTTON, NULL, "suggested-action"));

  /* busy: Stop sends view_stop */
  tapi_expect(&c, "view-busy chat Working…", "ok");
  button = find_widget(page, GTK_TYPE_BUTTON, "Stop", NULL);
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(button)));
  g_signal_emit_by_name(button, "clicked");
  message = next_event(events.input, "view_stop");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_stop\",\"plugin\":\"socket\",\"id\":\"chat\"}");
  g_free(message);
  tapi_expect(&c, "view-busy chat", "ok");
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(button)));

  /* "show": false: its tab only, the chat still the page shown and the input keeping the keyboard */
  tapi_expect(&c, "view-open {\"id\":\"quiet\",\"title\":\"Quiet\",\"where\":\"right\",\"show\":false}", "ok");
  run_for(50);
  g_assert_true(panel_stack(&app, "view:socket/quiet") == panel_stack(&app, name));
  g_assert_cmpstr(gtk_stack_get_visible_child_name(panel_stack(&app, name)), ==, name);
  g_assert_true(gtk_widget_has_focus(input));
  tapi_expect(&c, "view-close quiet", "ok");

  /* a view without an input takes none of these */
  tapi_expect(&c, "view-open {\"id\":\"plain\",\"where\":\"right\"}", "ok");
  tapi_expect(&c, "view-busy plain x", "error no-view no view \"plain\" of this plugin's with an input is open");
  tapi_expect(&c, "view-close plain", "ok");
  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
}

/* Whether the chat's text view (data) can scroll and shows its end. */
static gboolean chat_at_end(gconstpointer data)
{
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(data));
  double bottom = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);

  return bottom > 100 && gtk_adjustment_get_value(adjustment) >= bottom - 8;
}

/* The user scrolls a Markdown view to value: a scroll its view's own scroll controller sees, then the move. */
static void user_scrolls(GtkWidget *text, GtkAdjustment *adjustment, double value)
{
  GListModel *controllers = gtk_widget_observe_controllers(gtk_widget_get_parent(text)); /* its scrolled window */
  GtkEventController *wheel = NULL;
  gboolean handled;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !wheel; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_SCROLL(controller) &&
        gtk_event_controller_get_propagation_phase(GTK_EVENT_CONTROLLER(controller)) == GTK_PHASE_CAPTURE)
      wheel = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(wheel);
  g_signal_emit_by_name(wheel, "scroll", 0.0, -1.0, &handled);
  gtk_adjustment_set_value(adjustment, value);
}

/* A Markdown view scrolled up after its text stopped coming stays where the user put it, even as GTK measures
 * the lines above again (the adjustment changing); scrolled back to its end it follows new text again. */
static void test_socket_tapi_view_chat_scroll(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  GtkWidget *page, *text;
  GtkAdjustment *adjustment;

  tapi_expect(&c, "view-open {\"id\":\"chat\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask\"}", "ok");
  run_for(50);
  page = gtk_stack_get_child_by_name(panel_stack(&app, "view:socket/chat"), "view:socket/chat");
  text = find_widget(page, GTK_TYPE_TEXT_VIEW, NULL, "tcode-preview");
  g_assert_nonnull(text);
  tapi_expect(&c, "view-set chat # Answer", "ok");
  for (int i = 0; i < 80; i++) {
    char *request = g_strdup_printf("view-append chat - line %d", i);
    tapi_expect(&c, request, "ok");
    g_free(request);
  }
  run_until(chat_at_end, text);

  adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(text));
  user_scrolls(text, adjustment, 0); /* to the top */
  g_signal_emit_by_name(adjustment, "changed");
  run_for(100);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment), ==, 0);

  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment)); /* back at the end */
  tapi_expect(&c, "view-append chat - line 80", "ok");
  tapi_expect(&c, "view-append chat - line 81", "ok");
  chat_want = "line 81";
  run_until(chat_shows, page);
  run_until(chat_at_end, text);

  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  close_everything();
}

/* The first event controller of type on widget, or NULL. */
static GtkEventController *controller_of(GtkWidget *widget, GType type)
{
  GListModel *controllers = gtk_widget_observe_controllers(widget);
  GtkEventController *found = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !found; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (G_TYPE_CHECK_INSTANCE_TYPE(controller, type))
      found = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller); /* the widget keeps it */
  }
  g_object_unref(controllers);
  return found;
}

/* Where the first text in a text view is, in the view's coordinates (its middle). */
static void text_point(GtkTextView *view, const char *text, double *x, double *y)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkTextIter start, end, found;
  GdkRectangle rect;
  int wx, wy;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  g_assert_true(gtk_text_iter_forward_search(&start, text, 0, &found, NULL, NULL));
  gtk_text_view_get_iter_location(view, &found, &rect);
  gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, rect.x + rect.width / 2, rect.y + rect.height / 2,
                                        &wx, &wy);
  *x = wx;
  *y = wy;
}

/* Icon menus and attachments (tapi_1_3): items given as {"value","icon","detail"} show only the picked item's
 * icon, its name in the tooltip; "attach" adds the picture and file buttons, files dropped on the input go
 * with view_input as "attachments" (path and type), a chip's × takes one away, sending empties them. */
static void test_socket_tapi_view_attach(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/agent";
  char *picture = put(app.project.root, "shot.png", "\x89PNG\r\n\x1a\n", 0644);
  char *notes = put(app.project.root, "notes.txt", "notes\n", 0644);
  GtkWidget *page, *input, *frame;
  GtkDropDown *model, *modes;
  char *message, *expected;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c, "view-open {\"id\":\"agent\",\"where\":\"right\",\"input\":\"Ask…\",\"modes\":[{\"icon\":\"x\"}]}",
              "error bad-argument \"modes\" is a list of strings or of {\"value\":\"…\",\"icon\":\"…\"}");
  tapi_expect(&c,
              "view-open {\"id\":\"agent\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask…\",\"attach\":true,"
              "\"selects\":[{\"id\":\"model\",\"label\":\"Model\",\"icon\":\"tcode-model-symbolic\",\"items\":["
              "\"Default model\",{\"value\":\"Opus 5.5\",\"detail\":\"claude-opus-5-5\"}],\"value\":\"Opus 5.5\"}],"
              "\"modes\":[{\"value\":\"Ask\",\"icon\":\"tcode-mode-ask-symbolic\"},"
              "{\"value\":\"Edit\",\"icon\":\"tcode-mode-edit-symbolic\",\"detail\":\"changes files\"}]}",
              "ok");
  run_for(50);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  frame = find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input");
  input = find_widget(frame, GTK_TYPE_TEXT_VIEW, NULL, NULL);
  model = GTK_DROP_DOWN(find_widget(page, GTK_TYPE_DROP_DOWN, "Model: Opus 5.5", "tcode-view-icon-menu"));
  g_assert_nonnull(model);
  modes = GTK_DROP_DOWN(find_widget(page, GTK_TYPE_DROP_DOWN, "Mode: Ask", "tcode-view-icon-menu"));
  g_assert_nonnull(modes);
  gtk_drop_down_set_selected(modes, 1);
  g_assert_cmpstr(gtk_widget_get_tooltip_text(GTK_WIDGET(modes)), ==, "Mode: Edit");
  g_assert_nonnull(find_widget(frame, GTK_TYPE_BUTTON, "Attach Pictures (or paste one, or drop it here)", NULL));
  g_assert_nonnull(find_widget(frame, GTK_TYPE_BUTTON, "Attach Files (or drop them here)", NULL));

  /* two files dropped (one twice), one taken away again, one added back */
  GFile *files[] = { g_file_new_for_path(picture), g_file_new_for_path(notes) };
  GdkFileList *list = gdk_file_list_new_from_array(files, 2);
  GValue value = G_VALUE_INIT;
  gboolean dropped = FALSE;
  g_value_init(&value, GDK_TYPE_FILE_LIST);
  g_value_take_boxed(&value, list);
  GtkEventController *drop = controller_of(frame, GTK_TYPE_DROP_TARGET);
  g_assert_nonnull(drop);
  g_signal_emit_by_name(drop, "drop", &value, 1.0, 1.0, &dropped);
  g_signal_emit_by_name(drop, "drop", &value, 1.0, 1.0, &dropped);
  g_assert_true(dropped);
  g_value_unset(&value);
  g_object_unref(files[0]);
  g_object_unref(files[1]);
  GtkWidget *chips = find_widget(frame, GTK_TYPE_FLOW_BOX, NULL, "tcode-view-chips");
  g_assert_true(gtk_widget_get_visible(chips));
  g_assert_nonnull(find_widget(chips, G_TYPE_NONE, notes, "tcode-view-chip"));
  g_signal_emit_by_name(
      find_widget(find_widget(chips, G_TYPE_NONE, notes, "tcode-view-chip"), GTK_TYPE_BUTTON, "Remove", NULL),
      "clicked");
  g_assert_null(find_widget(chips, G_TYPE_NONE, notes, "tcode-view-chip"));

  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "what is this?", -1);
  g_assert_true(press_enter(input));
  message = next_event(events.input, "view_input");
  expected = g_strdup_printf("{\"event\":\"view_input\",\"plugin\":\"socket\",\"id\":\"agent\",\"text\":\"what is "
                             "this?\",\"mode\":\"Edit\",\"selects\":{\"model\":\"Opus 5.5\"},\"attachments\":[{"
                             "\"path\":\"%s\",\"type\":\"image/png\"}]}",
                             picture);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);
  g_assert_false(gtk_widget_get_visible(chips));
  g_assert_null(find_widget(chips, G_TYPE_NONE, picture, "tcode-view-chip"));

  tapi_expect(&c, "view-close agent", "ok");
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
  g_unlink(picture);
  g_unlink(notes);
  g_free(picture);
  g_free(notes);
}

/* A chat view's selects: their values go with view_input, a change sends view_select; a "view:" link
 * clicked sends view_link; a code block's Copy button puts its code on the clipboard. */
static void test_socket_tapi_view_selects(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/chat";
  GtkWidget *page, *input, *button;
  GtkTextView *text;
  GtkDropDown *model;
  double x, y;
  char *message;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c, "view-open {\"id\":\"chat\",\"where\":\"right\",\"input\":\"Ask…\",\"selects\":[{\"id\":\"x\"}]}",
              "error bad-argument \"selects\" is a list of {\"id\":\"…\",\"items\":[\"…\", …]}");
  tapi_expect(&c,
              "view-open {\"id\":\"chat\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask…\","
              "\"selects\":[{\"id\":\"model\",\"label\":\"Model\",\"items\":[\"Default\",\"opus\",\"sonnet\"],"
              "\"value\":\"sonnet\"},{\"id\":\"effort\",\"items\":[\"low\",\"high\"]}],"
              "\"modes\":[\"Ask\",\"Edit\"]}",
              "ok");
  run_for(50);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  input = find_widget(find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input"), GTK_TYPE_TEXT_VIEW, NULL, NULL);
  model = GTK_DROP_DOWN(find_widget(page, GTK_TYPE_DROP_DOWN, "Model", NULL));
  g_assert_nonnull(model);
  g_assert_cmpuint(gtk_drop_down_get_selected(model), ==, 2);

  /* the selects' values go with the input */
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "hi", -1);
  g_assert_true(press_enter(input));
  message = next_event(events.input, "view_input");
  g_assert_cmpstr(message, ==,
                  "{\"event\":\"view_input\",\"plugin\":\"socket\",\"id\":\"chat\",\"text\":\"hi\",\"mode\":\"Ask\","
                  "\"selects\":{\"model\":\"sonnet\",\"effort\":\"low\"}}");
  g_free(message);

  /* a change says so at once */
  gtk_drop_down_set_selected(model, 1);
  message = next_event(events.input, "view_select");
  g_assert_cmpstr(
      message, ==,
      "{\"event\":\"view_select\",\"plugin\":\"socket\",\"id\":\"chat\",\"select\":\"model\",\"value\":\"opus\"}");
  g_free(message);

  /* a view: link goes to the plugin */
  tapi_expect(&c,
              "view-open {\"id\":\"chat\",\"where\":\"right\","
              "\"text\":\"Answer. [Copy answer](view:copy/1)\\n\\n```\\nint x;\\nint y;\\n```\\n\\nEnd.\"}",
              "ok");
  chat_want = "Copy answer";
  run_until(chat_shows, page);
  run_for(100);
  text = GTK_TEXT_VIEW(find_widget(page, GTK_TYPE_TEXT_VIEW, NULL, "tcode-preview"));
  g_assert_nonnull(text);
  text_point(text, "Copy answer", &x, &y);
  g_signal_emit_by_name(controller_of(GTK_WIDGET(text), GTK_TYPE_GESTURE_CLICK), "released", 1, x, y);
  message = next_event(events.input, "view_link");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_link\",\"plugin\":\"socket\",\"id\":\"chat\",\"link\":\"copy/1\"}");
  g_free(message);

  /* over a code block: its Copy button, which copies the code */
  text_point(text, "int x;", &x, &y);
  g_signal_emit_by_name(controller_of(GTK_WIDGET(text), GTK_TYPE_EVENT_CONTROLLER_MOTION), "motion", x, y);
  button = find_widget(GTK_WIDGET(text), GTK_TYPE_BUTTON, "Copy", "tcode-copy-code");
  g_assert_nonnull(button);
  g_assert_true(gtk_widget_get_visible(button));
  g_signal_emit_by_name(button, "clicked");
  {
    GdkContentProvider *content = gdk_clipboard_get_content(gtk_widget_get_clipboard(button));
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_assert_true(gdk_content_provider_get_value(content, &value, NULL));
    g_assert_cmpstr(g_value_get_string(&value), ==, "int x;\nint y;");
    g_value_unset(&value);
  }
  /* away from it: the button hides */
  text_point(text, "End.", &x, &y);
  g_signal_emit_by_name(controller_of(GTK_WIDGET(text), GTK_TYPE_EVENT_CONTROLLER_MOTION), "motion", x, y);
  g_assert_false(gtk_widget_get_visible(button));

  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
}

/* A Markdown view's text streamed in (shown again each time) keeps the place the user scrolled up to; at
 * its end, it keeps following the end, even when GTK moves it while laying out the lines above; a message
 * sent goes back to the end. */
static void test_socket_tapi_view_scroll(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  const char *name = "view:socket/chat";
  GString *long_text =
      g_string_new("{\"id\":\"chat\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask…\",\"text\":\"");
  GtkAdjustment *adjustment;
  GtkWidget *page, *text;
  double kept;

  for (int i = 1; i <= 120; i++)
    g_string_append_printf(long_text, "Paragraph %d of the answer.\\n\\n", i);
  g_string_append(long_text, "\"}");
  char *request = g_strconcat("view-open ", long_text->str, NULL);
  tapi_expect(&c, request, "ok");
  g_free(request);
  g_string_free(long_text, TRUE);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  chat_want = "Paragraph 120";
  run_until(chat_shows, page);
  run_for(300);
  text = find_widget(page, GTK_TYPE_TEXT_VIEW, NULL, "tcode-preview");
  adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(text));
  g_assert_cmpfloat(gtk_adjustment_get_upper(adjustment), >, 3 * gtk_adjustment_get_page_size(adjustment));
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8); /* shown from its end */

  /* a move that is not the user's (GTK laying out the lines above): back to the end */
  gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment) / 3);
  run_for(50);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8);

  /* scrolled up: streamed text leaves it there */
  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment) / 3);
  kept = gtk_adjustment_get_value(adjustment);
  for (int i = 0; i < 5; i++) {
    tapi_expect(&c, "view-extend chat  more", "ok");
    run_for(150); /* shown again (every 80 ms) and laid out */
  }
  g_assert_cmpfloat(ABS(gtk_adjustment_get_value(adjustment) - kept), <, 2);

  /* a message sent while scrolled up: back to the end, where its answer comes */
  GtkWidget *input =
      find_widget(find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input"), GTK_TYPE_TEXT_VIEW, NULL, NULL);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "and then?", -1);
  g_assert_true(press_enter(input));
  tapi_expect(&c, "view-extend chat  more", "ok");
  run_for(300);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8);
  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment) / 3);

  /* at the end: it follows the end */
  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment));
  tapi_expect(&c, "view-append chat The last line.", "ok");
  run_for(300);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8);

  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  close_everything();
}

/* How many docks a side has. */
static int dock_count(int side)
{
  GPtrArray *docks = side_docks(&app, side);
  int n = (int)docks->len;

  g_ptr_array_unref(docks);
  return n;
}

/* A side's tree as session.ini keeps it, without the shares: "v(,d,d)". */
static char *dock_shape(GKeyFile *kf, const char *side)
{
  char key[32], *layout, *shape;
  GString *out = g_string_new(NULL);

  g_snprintf(key, sizeof(key), "docks-%s", side);
  layout = g_key_file_get_string(kf, "window", key, NULL);
  for (const char *c = layout; c && *c; c++)
    if (!g_ascii_isdigit(*c))
      g_string_append_c(out, *c);
  g_free(layout);
  shape = g_string_free(out, FALSE);
  return shape;
}

static void assert_dock_shape(GKeyFile *kf, const char *side, const char *want)
{
  char *shape = dock_shape(kf, side);

  g_assert_cmpstr(shape, ==, want);
  g_free(shape);
}

/* The left side has count docks (an empty one goes in an idle, late on a busy computer). */
static gboolean left_docks(gconstpointer count)
{
  return dock_count(0) == GPOINTER_TO_INT(count);
}

/* Any number of docks on a side, split either way; a dock goes with its last panel, and session.ini
 * keeps the trees (an older one's twelve numbered docks are read too). */
static void test_dock_tree(void)
{
  GKeyFile *kf = g_key_file_new(), *old = g_key_file_new();
  char **names;

  reset_panel_layout(&app);
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(1));
  g_assert_cmpint(dock_count(0), ==, 1);
  move_panel_beside(&app, "search", side_first_dock(&app, 0), SPLIT_DOWN);
  move_panel_beside(&app, "run", panel_dock(&app, "search"), SPLIT_RIGHT);
  move_panel_edge(&app, "problems", 0); /* from the bottom to a new dock at the end of the left side */
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(4));
  g_assert_cmpint(dock_count(0), ==, 4);
  g_assert_cmpint(panel_side(&app, "problems"), ==, 0);
  docks_save(&app, kf);
  assert_dock_shape(kf, "left", "v(,v(,d,h(,d,d)),d)");
  names = g_key_file_get_string_list(kf, "window", "dock-left-0", NULL, NULL);
  char *joined = g_strjoinv(";", names);
  g_assert_cmpstr(joined, ==, "files;scm;plugins");
  g_free(joined);
  g_strfreev(names);

  /* its dock's only panel: nothing to split off; moved away, its dock goes */
  move_panel_beside(&app, "run", panel_dock(&app, "run"), SPLIT_UP);
  g_assert_cmpint(dock_count(0), ==, 4);
  move_panel_to_side(&app, "problems", 1);
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(3));
  g_assert_cmpint(dock_count(0), ==, 3);
  g_assert_cmpint(dock_count(1), ==, 1);

  /* the session puts the trees back */
  docks_save(&app, kf);
  reset_panel_layout(&app);
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(1));
  g_assert_cmpint(dock_count(0), ==, 1);
  GtkWidget *held = g_object_ref(side_first_dock(&app, 0)->card); /* outlives the tree it leaves (a11y may) */
  docks_restore(&app, kf);
  run_for(50); /* the queued prune leaves it alone */
  run_until(left_docks, GINT_TO_POINTER(3));
  g_object_unref(held);
  g_assert_cmpint(dock_count(0), ==, 3);
  g_assert_true(panel_dock(&app, "run") != panel_dock(&app, "search"));
  g_assert_cmpint(panel_side(&app, "search"), ==, 0);
  g_assert_true(panel_dock(&app, "files") == side_first_dock(&app, 0));

  /* an older session.ini: twelve numbered docks, a chain on each side */
  g_key_file_set_integer(old, "window", "dock-layout", 12);
  g_key_file_set_integer(old, "window", "dock-files", 0);
  g_key_file_set_integer(old, "window", "dock-scm", 1);
  g_key_file_set_integer(old, "window", "dock-shell", 4);
  g_key_file_set_integer(old, "window", "dock-debug", 5);
  g_key_file_set_integer(old, "window", "dock-outline", 8);
  g_key_file_set_string_list(old, "window", "panel-order",
                             (const char *const[]){ "files", "scm", "shell", "debug", "outline" }, 5);
  docks_restore(&app, old);
  run_for(50);
  g_assert_cmpint(dock_count(0), ==, 2); /* files (with the panels it did not name), scm */
  g_assert_cmpint(dock_count(1), ==, 2);
  g_assert_cmpint(dock_count(2), ==, 1);
  g_assert_true(panel_dock(&app, "scm") != panel_dock(&app, "files"));
  g_assert_cmpint(panel_side(&app, "search"), ==, 0);
  g_assert_cmpint(panel_side(&app, "hierarchy"), ==, 2);

  reset_panel_layout(&app);
  run_for(50);
  g_key_file_free(kf);
  g_key_file_free(old);
}

/* Room for the edge squares (dropzone.c: twice the cross's). */
static gboolean roomy(gconstpointer widget)
{
  return gtk_widget_get_width((GtkWidget *)widget) >= 300 && gtk_widget_get_height((GtkWidget *)widget) >= 300;
}

static gboolean is_mapped(gconstpointer widget)
{
  return gtk_widget_get_mapped((GtkWidget *)widget);
}

/* A panel icon dragged over the window: the cross over a dock splits it (or adds the panel to it),
 * the squares along the editor area's edges put it into a new dock on that side. */
static void test_panel_drop(void)
{
  GtkWidget *view = gtk_overlay_get_child(GTK_OVERLAY(gtk_window_get_child(app.window)));
  graphene_rect_t room;
  double x, y;

  reset_panel_layout(&app);
  run_until(is_mapped, side_first_dock(&app, 2)->card); /* picked under the pointer: on the screen */
  run_until(has_room, side_first_dock(&app, 2)->card);
  run_for(100);
  g_assert_true(gtk_widget_compute_bounds(side_first_dock(&app, 2)->card, view, &room));
  g_assert_cmpint(
      docks_drop_hover(&app, "testing", room.origin.x + room.size.width / 2, room.origin.y + room.size.height / 2), ==,
      DROP_CENTER);
  g_assert_true(docks_drop_marker(&app, DROP_BOTTOM, &x, &y));
  g_assert_true(docks_drop(&app, "testing", x, y));
  run_for(50);
  g_assert_cmpint(dock_count(2), ==, 2);
  g_assert_true(panel_dock(&app, "testing") != panel_dock(&app, "outline"));

  GtkWidget *editors = gtk_widget_get_ancestor(app.editors.view, GTK_TYPE_SCROLLED_WINDOW);
  run_until(roomy, editors);
  g_assert_true(gtk_widget_compute_bounds(editors, view, &room));
  g_assert_cmpint(
      docks_drop_hover(&app, "hierarchy", room.origin.x + room.size.width / 2, room.origin.y + room.size.height / 2),
      ==, DROP_NONE); /* no middle square over the editors */
  g_assert_true(docks_drop_marker(&app, DROP_EDGE_LEFT, &x, &y));
  g_assert_false(docks_drop_marker(&app, DROP_EDGE_TOP, &x, &y));
  g_assert_true(docks_drop_marker(&app, DROP_EDGE_LEFT, &x, &y));
  g_assert_true(docks_drop(&app, "hierarchy", x, y));
  run_for(50);
  g_assert_cmpint(panel_side(&app, "hierarchy"), ==, 0);
  g_assert_cmpint(dock_count(0), ==, 2);
  g_assert_false(docks_drop(&app, "outline", 1, 1)); /* not on a marker: nothing happens */

  reset_panel_layout(&app);
  run_for(50);
}

static void test_status_problems_click(void)
{
  GtkWidget *box = find_widget(app.status.bar, GTK_TYPE_BOX, NULL, "problems");
  GtkWidget *btn = box ? gtk_widget_get_parent(box) : NULL;

  g_assert_nonnull(btn);
  g_assert_true(GTK_IS_BUTTON(btn));

  /* Hidden bottom panel: clicking the indicator opens it and selects Problems. */
  set_pane_visible(&app, app.layout.bottom, FALSE);
  g_assert_false(panel_shown(&app, "problems"));
  g_signal_emit_by_name(btn, "clicked");
  g_assert_true(panel_shown(&app, "problems"));

  /* Bottom panel open on another tab (Terminal): clicking switches to Problems. */
  show_sidebar_page(&app, "shell");
  g_assert_false(panel_shown(&app, "problems"));
  g_signal_emit_by_name(btn, "clicked");
  g_assert_true(panel_shown(&app, "problems"));
}

static void test_own_icons(void)
{
  GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
  GtkWidget *problems = find_widget(GTK_WIDGET(app.window), GTK_TYPE_BOX, NULL, "problems");

  for (int i = 0; i < PANELS; i++)
    g_assert_true(gtk_icon_theme_has_icon(theme, panel_icon(panel_names[i])));
  g_assert_nonnull(problems);
  g_assert_cmpstr(gtk_image_get_icon_name(GTK_IMAGE(find_widget(problems, GTK_TYPE_IMAGE, NULL, NULL))), ==,
                  "tcode-error-symbolic");
  g_assert_true(gtk_icon_theme_has_icon(theme, "tcode-error-symbolic"));
  run_until(controls_owned, NULL);
  g_assert_true(controls_owned(NULL));

  GtkWidget *titlebar = gtk_window_get_titlebar(app.window);
  GtkWidget *logo = find_widget(titlebar, GTK_TYPE_IMAGE, "t-code", NULL);
  GtkWidget *menus = find_widget(titlebar, GTK_TYPE_POPOVER_MENU_BAR, NULL, NULL);
  graphene_point_t logo_at, menus_at;
  g_assert_nonnull(logo);
  g_assert_nonnull(menus);
  g_assert_cmpstr(gtk_image_get_icon_name(GTK_IMAGE(logo)), ==, "tcode-logo");
  g_assert_true(gtk_icon_theme_has_icon(theme, "tcode-logo"));
  g_assert_true(gtk_widget_compute_point(logo, titlebar, &GRAPHENE_POINT_INIT(0, 0), &logo_at));
  g_assert_true(gtk_widget_compute_point(menus, titlebar, &GRAPHENE_POINT_INIT(0, 0), &menus_at));
  g_assert_cmpfloat(logo_at.x, <, menus_at.x);

  /* A desktop whose layout shows the window icon (Debian): the logo is not shown twice. */
  char *old_layout = NULL, *own;
  GtkSettings *settings = gtk_widget_get_settings(titlebar);
  g_object_get(settings, "gtk-decoration-layout", &old_layout, NULL);
  g_object_set(settings, "gtk-decoration-layout", "icon,menu:minimize,maximize,close", NULL);
  g_assert_cmpstr(gtk_header_bar_get_decoration_layout(GTK_HEADER_BAR(titlebar)), ==, "menu:minimize,maximize,close");
  g_object_set(settings, "gtk-decoration-layout", old_layout, NULL);
  g_free(old_layout);
  /* clang-format off */
  const char *layouts[][2] = {
    {"icon:close", ":close"}, {"close:icon", "close:"}, {"menu, icon ,appmenu:icon", "menu,appmenu:"},
    {"appmenu:close", "appmenu:close"}, {"", ""}, {NULL, ""},
  };
  /* clang-format on */
  for (gsize i = 0; i < G_N_ELEMENTS(layouts); i++) {
    own = title_bar_layout_without_icon(layouts[i][0]);
    g_assert_cmpstr(own, ==, layouts[i][1]);
    g_free(own);
  }
}

/* The first terminal tab's folder (shell_folders lists the others) is where dir is. */
static gboolean second_shell_in(gconstpointer dir)
{
  char **names = NULL, **folders = shell_folders(&app, &names);
  gboolean in = folders[0] && strcmp(folders[0], dir) == 0;

  g_strfreev(names);
  g_strfreev(folders);
  return in;
}

static gboolean shells_are(gconstpointer n)
{
  return shell_count(&app) == GPOINTER_TO_INT(n);
}

#ifdef G_OS_WIN32
static gboolean third_shell_in(gconstpointer dir)
{
  char **names = NULL, **folders = shell_folders(&app, &names);
  gboolean in = folders[0] && folders[1] && strcmp(folders[1], dir) == 0;

  g_strfreev(names);
  g_strfreev(folders);
  return in;
}

/* PowerShell says its folder at each prompt: a split terminal opens where cd went. */
static void test_terminal_powershell_folder(void)
{
  char *made = g_dir_make_tmp("t-code powershell-XXXXXX", NULL), *dir = realpath(made, NULL);
  char *sub = g_build_path("/", dir, "a b", NULL), *shell = g_strdup(g_getenv("SHELL"));

  g_assert_cmpint(g_mkdir(sub, 0700), ==, 0);
  g_setenv("SHELL", "powershell.exe", TRUE);
  VteTerminal *second = open_shell(&app, dir);
  run_until(second_shell_in, dir);
  vte_terminal_feed_child(second, "cd 'a b'\r", -1);
  run_until(second_shell_in, sub);
  g_assert_true(second_shell_in(sub));
  split_current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 3);
  run_until(third_shell_in, sub);
  g_assert_true(third_shell_in(sub));

  close_current_shell(&app);
  close_shell_tab(&app, second);
  g_assert_cmpint(shell_count(&app), ==, 1);
  if (shell)
    g_setenv("SHELL", shell, TRUE);
  else
    g_unsetenv("SHELL");
  g_rmdir(sub);
  g_rmdir(made);
  g_free(shell);
  g_free(sub);
  free(dir);
  g_free(made);
}
#endif

/* Terminal tabs: + opens a shell in a folder, named after the lowest free number; a tab renames
 * from its entry; × and exit close it but the first one stays; Build goes to the first, the
 * session keeps the others' folders and names, and a project switch closes them. */
static void test_terminal_tabs(void)
{
  char *made = g_dir_make_tmp("t-code-terminal-XXXXXX", NULL), *dir = realpath(made, NULL);
  char **names = NULL, **folders;
  VteTerminal *second, *third;
  GtkWidget *entry;

  g_assert_cmpint(shell_count(&app), ==, 1);
  g_assert_true(current_shell(&app) == app.shell.term);
  second = open_shell(&app, dir);
  g_assert_cmpint(shell_count(&app), ==, 2);
  g_assert_true(current_shell(&app) == second);
  g_assert_cmpstr(shell_name(second), ==, "Terminal 2");
  run_until(second_shell_in, dir);
  g_assert_true(second_shell_in(dir));

  rename_current_shell(&app);
  entry = find_widget(app.shell.strip, GTK_TYPE_ENTRY, NULL, NULL);
  g_assert_nonnull(entry);
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "Terminal 2");
  gtk_editable_set_text(GTK_EDITABLE(entry), "  Server ");
  g_signal_emit_by_name(entry, "activate");
  g_assert_cmpstr(shell_name(second), ==, "Server");
  shell_rename(second, "   "); /* blank: kept */
  g_assert_cmpstr(shell_name(second), ==, "Server");

  run_command(&app, "Terminal: New Terminal");
  third = current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 3);
  g_assert_cmpstr(shell_name(third), ==, "Terminal 2"); /* free again since the rename */
  close_current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 2);

  /* Build types into the first tab and shows it; the first one does not close. */
  run_in_shell(&app, " true");
  g_assert_true(current_shell(&app) == app.shell.term);
  close_current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 2);

  folders = shell_folders(&app, &names);
  g_assert_cmpstr(folders[0], ==, dir);
  g_assert_cmpstr(names[0], ==, "Server");
  g_assert_null(folders[1]);

  /* exit in its shell closes the tab. */
  vte_terminal_feed_child(second, " exit\r", -1);
  run_until(shells_are, GINT_TO_POINTER(1));
  g_assert_cmpint(shell_count(&app), ==, 1);

  /* What the session kept comes back behind the current tab; a project switch closes it. */
  shell_restore(&app, folders, names);
  g_assert_cmpint(shell_count(&app), ==, 2);
  g_assert_true(current_shell(&app) == app.shell.term);
  g_assert_cmpstr(shell_name(shell_at(&app, 1)), ==, "Server");
  run_until(second_shell_in, dir);
  restart_shell_pane(&app);
  g_assert_cmpint(shell_count(&app), ==, 1);

  g_strfreev(names);
  g_strfreev(folders);
  g_rmdir(made);
  free(dir);
  g_free(made);
}

/* The names on the strip in order, "|" between two panes, "*" before the one with the keys. */
static char *terminals_text(void)
{
  GString *text = g_string_new(NULL);

  for (GtkWidget *w = gtk_widget_get_first_child(GTK_WIDGET(app.shell.strip_tabs)); w;
       w = gtk_widget_get_next_sibling(w)) {
    if (GTK_IS_SEPARATOR(w)) {
      g_string_append(text, " |");
      continue;
    }
    gboolean checked = gtk_widget_get_state_flags(w) & GTK_STATE_FLAG_CHECKED;
    g_string_append_printf(text, "%s%s%s", text->len ? " " : "", checked ? "*" : "",
                           shell_name(g_object_get_data(G_OBJECT(w), "t-code-terminal")));
  }
  return g_string_free(text, FALSE);
}

static void assert_terminals(const char *expected)
{
  char *text = terminals_text();

  g_assert_cmpstr(text, ==, expected);
  g_free(text);
}

static gboolean wide_enough(gconstpointer term)
{
  return gtk_widget_get_mapped(GTK_WIDGET(term)) && gtk_widget_get_width(GTK_WIDGET(term)) > 200;
}

static gboolean shows_kept_text(gconstpointer term)
{
  char *text = vte_terminal_get_text_format(VTE_TERMINAL((gpointer)term), VTE_FORMAT_TEXT);
  gboolean kept = text && strstr(text, "kept text");

  g_free(text);
  return kept;
}

/* Drops term on zone's marker over the terminal at. */
static gboolean drop_term(VteTerminal *term, VteTerminal *at, DropZone zone)
{
  GtkWidget *view = gtk_widget_get_parent(app.shell.root);
  graphene_rect_t r;
  double x, y;

  g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(at), view, &r));
  panes_hover(&app, term, r.origin.x + 20, r.origin.y + 20);
  return panes_marker(&app, zone, &x, &y) && panes_drop(&app, term, x, y);
}

static gboolean columns_below(gconstpointer n)
{
  return vte_terminal_get_column_count(app.shell.term) < GPOINTER_TO_INT(n);
}

static gboolean columns_are(gconstpointer n)
{
  return vte_terminal_get_column_count(app.shell.term) == GPOINTER_TO_INT(n);
}

/* The text's scale grows (another screen's): the terminal has fewer, wider cells, and as many again after. */
static void test_terminal_text_scale(void)
{
  GtkSettings *settings = gtk_settings_get_default();
  int dpi = 0;

  set_pane_visible(&app, app.shell.panel, TRUE);
  run_for(200);
  int columns = (int)vte_terminal_get_column_count(app.shell.term);
  g_object_get(settings, "gtk-xft-dpi", &dpi, NULL);
  g_object_set(settings, "gtk-xft-dpi", 144 * 1024, NULL);
  run_until(columns_below, GINT_TO_POINTER(columns * 9 / 10));
  g_assert_cmpint(vte_terminal_get_column_count(app.shell.term), <, columns * 9 / 10);
  g_object_set(settings, "gtk-xft-dpi", dpi, NULL);
  run_until(columns_are, GINT_TO_POINTER(columns));
  g_assert_cmpint(vte_terminal_get_column_count(app.shell.term), ==, columns);
}

/* The divider over the bottom panel does not take the pointer from the terminals' tabs under it (a press on their
 * top half resized the panel), and can still be grabbed, also as a thin line. */
static void test_terminal_tab_top(void)
{
  GtkWidget *paned = GTK_WIDGET(app.layout.vpaned), *handle = gtk_widget_get_first_child(paned);
  int size = app.settings.divider_size;

  while (handle && g_strcmp0(gtk_widget_get_css_name(handle), "separator") != 0)
    handle = gtk_widget_get_next_sibling(handle);
  g_assert_nonnull(handle);
  set_pane_visible(&app, app.shell.panel, TRUE);
  for (int gap = 0; gap <= 1; gap++) { /* the theme's own, then 1 px */
    graphene_rect_t line, tab;
    int grab = 0;

    app.settings.divider_size = gap;
    apply_theme(&app);
    run_for(200);
    g_assert_true(gtk_widget_compute_bounds(handle, paned, &line));
    g_assert_true(gtk_widget_compute_bounds(gtk_widget_get_first_child(GTK_WIDGET(app.shell.strip_tabs)), paned, &tab));
    /* where GtkPaned's own gesture takes a press, before any child: the handle, 6 px more unless it is wide */
    double end = line.origin.y + line.size.height + (gtk_paned_get_wide_handle(app.layout.vpaned) ? 0 : 6);
    for (int y = -20; y < 40; y++)
      grab += gtk_widget_pick(paned, 200, line.origin.y + y + 0.5, GTK_PICK_DEFAULT) == handle;
    g_test_message("divider %d: taken until %g, tab at %g + %g, cursor over %d px", gap, end, tab.origin.y,
                   tab.size.height, grab);
    g_assert_cmpfloat(end, <=, tab.origin.y + gap); /* a line's room may touch the tab's edge */
    g_assert_cmpint(grab, >=, 4);
  }
  app.settings.divider_size = size;
  apply_theme(&app);
}

/* Terminals side by side: dragged onto the markers and along the strip, split off by command, their text kept;
 * a pane goes with its last terminal; the session keeps them. */
static void test_terminal_panes(void)
{
  VteTerminal *first = app.shell.term, *two, *three;
  char *text, **names = NULL, **folders;
  graphene_rect_t r;

  set_pane_visible(&app, app.shell.panel, TRUE);
  g_assert_null(shell_panes(&app));
  two = open_shell(&app, NULL);
  shell_rename(two, "b");
  three = open_shell(&app, NULL);
  shell_rename(three, "c");
  shell_rename(first, "a");
  assert_terminals("a b *c");
  run_until(wide_enough, three);
#ifdef G_OS_WIN32 /* cmd has no printf */
  shell_type(three, "echo kept text\r", -1);
#else
  shell_type(three, " printf 'kept %s\\n' text\r", -1);
#endif
  run_until(shows_kept_text, three);
  g_assert_true(shows_kept_text(three));

  g_assert_true(drop_term(three, three, DROP_RIGHT));
  assert_terminals("a b | *c");
  g_assert_cmpint(panes_count(&app), ==, 2);
  run_until(wide_enough, three);
  g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(two))); /* both show */
  run_until(shows_kept_text, three);                     /* Windows' console draws it all again at the new size */
  g_assert_true(shows_kept_text(three));
  g_assert_false(drop_term(three, three, DROP_LEFT)); /* alone in its pane: nothing to split off */

  /* the first one moves as well, and Build still finds it */
  run_until(wide_enough, two);
  g_assert_true(drop_term(first, three, DROP_CENTER));
  assert_terminals("b | c *a");
  panes_show(&app, two);
  assert_terminals("*b | c a");
  run_in_shell(&app, " true");
  assert_terminals("b | c *a");

  /* along the strip: before "b" */
  g_assert_true(gtk_widget_compute_bounds(panes_tab(two), GTK_WIDGET(app.shell.strip_tabs), &r));
  g_assert_true(panes_drop_on_strip(&app, first, r.origin.x + 2));
  assert_terminals("*a b | c");
  run_for(50);
  g_assert_true(gtk_widget_compute_bounds(panes_tab(two), GTK_WIDGET(app.shell.strip_tabs), &r));
  g_assert_true(panes_drop_on_strip(&app, first, r.origin.x + r.size.width - 2));
  assert_terminals("b *a | c");

  /* kept for the next time */
  text = shell_panes(&app);
  g_assert_nonnull(text);
  g_assert_true(g_str_has_suffix(text, " 1,0 2"));
  folders = shell_folders(&app, &names);
  restart_shell_pane(&app);
  assert_terminals("*a");
  g_assert_cmpint(panes_count(&app), ==, 1);
  shell_restore(&app, folders, names);
  assert_terminals("*a b c");
  shell_restore_panes(&app, "h(500,x,x) 1,0 7"); /* not these terminals */
  shell_restore_panes(&app, "h(500,x,x) 1,0 1");
  shell_restore_panes(&app, "h(500,x) 1,0 2");
  shell_restore_panes(&app, "");
  assert_terminals("*a b c");
  shell_restore_panes(&app, text);
  g_assert_cmpint(panes_count(&app), ==, 2);
  assert_terminals("*b a | c");
  g_free(text);

  /* a pane goes with its last terminal; the split one opens beside */
  close_shell_tab(&app, shell_at(&app, 2));
  assert_terminals("*b a");
  close_shell_tab(&app, shell_at(&app, 1));
  run_command(&app, "Terminal: Split Terminal");
  assert_terminals("a | *Terminal 2");
  close_current_shell(&app);
  assert_terminals("*a");
  g_assert_cmpint(panes_count(&app), ==, 1);
  shell_rename(first, "Terminal");
  g_strfreev(names);
  g_strfreev(folders);
}

static int count_of(GtkWidget *widget, GType type);

static void nothing(gpointer data G_GNUC_UNUSED)
{
}

static gboolean has_height(gconstpointer widget)
{
  return gtk_widget_get_height(GTK_WIDGET(widget)) > 0;
}

static gboolean has_image(gconstpointer widget)
{
  return find_widget((GtkWidget *)widget, GTK_TYPE_IMAGE, NULL, NULL) != NULL;
}

/* The thin layout: the terminals' tabs in the bottom dock's header row, the left docks' tab bar as a
 * column, the menu bar's titles as icons, menus with icons for the often used items and their whole height. */
static void test_thin_layout(void)
{
  Dock *shell_dock = panel_dock(&app, "shell");
  int tabs;
  GtkWidget *strip_card, *current_tab;
  VteTerminal *added;

  /* the strip sits in the header of the dock showing the Terminal panel, one tab per terminal */
  set_pane_visible(&app, app.shell.panel, TRUE);
  run_for(50);
  strip_card = gtk_widget_get_ancestor(app.shell.strip, GTK_TYPE_BOX);
  g_assert_true(gtk_widget_is_ancestor(app.shell.strip, shell_dock->header));
  g_assert_nonnull(strip_card);
  tabs = count_of(GTK_WIDGET(app.shell.strip_tabs), GTK_TYPE_LABEL);
  g_assert_cmpint(tabs, ==, shell_count(&app));
  added = open_shell(&app, NULL);
  run_for(50);
  g_assert_cmpint(count_of(GTK_WIDGET(app.shell.strip_tabs), GTK_TYPE_LABEL), ==, tabs + 1);
  current_tab = g_object_get_data(G_OBJECT(added), "t-code-tab");
  g_assert_true(gtk_widget_get_state_flags(current_tab) & GTK_STATE_FLAG_CHECKED);
  close_shell_tab(&app, added);
  run_for(50);
  g_assert_cmpint(count_of(GTK_WIDGET(app.shell.strip_tabs), GTK_TYPE_LABEL), ==, tabs);

  /* the left docks' tab bar as a column and back; the bottom and right stay rows */
  app.settings.left_vertical = TRUE;
  docks_apply_orientation(&app);
  g_assert_true(side_first_dock(&app, 0)->vertical);
  g_assert_true(gtk_widget_has_css_class(side_first_dock(&app, 0)->card, "tcode-vertical"));
  g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(side_first_dock(&app, 0)->switcher)), ==,
                  GTK_ORIENTATION_VERTICAL);
  g_assert_false(side_first_dock(&app, 1)->vertical);
  g_assert_false(gtk_widget_has_css_class(side_first_dock(&app, 1)->card, "tcode-vertical"));
  g_assert_false(side_first_dock(&app, 2)->vertical);
  g_assert_false(gtk_widget_has_css_class(side_first_dock(&app, 2)->card, "tcode-vertical"));
  /* the Source Control icon in a column: no number, the warning color while there are changes */
  GtkStackPage *scm_page = gtk_stack_get_page(panel_dock(&app, "scm")->stack,
                                              gtk_stack_get_child_by_name(panel_dock(&app, "scm")->stack, "scm"));
  char *scm_title = g_strdup(gtk_stack_page_get_title(scm_page));
  gtk_stack_page_set_title(scm_page, "SOURCE CONTROL  7");
  gboolean changed = FALSE;
  for (GtkWidget *b = gtk_widget_get_first_child(panel_dock(&app, "scm")->switcher); b;
       b = gtk_widget_get_next_sibling(b))
    changed |= gtk_widget_has_css_class(b, "tcode-scm-changed");
  g_assert_true(panel_dock(&app, "scm")->vertical); /* Source Control is a left panel */
  g_assert_null(find_widget(panel_dock(&app, "scm")->switcher, GTK_TYPE_LABEL, NULL, "tcode-scm-badge"));
  g_assert_true(changed);
  /* its title stays English inside, where the count is read from; the tooltip is in the language in use */
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) {
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    gtk_stack_page_set_title(scm_page, "SOURCE CONTROL  8");
    i18n_load_file(NULL);
    g_assert_nonnull(
        find_widget(panel_dock(&app, "scm")->switcher, GTK_TYPE_TOGGLE_BUTTON, "KAYNAK DENETİMİ  8", NULL));
  }
  gtk_stack_page_set_title(scm_page, scm_title);
  g_free(scm_title);
  app.settings.left_vertical = FALSE;
  docks_apply_orientation(&app);
  g_assert_false(side_first_dock(&app, 0)->vertical);
  g_assert_false(gtk_widget_has_css_class(side_first_dock(&app, 0)->card, "tcode-vertical"));
  g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(side_first_dock(&app, 0)->switcher)), ==,
                  GTK_ORIENTATION_HORIZONTAL);

  /* icons alone: the titles go, their tooltips name them; names again */
  app.settings.menu_titles = 1;
  title_bar_apply(&app);
  g_assert_cmpstr(gtk_widget_get_tooltip_text(gtk_widget_get_first_child(app.layout.menu_bar)), ==, "File");
  GtkWidget *title = find_widget(gtk_widget_get_first_child(app.layout.menu_bar), GTK_TYPE_LABEL, NULL, NULL);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "");
  app.settings.menu_titles = 0;
  title_bar_apply(&app);
  title = find_widget(gtk_widget_get_first_child(app.layout.menu_bar), GTK_TYPE_LABEL, NULL, NULL);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "File");
  g_assert_null(gtk_widget_get_tooltip_text(gtk_widget_get_first_child(app.layout.menu_bar)));
  GtkWidget *second = gtk_widget_get_next_sibling(gtk_widget_get_first_child(app.layout.menu_bar));
  g_assert_nonnull(second);
  title = find_widget(second, GTK_TYPE_LABEL, NULL, NULL);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "Settings");

  /* the dividers and the compact sizes load whatever the settings say */
  for (int divider = DIVIDER_THEME; divider <= DIVIDER_LINE; divider++) {
    app.settings.divider = divider;
    app.settings.compact = divider % 2;
    apply_theme(&app);
  }
  app.settings.divider = DIVIDER_THEME;
  app.settings.compact = TRUE;
  apply_theme(&app);

  /* a right-click menu: the known item's icon shows beside its label, the other lines up; all its size */
  g_assert_cmpstr(menu_icon_for("Copy Relative Path"), ==, "tcode-copy-symbolic");
  g_assert_cmpstr(menu_icon_for("Close"), ==, "tcode-close-symbolic");
  g_assert_null(menu_icon_for("Something Else"));
  g_assert_null(menu_icon_for(""));
  static const MenuItem items[] = {
    { "Copy Relative Path", nothing }, /* the widest: its icon needs room too */
    { "Something Else", nothing },
    { NULL, NULL },
    { "Open File", nothing },
    { "Close", nothing },
    { "Rename…", nothing },
    { "Paste", nothing },
    { NULL, NULL },
    { "Delete", nothing },
    { "Cut", nothing },
    { "Stage Changes", nothing },
  };
  context_menu(GTK_WIDGET(current_shell(&app)), 10, 10, items, G_N_ELEMENTS(items), NULL, NULL);
  run_for(100);
  GtkWidget *popover = find_widget(GTK_WIDGET(current_shell(&app)), GTK_TYPE_POPOVER_MENU, NULL, NULL);
  g_assert_nonnull(popover);
  run_until(has_image, popover); /* the icons come once it shows */
  GtkWidget *image = find_widget(popover, GTK_TYPE_IMAGE, NULL, NULL);
  g_assert_nonnull(image);
  g_assert_true(gtk_widget_get_visible(image));
  GtkWidget *scrolled = find_widget(popover, GTK_TYPE_SCROLLED_WINDOW, NULL, NULL);
  g_assert_nonnull(scrolled);
  run_until(has_height, scrolled); /* laid out: a slow runner takes more than the 100 ms above */
  int natural = 0;                 /* the whole menu shows: its list is not cut to a scrolling box */
  gtk_widget_measure(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scrolled)), GTK_ORIENTATION_VERTICAL, -1, NULL,
                     &natural, NULL, NULL);
  g_test_message("menu: list %d of %d px", gtk_widget_get_height(scrolled), natural);
  g_assert_cmpint(gtk_scrolled_window_get_min_content_height(GTK_SCROLLED_WINDOW(scrolled)), >, 0);
  g_assert_cmpint(gtk_widget_get_height(scrolled), >=, natural);
  gtk_widget_measure(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scrolled)), GTK_ORIENTATION_HORIZONTAL, -1, NULL,
                     &natural, NULL, NULL);
  g_test_message("menu: list %d of %d px wide", gtk_widget_get_width(scrolled), natural);
  g_assert_cmpint(gtk_widget_get_width(scrolled), >=, natural); /* no label cut at the right */
  gtk_popover_popdown(GTK_POPOVER(popover));
  run_for(50);

  /* Ctrl+Alt+L: relative line numbers on and off again */
  run_command(&app, "Toggle Relative Line Numbers");
  g_assert_true(app.settings.relative_numbers);
  run_command(&app, "Toggle Relative Line Numbers");
  g_assert_false(app.settings.relative_numbers);
}

/* Each panel's View command hides a shown panel and brings a hidden one back from wherever it is, also
 * from a side squeezed to nothing (a size saved on a bigger screen), which Ctrl+J then shows too
 * instead of hiding it. "View: Reset Panel Layout" puts everything back. */
static void test_panel_buttons(void)
{
  int h = gtk_widget_get_height(GTK_WIDGET(app.layout.vpaned));

  reset_panel_layout(&app);
  run_for(50);
  g_assert_true(button_on("files"));
  g_assert_false(button_on("scm")); /* a tab behind Files */
  g_assert_true(button_on("shell"));

  click_panel("scm");
  g_assert_true(panel_shown(&app, "scm"));
  g_assert_true(button_on("scm"));
  g_assert_false(button_on("files"));
  click_panel("scm"); /* shown: hidden */
  g_assert_false(panel_shown(&app, "scm"));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  click_panel("files");
  g_assert_true(panel_shown(&app, "files"));
  g_assert_true(gtk_widget_get_visible(app.layout.left));

  g_assert_cmpint(h, >, 200);
  gtk_paned_set_position(app.layout.vpaned, h - 10); /* the bottom squeezed to nothing */
  run_for(50);
  g_assert_false(panel_shown(&app, "shell"));
  g_assert_false(button_on("shell"));
  click_panel("shell");
  g_assert_true(panel_shown(&app, "shell"));
  g_assert_cmpint(gtk_paned_get_position(app.layout.vpaned), <=, h - 48);
  gtk_paned_set_position(app.layout.vpaned, h - 10);
  toggle_pane(&app, app.layout.bottom); /* Ctrl+J's side toggle: shown, not hidden */
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));
  g_assert_true(panel_shown(&app, "shell"));

  toggle_pane(&app, app.layout.left); /* Ctrl+B, then Ctrl+J: the left side stays hidden */
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  toggle_pane(&app, app.shell.panel);
  g_assert_false(panel_shown(&app, "shell"));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  toggle_pane(&app, app.shell.panel);
  g_assert_true(panel_shown(&app, "shell"));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  toggle_pane(&app, app.layout.left);
  g_assert_true(panel_shown(&app, "files"));

  move_panel_to_side(&app, "files", 2); /* moved right, its dock hidden, the bottom collapsed */
  click_panel("files");
  g_assert_false(panel_shown(&app, "files"));
  click_panel("shell");
  reset_panel_layout(&app);
  run_for(50);
  for (int i = 0; i < PANELS; i++)
    g_assert_true(panel_dock(&app, panel_names[i]) == side_first_dock(&app, panel_default_sides[i]));
  g_assert_true(panel_shown(&app, "files"));
  g_assert_true(panel_shown(&app, "shell"));
  g_assert_true(gtk_widget_get_visible(app.layout.right)); /* Outline, Hierarchy, Testing */
  g_assert_true(button_on("files"));
}

/* The Panels menu turns panels and parts of the window off and on. A panel turned off opens nowhere
 * (its command, its shortcut's show_sidebar_page), its icon is gone and a dock left with nothing else
 * hides; Source Control off runs no git (no branch). Turned on, it shows where it was. The menu bar
 * off: t-code's icon opens the same menus. */
static void test_interface_off(void)
{
  reset_panel_layout(&app);
  run_for(50);
  for (int i = 0; i < PANELS; i++) {
    char *name = g_strconcat("panel-", panel_names[i], NULL);
    g_assert_true(menu_checked(name));
    g_free(name);
  }
  g_assert_true(panel_shown(&app, "outline"));

  g_action_activate(panel_action("scm"), NULL);
  run_until(action_off, "panel-scm");
  g_assert_false(panel_enabled(&app, "scm"));
  g_assert_false(menu_checked("panel-scm"));
  g_assert_true(app.settings.panels_off & PANEL_SCM_OFF);
  show_sidebar_page(&app, "scm");
  click_panel("scm");
  g_assert_false(panel_shown(&app, "scm"));
  g_assert_true(panel_shown(&app, "files"));
  GtkWidget *scm = gtk_stack_get_child_by_name(panel_stack(&app, "scm"), "scm");
  g_assert_false(gtk_widget_get_visible(scm));
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.branch))));
  g_assert_null(app.project.repo_top);

  /* the right side's panels all off: its dock and the side hide; one back on shows them */
  set_panel_enabled(&app, "outline", FALSE);
  set_panel_enabled(&app, "hierarchy", FALSE);
  set_panel_enabled(&app, "testing", FALSE);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.right));
  g_assert_false(side_has_pages(&app, 2));
  set_panel_enabled(&app, "outline", TRUE);
  run_for(50);
  g_assert_true(panel_shown(&app, "outline"));
  g_assert_true(panel_side(&app, "outline") == 2);
  set_panel_enabled(&app, "hierarchy", TRUE);
  set_panel_enabled(&app, "testing", TRUE);
  set_panel_enabled(&app, "scm", TRUE);
  run_until(action_on, "panel-scm");
  g_assert_true(gtk_widget_get_visible(scm));
  g_assert_true(panel_shown(&app, "scm"));
  g_assert_true(menu_checked("panel-scm"));

  /* the window's parts */
  g_assert_true(gtk_widget_get_visible(app.layout.menu_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.logo_menu));
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-menu-bar"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-status-bar"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-build-buttons"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-side-buttons"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-search-bar"), NULL);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.search_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.menu_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.logo));
  g_assert_true(gtk_widget_get_visible(app.layout.logo_menu));
  g_assert_true(GTK_IS_POPOVER_MENU(gtk_menu_button_get_popover(GTK_MENU_BUTTON(app.layout.logo_menu))));
  g_assert_cmpint(
      gtk_popover_menu_get_flags(GTK_POPOVER_MENU(gtk_menu_button_get_popover(GTK_MENU_BUTTON(app.layout.logo_menu)))),
      ==, GTK_POPOVER_MENU_NESTED); /* each submenu as wide as its items */
  g_assert_false(gtk_widget_get_visible(app.status.bar));
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(app.status.build_buttons[0])));
  g_assert_false(gtk_widget_get_visible(app.layout.side_buttons[0]));
  g_assert_false(menu_checked("ui-status-bar"));
  app.settings.menu_bar = app.settings.status_bar = app.settings.build_buttons = app.settings.side_buttons = TRUE;
  app.settings.search_bar = TRUE;
  apply_interface(&app);
  g_assert_true(gtk_widget_get_visible(app.layout.search_bar));
  g_assert_true(menu_checked("ui-search-bar"));
  session_save_settings(&app);
  g_assert_true(gtk_widget_get_visible(app.layout.menu_bar));
  g_assert_true(gtk_widget_get_visible(app.status.bar));
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(app.status.build_buttons[1])));
  g_assert_true(gtk_widget_get_visible(app.layout.side_buttons[2]));
  g_assert_true(menu_checked("ui-menu-bar"));

  /* the tab bar's right-click menu: the Panels menu's actions, and its own dock's */
  Dock *dock = panel_dock(&app, "shell");
  GtkWidget *header = gtk_widget_get_first_child(dock->card);
  g_assert_true(gtk_widget_has_css_class(header, "tcode-dock-header"));
  g_assert_true(gtk_widget_activate_action(header, "dock.collapse", NULL));
  g_assert_true(dock->collapsed);
  g_assert_true(gtk_widget_activate_action(header, "dock.collapse", NULL));
  g_assert_false(dock->collapsed);
  g_assert_true(gtk_widget_activate_action(header, "win.panel-problems", NULL));
  g_assert_false(panel_enabled(&app, "problems"));
  g_assert_true(gtk_widget_activate_action(header, "dock.hide", NULL));
  g_assert_false(gtk_widget_get_visible(dock->card));
  set_panel_enabled(&app, "problems", TRUE);

  /* the left dock's tab bar right-click menu toggles horizontal/vertical */
  Dock *left_dock = side_first_dock(&app, 0);
  GtkWidget *left_header = left_dock->header;
  gboolean was_vertical = app.settings.left_vertical;
  g_assert_true(gtk_widget_activate_action(left_header, "dock.vertical", NULL));
  g_assert_cmpint(app.settings.left_vertical, ==, !was_vertical);
  g_assert_cmpint(left_dock->vertical, ==, !was_vertical);
  g_assert_true(gtk_widget_activate_action(left_header, "dock.vertical", NULL));
  g_assert_cmpint(app.settings.left_vertical, ==, was_vertical);
  g_assert_cmpint(left_dock->vertical, ==, was_vertical);

  /* the title bar's empty middle: the Panels menu instead of the window manager's (headless, its
   * buttons get no size here: that they keep their own clicks is not checked) */
  GtkWidget *titlebar = gtk_window_get_titlebar(app.window);
  GListModel *controllers = gtk_widget_observe_controllers(titlebar);
  GtkGesture *right = NULL;
  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !right; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller) &&
        gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(controller)) == GDK_BUTTON_SECONDARY &&
        gtk_event_controller_get_propagation_phase(GTK_EVENT_CONTROLLER(controller)) == GTK_PHASE_CAPTURE)
      right = GTK_GESTURE(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(right);
  g_signal_emit_by_name(right, "pressed", 1, gtk_widget_get_width(titlebar) / 2.0,
                        gtk_widget_get_height(titlebar) / 2.0);
  run_for(50);
  GtkWidget *title_pop = g_object_get_data(G_OBJECT(titlebar), "t-code-panels-pop");
  g_assert_true(GTK_IS_POPOVER_MENU(title_pop));
  g_assert_true(gtk_widget_get_visible(title_pop));
  gtk_popover_popdown(GTK_POPOVER(title_pop));

  /* the status bar's items one by one (its right-click menu): their slots hide, a plugin's item too,
   * also one that comes after the setting */
  GtkWidget *position = gtk_widget_get_parent(GTK_WIDGET(app.status.position));
  status_plugin_set(&app, "demo/one", "One");
  GtkWidget *one = find_widget(app.status.bar, GTK_TYPE_LABEL, "One", NULL);
  g_assert_nonnull(one);
  g_assert_true(gtk_widget_get_visible(position));
  g_strfreev(app.settings.status_off);
  app.settings.status_off = g_strdupv((char *[]){ "position", "plugin:demo/one", "plugin:demo/two", NULL });
  status_bar_apply(&app);
  g_assert_false(gtk_widget_get_visible(position));
  g_assert_false(gtk_widget_get_visible(one));
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.build))));
  status_plugin_set(&app, "demo/two", "Two");
  g_assert_false(gtk_widget_get_visible(find_widget(app.status.bar, GTK_TYPE_LABEL, "Two", NULL)));
  g_clear_pointer(&app.settings.status_off, g_strfreev);
  status_bar_apply(&app);
  g_assert_true(gtk_widget_get_visible(position));
  g_assert_true(gtk_widget_get_visible(one));
  status_plugin_clear(&app, "demo/one");
  status_plugin_clear(&app, "demo/two");
  session_save_settings(&app);
  reset_panel_layout(&app);
  run_for(50);
}

/* The label under widget that shows text, or NULL. */
static GtkWidget *label_under(GtkWidget *widget, const char *text)
{
  if (GTK_IS_LABEL(widget) && g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), text) == 0)
    return widget;
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
    GtkWidget *found = label_under(child, text);
    if (found)
      return found;
  }
  return NULL;
}

/* Shows an edge strip being dragged inwards by (dx, dy). */
static void drag_edge(int side, double dx, double dy)
{
  GListModel *controllers = gtk_widget_observe_controllers(app.layout.edges[side]);
  GObject *drag = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !drag; i++) {
    GObject *c = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_DRAG(c))
      drag = c;
    else
      g_object_unref(c);
  }
  g_object_unref(controllers);
  g_assert_nonnull(drag);
  g_signal_emit_by_name(drag, "drag-update", dx, dy);
  g_object_unref(drag);
}

static gboolean more_shown(gconstpointer more)
{
  return gtk_widget_get_visible(GTK_WIDGET(more));
}

static gboolean more_hidden(gconstpointer more)
{
  return !gtk_widget_get_visible(GTK_WIDGET(more));
}

/* Resizing the sides: the panels on the sides fit in a side's smallest width (shorter buttons, no
 * cut-off rows); dragged smaller than that, a side squeezes to nothing and hides on release (to open
 * at its last size), dragged back out first it stays; a hidden side's edge strip opens it when
 * dragged inwards. A dock's icons that do not fit its tab bar go into its "more" menu. */
/* The right side at about the width it opens at (its default or the last one dragged), not more. */
static gboolean right_side_usual(gconstpointer data G_GNUC_UNUSED)
{
  int max = 0, size;

  g_object_get(app.layout.rpaned, "max-position", &max, NULL);
  size = max - gtk_paned_get_position(app.layout.rpaned);
  return size >= 270 && size <= 320;
}

static void test_panel_resize(void)
{
  int w = gtk_widget_get_width(GTK_WIDGET(app.layout.rpaned));
  int max = 0;
  GtkWidget *more, *switcher;
  gboolean hidden_icon = FALSE;

  reset_panel_layout(&app);
  run_for(100);
  for (int i = 0; i < PANELS; i++) {
    int side = panel_side(&app, panel_names[i]), min = 0;
    GtkWidget *child = gtk_stack_get_child_by_name(panel_stack(&app, panel_names[i]), panel_names[i]);

    if (side == 1 && strcmp(panel_names[i], "debug") != 0) /* the bottom's are as wide as the window; */
      continue;                                            /* the Debug panel often moves to a side */
    if (GTK_IS_SCROLLED_WINDOW(child))
      child = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
    if (GTK_IS_VIEWPORT(child))
      child = gtk_viewport_get_child(GTK_VIEWPORT(child));
    gtk_widget_measure(child, GTK_ORIENTATION_HORIZONTAL, -1, &min, NULL, NULL, NULL);
    if (min > 170) /* the smallest side */
      g_test_message("%s is at least %d wide", panel_names[i], min);
    g_assert_cmpint(min, <=, 170);
  }
  /* Nor does the editor area's hint ask for a whole sentence's width (shown here: nothing is open),
   * nor the editor area as the bottom side's neighbour for any height. */
  {
    int min = 0, min_height = 0;
    gtk_widget_measure(GTK_WIDGET(app.editors.area), GTK_ORIENTATION_HORIZONTAL, -1, &min, NULL, NULL, NULL);
    g_assert_cmpint(min, <=, 170);
    gtk_widget_measure(gtk_paned_get_start_child(app.layout.vpaned), GTK_ORIENTATION_VERTICAL, -1, &min_height, NULL,
                       NULL, NULL);
    g_assert_cmpint(min_height, ==, 0);
  }

  /* The left side: dragged below its smallest width, out again, below again, released. */
  app.layout.pressed = TRUE;
  gtk_paned_set_position(app.layout.hpaned, 240);
  gtk_paned_set_position(app.layout.hpaned, 120);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 0);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  gtk_paned_set_position(app.layout.hpaned, 200);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 200);
  gtk_paned_set_position(app.layout.hpaned, 60);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 0);
  end_pane_drag(&app);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 200);
  g_assert_true(gtk_widget_get_visible(app.layout.edges[0]));

  /* Its edge strip: a twitch does nothing, a drag opens it as wide as the pointer came. */
  app.layout.pressed = TRUE;
  drag_edge(0, 2, 0);
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  drag_edge(0, 90, 0);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 0); /* too narrow yet */
  drag_edge(0, 260, 0);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 260);
  end_pane_drag(&app);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.edges[0]));

  /* The right side and the bottom the same way. */
  g_object_get(app.layout.rpaned, "max-position", &max, NULL);
  g_assert_cmpint(max, >, 600);
  app.layout.pressed = TRUE;
  gtk_paned_set_position(app.layout.rpaned, max - 100);
  g_assert_cmpint(gtk_paned_get_position(app.layout.rpaned), ==, max);
  end_pane_drag(&app);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.right));
  g_assert_true(gtk_widget_get_visible(app.layout.edges[2]));
  app.layout.pressed = TRUE;
  drag_edge(2, -300, 0);
  end_pane_drag(&app);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(app.layout.right));
  run_for(1000);
  g_assert_cmpint(gtk_widget_get_width(app.layout.right), >=, 290);

  g_object_get(app.layout.vpaned, "max-position", &max, NULL);
  app.layout.pressed = TRUE;
  gtk_paned_set_position(app.layout.vpaned, max - 60);
  end_pane_drag(&app);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));
  g_assert_true(gtk_widget_get_visible(app.layout.edges[1]));
  app.layout.pressed = TRUE;
  drag_edge(1, 0, -200);
  end_pane_drag(&app);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));
  g_assert_false(gtk_widget_get_visible(app.layout.edges[1]));

  /* Seven icons in a narrow dock: some go into "more", which shows them. */
  for (int i = 0; i < PANELS; i++)
    if (panel_default_sides[i] == 2)
      move_panel_to_side(&app, panel_names[i], 0);
  gtk_paned_set_position(app.layout.hpaned, 180);
  more = find_widget(side_first_dock(&app, 0)->card, GTK_TYPE_MENU_BUTTON, "More Panels", NULL);
  g_assert_nonnull(more);
  run_until(more_shown, more);
  g_assert_true(gtk_widget_get_visible(more));
  switcher = side_first_dock(&app, 0)->switcher;
  for (GtkWidget *icon = gtk_widget_get_first_child(switcher); icon; icon = gtk_widget_get_next_sibling(icon))
    hidden_icon |= gtk_widget_get_opacity(icon) == 0;
  g_assert_true(hidden_icon);
  gtk_menu_button_popup(GTK_MENU_BUTTON(more));
  run_for(50);
  g_assert_nonnull(label_under(GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(more))), "Testing"));
  gtk_menu_button_popdown(GTK_MENU_BUTTON(more));
  gtk_paned_set_position(app.layout.hpaned, MIN(w - 300, 700));
  run_until(more_hidden, more);
  g_assert_false(gtk_widget_get_visible(more));

  /* Reset from a wide left side: the right side keeps its width, the room the left gives back goes to the editors */
  reset_panel_layout(&app);
  run_until(right_side_usual, NULL);
  g_assert_true(right_side_usual(NULL));
  run_for(50);
}

/* The toplevel window showing a label with text (a dialog), or NULL. */
static GtkWindow *window_saying(gconstpointer text)
{
  GtkWindow *found = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(gtk_window_get_toplevels()) && !found; i++) {
    GtkWindow *window = g_list_model_get_item(gtk_window_get_toplevels(), i);
    if (label_under(GTK_WIDGET(window), text))
      found = window;
    g_object_unref(window);
  }
  return found;
}

static gboolean shows(gconstpointer text)
{
  return window_saying(text) != NULL;
}

static gboolean build_label_is_target(gconstpointer data G_GNUC_UNUSED)
{
  char *target = project_summary(&app);
  gboolean same = g_strcmp0(gtk_label_get_text(app.status.build), target) == 0;

  g_free(target);
  return same;
}

/* A file whose language server is not on PATH shows "No LSP"; its click opens the window with the
 * commands that install it. Without a file there is no notice. */
static void test_no_lsp(void)
{
  char *saved_path = g_strdup(g_getenv("PATH")), *path = file("notes.yaml");
  GtkWindow *install = NULL;

  g_setenv("PATH", "/nonexistent", TRUE);
  open_file(&app, path);
  run_for(20);
  update_status(&app);
  g_assert_true(gtk_widget_get_visible(app.status.no_lsp));
  g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(app.status.no_lsp), "yaml-language-server"));
  g_signal_emit_by_name(app.status.no_lsp, "clicked");
  GListModel *toplevels = gtk_window_get_toplevels();
  for (guint i = 0; i < g_list_model_get_n_items(toplevels) && !install; i++) {
    GtkWindow *each = g_list_model_get_item(toplevels, i);
    if (g_strcmp0(gtk_window_get_title(each), "Install yaml-language-server") == 0)
      install = each;
    g_object_unref(each);
  }
  g_assert_nonnull(install);
  gtk_window_close(install);

  g_setenv("PATH", saved_path ? saved_path : "", TRUE);
  close_all_tabs(&app); /* no file, no notice */
  update_status(&app);
  g_assert_false(gtk_widget_get_visible(app.status.no_lsp));
  g_free(path);
  g_free(saved_path);
}

static gboolean file_exists(gconstpointer path)
{
  return g_file_test(path, G_FILE_TEST_EXISTS);
}

/* The server is put on PATH while its file is open ("No LSP" shown, as after a symlink into
 * /usr/local/bin): the notice goes and the server starts for the file, without a restart. */
static void test_lsp_installed_while_open(void)
{
  char *saved_path = g_strdup(g_getenv("PATH")), *path = file("later.yaml");
  char *dir = g_dir_make_tmp("t-code-later-XXXXXX", NULL), *marker = g_build_filename(dir, "started", NULL);
  char *body = g_strdup_printf("#!/bin/sh\ntouch '%s'\nexec cat >/dev/null\n", marker);
  char *server = write_at(dir, "yaml-language-server", body, -1, 0755);

  add_cmd(server);
  g_setenv("PATH", "/nonexistent", TRUE);
  open_file(&app, path);
  run_for(20);
  update_status(&app);
  g_assert_true(gtk_widget_get_visible(app.status.no_lsp));

  char *with_server = g_strconcat(dir, G_SEARCHPATH_SEPARATOR_S, saved_path ? saved_path : "", NULL);
  g_setenv("PATH", with_server, TRUE);
  update_status(&app); /* any later update: a tab switch, a click in another panel */
  g_assert_false(gtk_widget_get_visible(app.status.no_lsp));
  run_until(file_exists, marker);
  g_assert_true(g_file_test(marker, G_FILE_TEST_EXISTS));

  close_all_tabs(&app);
  lsp_stop(&app);
  g_setenv("PATH", saved_path ? saved_path : "", TRUE);
  g_unlink(server);
  g_unlink(marker);
  g_rmdir(dir);
  g_free(with_server);
  g_free(server);
  g_free(body);
  g_free(marker);
  g_free(dir);
  g_free(path);
  g_free(saved_path);
}

static Sym *outline_sym(const char *name, int kind, int line, int end_line)
{
  Sym *sym = g_new0(Sym, 1);

  sym->name = g_strdup(name);
  sym->kind = kind;
  sym->line = sym->name_line = line;
  sym->end_line = end_line;
  sym->end_column = 50;
  sym->name_column = 2;
  sym->children = g_ptr_array_new();
  return sym;
}

static void outline_sym_free(Sym *sym)
{
  g_ptr_array_set_free_func(sym->children, (GDestroyNotify)outline_sym_free);
  g_ptr_array_unref(sym->children);
  g_free(sym->name);
  g_free(sym);
}

/* The Outline panel lists the current editor's symbols indented, selects the one around the cursor
 * and goes to one when clicked; with no editor it says so. */
static void test_outline(void)
{
  char *path = file("outline.c"), *text;
  Tab *tab;
  GPtrArray *roots = g_ptr_array_new_with_free_func((GDestroyNotify)outline_sym_free);
  Sym *shape = outline_sym("Shape", 23, 0, 3);
  GtkTextIter iter;

  g_assert_true(g_file_set_contents(path, "struct Shape {\n  int w;\n  int h;\n};\nint main(void) {}\n", -1, NULL));
  open_file(&app, path);
  tab = current_tab(&app);
  g_assert_nonnull(tab);
  run_until(loaded, tab); /* under ASan the text can come in after 50 ms */
  g_ptr_array_add(shape->children, outline_sym("w", 8, 1, 1));
  g_ptr_array_add(shape->children, outline_sym("h", 8, 2, 2));
  g_ptr_array_add(roots, shape);
  g_ptr_array_add(roots, outline_sym("main", 12, 4, 4));
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &iter, 2, 4);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);

  /* outline_fill is what the symbols' answer does; symbols_at reads the editor's own, so the
   * selection follows them: none here. */
  outline_fill(&app, tab, roots);
  text = outline_text(&app);
  g_assert_cmpstr(text, ==, "S Shape\n  · w\n  · h\nƒ main\n");
  g_free(text);
  GtkWidget *list = find_widget(find_widget(GTK_WIDGET(app.window), G_TYPE_NONE, NULL, "tcode-outline"),
                                GTK_TYPE_LIST_VIEW, NULL, NULL);
  g_assert_nonnull(list);
  g_signal_emit_by_name(list, "activate", 3); /* main */
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &iter,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
  g_assert_cmpint(gtk_text_iter_get_line(&iter), ==, 4);
  g_assert_cmpint(gtk_text_iter_get_line_offset(&iter), ==, 2);

  /* New symbols after an edit: the rows of the same symbols stay (a file with tens of thousands of
   * them made every row again on each change) and take their new places; the others are new. */
  GListModel *model = G_LIST_MODEL(gtk_list_view_get_model(GTK_LIST_VIEW(list)));
  GObject *first = g_list_model_get_item(model, 0), *third = g_list_model_get_item(model, 2);
  GObject *last = g_list_model_get_item(model, 3);
  GPtrArray *edited = g_ptr_array_new_with_free_func((GDestroyNotify)outline_sym_free);
  Sym *shape2 = outline_sym("Shape", 23, 0, 3);
  g_ptr_array_add(shape2->children, outline_sym("w", 8, 1, 1));
  g_ptr_array_add(shape2->children, outline_sym("height", 8, 2, 2));
  g_ptr_array_add(edited, shape2);
  g_ptr_array_add(edited, outline_sym("main", 12, 5, 5));
  g_assert_true(
      g_file_set_contents(path, "struct Shape {\n  int w;\n  int height;\n};\n\nint main(void) {}\n", -1, NULL));
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer),
                           "struct Shape {\n  int w;\n  int height;\n};\n\nint main(void) {}\n", -1);
  outline_fill(&app, tab, edited);
  text = outline_text(&app);
  g_assert_cmpstr(text, ==, "S Shape\n  · w\n  · height\nƒ main\n");
  g_free(text);
  GObject *first2 = g_list_model_get_item(model, 0), *third2 = g_list_model_get_item(model, 2);
  GObject *last2 = g_list_model_get_item(model, 3);
  g_assert_true(first2 == first);
  g_assert_true(last2 == last);
  g_assert_true(third2 != third);
  g_object_unref(first);
  g_object_unref(third);
  g_object_unref(last);
  g_object_unref(first2);
  g_object_unref(third2);
  g_object_unref(last2);
  g_signal_emit_by_name(list, "activate", 3); /* main, at its new line */
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &iter,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
  g_assert_cmpint(gtk_text_iter_get_line(&iter), ==, 5);
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), FALSE);
  g_ptr_array_unref(edited);
  g_ptr_array_unref(roots);
  outline_fill(&app, NULL, NULL);
  text = outline_text(&app);
  g_assert_cmpstr(text, ==, "(Open a file to see its symbols.)\n");
  g_free(text);

  /* Switching tabs shows the new tab's outline, not the one it leaves (switch-page comes before the
   * notebook's current page changes). */
  char *md = file("outline.md");
  GtkNotebook *group = app.editors.active;
  g_assert_true(g_file_set_contents(md, "# Notes\n", -1, NULL));
  open_preview(&app, md);
  run_for(50);
  g_assert_cmpint(gtk_notebook_get_n_pages(group), ==, 2);
  gtk_notebook_set_current_page(group, 0); /* outline.c */
  g_assert_true(current_tab(&app) == tab);
  text = outline_text(&app);
  g_assert_cmpstr(text, !=, "(Open a file to see its symbols.)\n");
  g_free(text);
  gtk_notebook_set_current_page(group, 1); /* the preview */
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_PREVIEW);
  text = outline_text(&app);
  g_assert_cmpstr(text, ==, "(Open a file to see its symbols.)\n");
  g_free(text);
  close_all_tabs(&app);
  g_free(md);
  g_free(path);
}

/* Switching projects clears stale state from the previous project (Outline, SCM message, status
 * say, Hierarchy, Problems). */
static void test_project_switch_clears_state(void)
{
  char *orig = g_strdup(app.project.root);
  char *other = g_dir_make_tmp("t-code-switch-XXXXXX", NULL);
  char *path = file("switch_stale.c"), *text;
  GPtrArray *roots = g_ptr_array_new_with_free_func((GDestroyNotify)outline_sym_free);

  g_assert_nonnull(other);
  g_assert_true(g_file_set_contents(path, "int old_fn(void) { return 0; }\n", -1, NULL));
  open_file(&app, path);
  Tab *tab = current_tab(&app);
  g_assert_nonnull(tab);
  run_until(loaded, tab);
  g_ptr_array_add(roots, outline_sym("old_fn", 12, 0, 0));
  outline_fill(&app, tab, roots);
  g_ptr_array_unref(roots);
  text = outline_text(&app);
  g_assert_cmpstr(text, ==, "ƒ old_fn\n");
  g_free(text);

  status_say(&app, "Old project notice");
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Old project notice");

  GtkWidget *scm_msg = find_widget(app.scm, GTK_TYPE_TEXT_VIEW, NULL, NULL);
  g_assert_nonnull(scm_msg);
  GtkTextBuffer *msg_buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(scm_msg));
  gtk_text_buffer_set_text(msg_buf, "Draft commit from old project", -1);

  open_project(&app, other);
  run_for(50);

  text = outline_text(&app);
  g_assert_cmpstr(text, ==, "(Open a file to see its symbols.)\n");
  g_free(text);

  g_assert_cmpstr(gtk_label_get_text(app.status.build), !=, "Old project notice");

  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(msg_buf, &start, &end);
  text = gtk_text_buffer_get_text(msg_buf, &start, &end, FALSE);
  g_assert_cmpstr(text, ==, "");
  g_free(text);

  text = hierarchy_text();
  g_assert_true(g_str_has_prefix(text, "[]\n"));
  g_free(text);

  open_project(&app, orig);
  run_for(50);
  close_all_tabs(&app);
  g_rmdir(other);
  g_free(other);
  g_free(orig);
  g_free(path);
}

/* A plugin's "say" stays in the status bar for a few seconds: status updates (diagnostics, tab
 * changes, many a second while typing) used to replace it at once. Then the Build target is back. */
static void test_status_say(void)
{
  status_say(&app, "Word Count: 12 words");
  update_status(&app);
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Word Count: 12 words");
  run_for(500);
  update_status(&app);
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Word Count: 12 words");
  status_say(&app, "Plugins reloaded"); /* a newer one starts its own time */
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Plugins reloaded");
  run_until(build_label_is_target, NULL);
  g_assert_true(build_label_is_target(NULL));
  g_assert_cmpuint(app.status.say_id, ==, 0);
}

/* A folder whose name holds a control character (Ctrl+C, a carriage return) is not typed into the
 * shell: it would act on the line, not be part of it. */
static void test_shell_control_chars(void)
{
  status_say(&app, "");
  cd_in_shell(&app, "/tmp/a\003b");
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==,
                  "A name with a control character in it is not typed into the terminal");
  status_say(&app, "");
  cd_in_shell(&app, "/tmp/a\rrm -rf x");
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==,
                  "A name with a control character in it is not typed into the terminal");
  status_say(&app, "");
  cd_in_shell(&app, "/tmp/naïve dir"); /* only control characters: the rest goes, quoted */
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "");
}

/* The control socket is the user's alone; a preview follows web and mail links only (a README's link to
 * another scheme could start any program registered for it). */
static void test_socket_and_links_private(void)
{
  GStatBuf st;
  char *path = put(app.project.root, "LINKS.md", "[a](ssh://evil.invalid/x)\n", 0644);
  Preview *p;

#ifdef G_OS_WIN32 /* no such bits, and no stat of a socket: it is in the user's own temporary folder */
  (void)st;
  g_assert_true(g_file_test(app.paths.socket, G_FILE_TEST_EXISTS));
#else
  g_assert_cmpint(g_stat(app.paths.socket, &st), ==, 0);
  g_assert_cmpint(st.st_mode & 0777, ==, 0600);
#endif

  open_preview_rendered(path);
  p = current_tab(&app)->preview;
  g_assert_nonnull(p);
  status_say(&app, "");
  preview_follow(p, "ssh://evil.invalid/x");
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Only web and mail links open from a preview");
  status_say(&app, "");
  preview_follow(p, "#nowhere"); /* an anchor: no message */
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "");
  close_everything();
  g_free(path);
}

/* "Check for Updates Now" answers on screen: the latest release, a newer one's window, or no answer
 * (it used to print to stderr only). curl is a script that answers like GitHub's API. */
static void test_update_check_now(void)
{
  char *bin = g_build_filename(app.project.root, "update-bin", NULL);
  char *saved_path = g_strdup(g_getenv("PATH")),
       *path_env = g_strdup_printf("%s" G_SEARCHPATH_SEPARATOR_S "%s", bin, saved_path ? saved_path : "");
  char *same = g_strdup_printf("#!/bin/sh\necho '{\"tag_name\":\"v%s\",\"html_url\":\"https://example.invalid\"}'\n",
                               TCODE_VERSION);
  char *latest = g_strdup_printf("You have the latest release, t-code %s.", TCODE_VERSION);
  const char *offline = "Could not check for updates: no answer from GitHub (offline?).";

  g_setenv("PATH", path_env, TRUE);
  char *curl = put(bin, "curl", same, 0755);
  add_cmd(curl);
  g_free(curl);
  if (!found_in(bin, "curl")) {
    g_test_skip("another curl is found before the fake one");
    g_setenv("PATH", saved_path, TRUE);
    g_free(latest);
    g_free(same);
    g_free(path_env);
    g_free(saved_path);
    g_free(bin);
    return;
  }
  updates_check_now(&app);
  run_until(shows, latest);
  g_assert_true(shows(latest));
  gtk_window_destroy(window_saying(latest));

  g_free(put(bin, "curl", "#!/bin/sh\nexit 6\n", 0755)); /* could not resolve host */
  updates_check_now(&app);
  run_until(shows, offline);
  g_assert_true(shows(offline));
  gtk_window_destroy(window_saying(offline));

  g_free(
      put(bin, "curl", "#!/bin/sh\necho '{\"tag_name\":\"v99.0\",\"html_url\":\"https://example.invalid\"}'\n", 0755));
  updates_check_now(&app);
  run_until(shows, "t-code 99.0 is out");
  g_assert_true(shows("t-code 99.0 is out"));
  gtk_window_destroy(window_saying("t-code 99.0 is out"));
  run_for(50);

  g_setenv("PATH", saved_path, TRUE);
  g_free(latest);
  g_free(same);
  g_free(path_env);
  g_free(saved_path);
  g_free(bin);
}

/* The open Settings window, or NULL. */
static GtkWindow *find_settings(void)
{
  GtkWindow *settings = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(gtk_window_get_toplevels()); i++) {
    GtkWindow *window = g_list_model_get_item(gtk_window_get_toplevels(), i);
    if (g_strcmp0(gtk_window_get_title(window), "Settings") == 0)
      settings = window;
    g_object_unref(window);
  }
  return settings;
}

static gboolean settings_shown(gconstpointer data G_GNUC_UNUSED)
{
  return find_settings() != NULL;
}

/* The Settings window, once it shows (it opens again after a preset: slower drawing takes longer). */
static GtkWindow *settings_window(void)
{
  run_until(settings_shown, NULL);
  return find_settings();
}

/* The widgets of type under widget. */
static int count_of(GtkWidget *widget, GType type)
{
  int n = G_TYPE_CHECK_INSTANCE_TYPE(widget, type);

  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    n += count_of(child, type);
  return n;
}

static GtkStack *settings_stack(GtkWindow *settings)
{
  for (GtkWidget *child = gtk_widget_get_first_child(gtk_window_get_child(settings)); child;
       child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_STACK(child))
      return GTK_STACK(child);
  return NULL;
}

/* The font buttons under widget, in order. */
static void font_buttons(GtkWidget *widget, GPtrArray *found)
{
  if (GTK_IS_FONT_DIALOG_BUTTON(widget))
    g_ptr_array_add(found, widget);
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    font_buttons(child, found);
}

/* The Settings window lists its pages on the left, each scrolling when the window is smaller; every
 * setting is still there, and it opens again on the page it closed on. */
static void test_settings_pages(void)
{
  static const char *const pages[] = { "general", "editor", "indentation", "appearance", "c",
                                       "servers", "keys",   "files",       NULL };
  GtkWindow *settings;
  GtkStack *stack;
  int switches = 0;

  show_settings(&app);
  run_for(50);
  settings = settings_window();
  g_assert_nonnull(settings);
  g_assert_true(gtk_window_get_resizable(settings));
  stack = settings_stack(settings);
  g_assert_nonnull(stack);
  g_assert_cmpstr(gtk_stack_get_visible_child_name(stack), ==, "general");
  g_assert_cmpint(count_of(gtk_window_get_child(settings), GTK_TYPE_STACK_SIDEBAR), ==, 1);
  for (int i = 0; pages[i]; i++) {
    GtkWidget *page = gtk_stack_get_child_by_name(stack, pages[i]);
    g_assert_nonnull(page);
    g_assert_true(GTK_IS_SCROLLED_WINDOW(page));
    if (i) /* its rows come when it is shown */
      g_assert_cmpint(count_of(page, GTK_TYPE_SWITCH), ==, 0);
    gtk_stack_set_visible_child_name(stack, pages[i]);
    switches += count_of(page, GTK_TYPE_SWITCH);
  }
  /* none lost on the way; one per built-in server; HTML previews' tabs when built with WebKitGTK */
  g_assert_cmpint(switches, ==, 32 + SERVER_NONE + has_preview("index.html"));
  /* the editor's font: fixed width ones only; the Files panel's and the interface's: any */
  GPtrArray *fonts = g_ptr_array_new();
  font_buttons(gtk_stack_get_child_by_name(stack, "appearance"), fonts);
  g_assert_cmpuint(fonts->len, ==, 3);
  g_assert_nonnull(gtk_font_dialog_get_filter(gtk_font_dialog_button_get_dialog(fonts->pdata[0])));
  g_assert_null(gtk_font_dialog_get_filter(gtk_font_dialog_button_get_dialog(fonts->pdata[1])));
  g_assert_null(gtk_font_dialog_get_filter(gtk_font_dialog_button_get_dialog(fonts->pdata[2])));
  g_ptr_array_free(fonts, TRUE);
  gtk_stack_set_visible_child_name(stack, "appearance");
  gtk_window_destroy(settings);
  run_for(50);
  show_settings(&app);
  run_for(50);
  settings = settings_window();
  g_assert_cmpstr(gtk_stack_get_visible_child_name(settings_stack(settings)), ==, "appearance");
  GtkSelectionModel *rows = gtk_stack_get_pages(settings_stack(settings)); /* what the list on the left shows */
  g_assert_true(gtk_selection_model_is_selected(rows, 3));
  g_assert_false(gtk_selection_model_is_selected(rows, 0));
  g_object_unref(rows);
  gtk_stack_set_visible_child_name(settings_stack(settings), "general"); /* as it was, for the other tests */
  gtk_window_destroy(settings);
  run_for(50);
}

/* The button under root whose label is text, or NULL. */
static GtkWidget *button_labeled(GtkWidget *root, const char *text)
{
  if (GTK_IS_BUTTON(root) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), text) == 0)
    return root;
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
    GtkWidget *found = button_labeled(child, text);
    if (found)
      return found;
  }
  return NULL;
}

/* The clangd presets on the C / C++ page: "Plain clangd" sets clangd's and glibc's own values,
 * "t-code defaults" the measured ones; each time the window opens again on the same page. */
static void test_settings_clangd_presets(void)
{
  GtkWindow *settings;

  show_settings(&app);
  run_for(50);
  settings = settings_window();
  gtk_stack_set_visible_child_name(settings_stack(settings), "c");
  g_signal_emit_by_name(button_labeled(GTK_WIDGET(settings), "Plain clangd"), "clicked");
  run_for(100);
  g_assert_cmpint(app.settings.clangd.threads, ==, 0);
  g_assert_cmpint(app.settings.clangd.arenas, ==, 0);
  g_assert_cmpint(app.settings.clangd.mmap_threshold_kb, ==, 0);
  g_assert_false(app.settings.clangd.pch_on_disk);
  settings = settings_window();
  g_assert_nonnull(settings);
  g_assert_cmpstr(gtk_stack_get_visible_child_name(settings_stack(settings)), ==, "c");

  g_signal_emit_by_name(button_labeled(GTK_WIDGET(settings), "t-code defaults"), "clicked");
  run_for(100);
  g_assert_cmpint(app.settings.clangd.threads, ==, 2);
  g_assert_cmpint(app.settings.clangd.arenas, ==, 1);
  g_assert_cmpint(app.settings.clangd.mmap_threshold_kb, ==, 64);
  g_assert_true(app.settings.clangd.pch_on_disk && app.settings.clangd.preamble_dir);
  settings = settings_window();
  g_assert_nonnull(settings);
  gtk_stack_set_visible_child_name(settings_stack(settings), "general"); /* as it was, for the other tests */
  gtk_window_destroy(settings);
  run_for(50);
}

/* "Help: Having a Problem?": the new issue's address carries the version; the clangd button switches
 * between the presets, saying which one runs. */
static void test_problem_window(void)
{
  g_autofree char *url = problem_issue_url();
  GtkWindow *window = NULL;
  GtkWidget *button;

  g_assert_true(g_str_has_prefix(url, "https://github.com/suacayipkisi/t-code/issues/new?body=t-code%20"));
  g_assert_nonnull(strstr(url, TCODE_VERSION));
  g_assert_null(strchr(url, ' '));
  g_assert_null(strchr(url, '\n'));

  run_command(&app, "Help: Having a Problem?");
  run_for(50);
  GList *all = gtk_window_list_toplevels();
  for (GList *l = all; l; l = l->next)
    if (gtk_widget_has_css_class(l->data, "tcode-problem"))
      window = l->data;
  g_list_free(all);
  g_assert_nonnull(window);
  g_assert_nonnull(button_labeled(GTK_WIDGET(window), "Open a New Issue on GitHub"));

  g_assert_cmpint(app.settings.clangd.threads, ==, 2);
  button = button_labeled(GTK_WIDGET(window), "Use Plain clangd");
  g_assert_nonnull(button);
  g_signal_emit_by_name(button, "clicked");
  run_for(50);
  g_assert_cmpint(app.settings.clangd.threads, ==, 0);
  g_assert_false(app.settings.clangd.pch_on_disk);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Back to t-code Defaults");

  g_signal_emit_by_name(button, "clicked");
  run_for(50);
  g_assert_cmpint(app.settings.clangd.threads, ==, 2);
  g_assert_true(app.settings.clangd.pch_on_disk);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Use Plain clangd");
  gtk_window_destroy(window);
  run_for(50);
}

/* The interface font: GTK's font for everything without one of its own; t-code's own (Inter, built in)
 * unless one is set; "System" on the Appearance page gives the desktop's, "Default" t-code's back;
 * settings.ini keeps it (empty: t-code's, "system": the desktop's). */
static void test_interface_font(void)
{
  GtkSettings *settings = gtk_settings_get_default();
  char *now = NULL;
  GtkWindow *window;

  g_set_str(&app.settings.ui_font, "Serif 13");
  apply_theme(&app);
  g_object_get(settings, "gtk-font-name", &now, NULL);
#ifdef G_OS_WIN32 /* and a font with the symbols it may not have */
  g_assert_cmpstr(now, ==, "Serif,Segoe UI 13");
#else
  g_assert_cmpstr(now, ==, "Serif 13");
#endif
  g_free(now);

  session_save_settings(&app);
  g_clear_pointer(&app.settings.ui_font, g_free);
  session_load_settings(&app);
  g_assert_cmpstr(app.settings.ui_font, ==, "Serif 13");

  show_settings(&app);
  run_for(50);
  window = settings_window();
  g_assert_nonnull(window);
  gtk_stack_set_visible_child_name(settings_stack(window), "appearance");
  GtkWidget *system = button_labeled(GTK_WIDGET(window), "System");
  GtkWidget *standard = button_labeled(GTK_WIDGET(window), "Default");
  g_assert_nonnull(system);
  g_assert_nonnull(standard);
  g_assert_true(gtk_widget_get_sensitive(system));
  g_assert_true(gtk_widget_get_sensitive(standard));

  g_signal_emit_by_name(system, "clicked"); /* the desktop's */
  g_assert_cmpstr(app.settings.ui_font, ==, "system");
  g_assert_false(gtk_widget_get_sensitive(system));
  g_assert_true(gtk_widget_get_sensitive(standard));
  g_object_get(settings, "gtk-font-name", &now, NULL);
  g_assert_false(g_str_has_prefix(now, "Inter"));
  g_free(now);
  session_load_settings(&app);
  g_assert_cmpstr(app.settings.ui_font, ==, "system");

  g_signal_emit_by_name(standard, "clicked"); /* t-code's own: added from its resources */
  g_assert_null(app.settings.ui_font);
  g_assert_false(gtk_widget_get_sensitive(standard));
  g_assert_true(gtk_widget_get_sensitive(system));
  g_object_get(settings, "gtk-font-name", &now, NULL);
  g_assert_true(g_str_has_prefix(now, "Inter Variable") && g_str_has_suffix(now, " 10.5"));
  char *family = g_strndup(now, strlen(now) - strlen(" 10.5"));
  g_strdelimit(family, ",", '\0'); /* the first: the one after it only fills in symbols */
  g_assert_nonnull(pango_font_map_get_family(pango_cairo_font_map_get_default(), family));
  g_free(family);
  g_free(now);
#ifdef G_OS_WIN32 /* symbols Inter does not have; elsewhere it depends on the fonts installed */
  run_for(50);
  PangoLayout *symbols = gtk_widget_create_pango_layout(app.status.bar, "\u23f8 \u26a0 \u27f6 \u2387");
  g_assert_cmpint(pango_layout_get_unknown_glyphs_count(symbols), ==, 0);
  g_object_unref(symbols);
#endif
  GtkWidget *shown = gtk_widget_get_first_child(gtk_widget_get_parent(system));
  g_assert_null(strchr(
      pango_font_description_get_family(gtk_font_dialog_button_get_font_desc(GTK_FONT_DIALOG_BUTTON(shown))), ','));
  session_load_settings(&app); /* saved empty: still t-code's */
  g_assert_null(app.settings.ui_font);
  gtk_stack_set_visible_child_name(settings_stack(window), "general"); /* as it was, for the other tests */
  gtk_window_destroy(window);
  run_for(50);
}

/* The Settings window's language drop-down: the one whose second name is English. */
static GtkDropDown *language_choice(GtkWidget *root)
{
  if (GTK_IS_DROP_DOWN(root)) {
    GListModel *names = gtk_drop_down_get_model(GTK_DROP_DOWN(root));
    if (GTK_IS_STRING_LIST(names) && g_list_model_get_n_items(names) >= 2 &&
        g_strcmp0(gtk_string_list_get_string(GTK_STRING_LIST(names), 1), "English") == 0)
      return GTK_DROP_DOWN(root);
  }
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
    GtkDropDown *found = language_choice(child);
    if (found)
      return found;
  }
  return NULL;
}

/* The desktop's by default (no value; "system", which 0.5.7 wrote, is the same), English saved as "en". */
static void test_language_setting(void)
{
  GtkWindow *window;
  GtkDropDown *choice;

  g_clear_pointer(&app.settings.language, g_free);
  show_settings(&app);
  run_for(50);
  window = settings_window();
  g_assert_nonnull(window);
  choice = language_choice(GTK_WIDGET(window));
  g_assert_nonnull(choice);
  g_assert_cmpuint(gtk_drop_down_get_selected(choice), ==, 0);
  gtk_drop_down_set_selected(choice, 1);
  g_assert_cmpstr(app.settings.language, ==, "en");
  session_load_settings(&app);
  g_assert_cmpstr(app.settings.language, ==, "en");
  gtk_drop_down_set_selected(choice, 0);
  g_assert_null(app.settings.language);
  session_load_settings(&app);
  g_assert_null(app.settings.language);
  g_set_str(&app.settings.language, "system");
  session_save_settings(&app);
  session_load_settings(&app);
  g_assert_null(app.settings.language);
  session_save_settings(&app);
  gtk_window_destroy(window);
  run_for(50);
}

/* The Process Monitor's End button on the row of pid (its grid's column 1), or NULL. */
typedef struct {
  GtkWidget *monitor;
  char *pid;
  GtkWidget *end;
} MonitorEnd;

static gboolean monitor_end_found(gconstpointer data)
{
  MonitorEnd *find = (MonitorEnd *)data;

  find->end = NULL;
  for (GtkWidget *grid = find_widget(find->monitor, GTK_TYPE_GRID, NULL, NULL); grid && !find->end;
       grid = gtk_widget_get_next_sibling(grid)) {
    if (!GTK_IS_GRID(grid))
      continue;
    for (GtkWidget *c = gtk_widget_get_first_child(grid); c && !find->end; c = gtk_widget_get_next_sibling(c)) {
      int column, row;
      gtk_grid_query_child(GTK_GRID(grid), c, &column, &row, NULL, NULL);
      if (column == 1 && GTK_IS_LABEL(c) && strcmp(gtk_label_get_text(GTK_LABEL(c)), find->pid) == 0)
        find->end = gtk_grid_get_child_at(GTK_GRID(grid), 7, row);
    }
  }
  if (!GTK_IS_BUTTON(find->end))
    find->end = NULL;
  return find->end != NULL;
}

/* The pids in the Process Monitor's grids (column 1), for a failure's message; static, overwritten. */
static const char *monitor_pids(GtkWidget *monitor)
{
  static char text[512];
  GString *pids = g_string_new(NULL);

  for (GtkWidget *grid = find_widget(monitor, GTK_TYPE_GRID, NULL, NULL); grid;
       grid = gtk_widget_get_next_sibling(grid))
    for (GtkWidget *c = GTK_IS_GRID(grid) ? gtk_widget_get_first_child(grid) : NULL; c;
         c = gtk_widget_get_next_sibling(c)) {
      int column, row;
      gtk_grid_query_child(GTK_GRID(grid), c, &column, &row, NULL, NULL);
      if (column == 1 && GTK_IS_LABEL(c))
        g_string_append_printf(pids, "%s ", gtk_label_get_text(GTK_LABEL(c)));
    }
  g_strlcpy(text, pids->len ? pids->str : "(none)", sizeof text);
  g_string_free(pids, TRUE);
  return text;
}

/* Whether a label under root says text. */
static gboolean says(GtkWidget *root, const char *text)
{
  if (GTK_IS_LABEL(root) && g_strcmp0(gtk_label_get_text(GTK_LABEL(root)), text) == 0)
    return TRUE;
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child))
    if (says(child, text))
      return TRUE;
  return FALSE;
}

static int command_named(const char *name)
{
  for (int i = 0; i < command_count(); i++)
    if (strcmp(command_name(i), name) == 0)
      return i;
  g_assert_not_reached();
}

/* Settings > Keyboard Shortcuts: a key given to one command leaves the one that had it, goes into
 * keybindings.ini and shows on the page; the defaults come back and the file goes. */
static void test_user_shortcuts(void)
{
  int line = command_named("Toggle Line Comment"), block = command_named("Toggle Block Comment");
  char *path = g_build_filename(g_get_user_config_dir(), "t-code", "keybindings.ini", NULL), *text = NULL;
  GtkWindow *settings;
  GtkWidget *page;

  g_assert_cmpstr(command_shortcut(block), ==, "Alt+C");
  g_assert_false(command_shortcut_changed(block));
  g_assert_cmpstr(command_shortcut(command_named("Show Hover")), ==, "Alt+K");
  g_assert_cmpint(command_set_shortcut(&app, line, GDK_KEY_C, GDK_ALT_MASK), ==, block);
  g_assert_cmpstr(command_shortcut(line), ==, "Alt+C");
  g_assert_null(command_shortcut(block));
  g_assert_true(command_shortcut_changed(block));
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "Toggle Line Comment=<Alt>c"));
  g_assert_nonnull(strstr(text, "Toggle Block Comment="));
  g_free(text);

  show_settings(&app);
  run_for(50);
  settings = settings_window();
  gtk_stack_set_visible_child_name(settings_stack(settings), "keys");
  page = gtk_stack_get_child_by_name(settings_stack(settings), "keys");
  g_assert_nonnull(page);
  g_assert_cmpint(count_of(page, GTK_TYPE_SEARCH_ENTRY), ==, 1);
  g_assert_true(says(page, "Toggle Block Comment"));
  g_assert_true(says(page, "Alt+C"));
  gtk_stack_set_visible_child_name(settings_stack(settings), "general"); /* as it was, for the other tests */
  gtk_window_destroy(settings);
  run_for(50);

  command_set_shortcut(&app, block, GDK_KEY_k, GDK_CONTROL_MASK | GDK_SHIFT_MASK); /* Delete Line's */
  g_assert_null(command_shortcut(command_named("Delete Line")));
  command_reset_shortcut(&app, command_named("Delete Line"));
  command_reset_shortcut(&app, block);
  command_reset_shortcut(&app, line);
  g_assert_cmpstr(command_shortcut(block), ==, "Alt+C");
  g_assert_cmpstr(command_shortcut(line), ==, "Ctrl+/");
  g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
  g_free(path);
}

static gboolean keys_are(gconstpointer keys)
{
  return g_strcmp0(command_shortcut(command_named("Show Hover")), keys) == 0;
}

/* keybindings.ini edited by hand: its keys apply when it is saved, a file with a typo changes nothing, a change
 * in Settings keeps the user's comments, and without the file the defaults are back. */
static void test_keybindings_file(void)
{
  char *path = keybindings_file(), *text = NULL;
  int hover = command_named("Show Hover"), line = command_named("Toggle Line Comment");

  open_keybindings_file(&app);
  run_for(50);
  assert_tabs("keybindings.ini");
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_true(g_str_has_prefix(text, "# Your keyboard shortcuts"));
  g_assert_true(g_str_has_suffix(text, "\n[keybindings]\n"));
  g_free(text);
  close_everything();

  g_assert_true(g_file_set_contents(path, "[keybindings]\n# mine\nShow Hover=<Control>F1\n", -1, NULL));
  run_until(keys_are, "Ctrl+F1");
  g_assert_cmpstr(command_shortcut(hover), ==, "Ctrl+F1");
  press_shortcut("<Control>F1"); /* asserts that the window has it */

  g_assert_true(g_file_set_contents(path, "[keybindings\nShow Hover=F8\n", -1, NULL));
  char *problem = commands_reload_keys(&app);
  g_assert_nonnull(problem);
  g_free(problem);
  g_assert_cmpstr(command_shortcut(hover), ==, "Ctrl+F1");
  g_assert_true(g_file_set_contents(path, "[keybindings]\nShow Hover=nokey\nNo Such=F8\n", -1, NULL));
  problem = commands_reload_keys(&app);
  g_assert_cmpstr(problem, ==, "\"nokey\" for \"Show Hover\" is not a key");
  g_free(problem);
  g_assert_cmpstr(command_shortcut(hover), ==, "Alt+K");

  g_assert_true(g_file_set_contents(path, "[keybindings]\n# mine\nShow Hover=<Control>F1\n", -1, NULL));
  g_assert_null(commands_reload_keys(&app));
  command_set_shortcut(&app, line, GDK_KEY_F8, 0);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "# mine\nShow Hover=<Control>F1"));
  g_assert_nonnull(strstr(text, "Toggle Line Comment=F8"));
  g_free(text);

  g_assert_cmpint(g_remove(path), ==, 0);
  run_until(keys_are, "Alt+K");
  g_assert_cmpstr(command_shortcut(hover), ==, "Alt+K");
  g_assert_cmpstr(command_shortcut(line), ==, "Ctrl+/");
  g_free(path);
}

static GtkWindow *window_titled(const char *title)
{
  GtkWindow *found = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(gtk_window_get_toplevels()); i++) {
    GtkWindow *window = g_list_model_get_item(gtk_window_get_toplevels(), i);
    if (g_strcmp0(gtk_window_get_title(window), title) == 0)
      found = window;
    g_object_unref(window);
  }
  return found;
}

/* The target of the menu item labeled label in model or its submenus and sections, or NULL. */
static char *menu_target(GMenuModel *model, const char *label)
{
  char *target = NULL;

  for (int i = 0; model && i < g_menu_model_get_n_items(model) && !target; i++) {
    char *text = NULL;
    if (g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_LABEL, "s", &text) && !g_strcmp0(text, label))
      g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_TARGET, "s", &target);
    g_free(text);
    static const char *const links[] = { G_MENU_LINK_SUBMENU, G_MENU_LINK_SECTION };
    for (guint l = 0; !target && l < G_N_ELEMENTS(links); l++) {
      GMenuModel *inner = g_menu_model_get_item_link(model, i, links[l]);
      target = menu_target(inner, label);
      g_clear_object(&inner);
    }
  }
  return target;
}

/* "Plugins: Manage Plugins" (also Plugins → Manage Plugins… in the menu bar): the plugins on the left
 * (Word Count among them, installed in the user's folder), the first one's details on the right; its switch turns it off (its command leaves the palette) and on; a
 * reload keeps the window going; a second call brings the same window back. */
static void test_plugins_window(void)
{
  Plugin *p = plugin_find(&app, "word-count");
  GtkWindow *plugins;
  GtkWidget *list, *toggle;

  g_assert_nonnull(p);
  GtkWidget *bar = find_widget(GTK_WIDGET(app.window), GTK_TYPE_POPOVER_MENU_BAR, NULL, NULL);
  char *target = menu_target(gtk_popover_menu_bar_get_menu_model(GTK_POPOVER_MENU_BAR(bar)), "Manage Plugins…");
  g_assert_cmpstr(target, ==, "Plugins: Manage Plugins"); /* the menu bar's Plugins menu */
  g_free(target);
  run_command(&app, "Plugins: Manage Plugins");
  run_for(50);
  plugins = window_titled("Plugins");
  g_assert_nonnull(plugins);
  list = find_widget(GTK_WIDGET(plugins), GTK_TYPE_LIST_BOX, NULL, NULL);
  g_assert_cmpint(count_of(list, GTK_TYPE_LIST_BOX_ROW), ==, (int)app.plugins->len);
  for (guint i = 0; i < app.plugins->len; i++)
    if (g_ptr_array_index(app.plugins, i) == p)
      gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), (int)i));
  run_for(20);
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count"));
  g_assert_true(says(GTK_WIDGET(plugins), "tapi_1"));
  g_assert_true(says(GTK_WIDGET(plugins), "your plugins folder"));
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count: Count Words in the Selection or Tab"));
  g_assert_true(says(GTK_WIDGET(plugins), "Ctrl+Alt+W")); /* its keys beside it */

  toggle = find_widget(gtk_window_get_child(plugins), GTK_TYPE_SWITCH, NULL, NULL);
  g_assert_true(gtk_switch_get_active(GTK_SWITCH(toggle)));
  gtk_switch_set_active(GTK_SWITCH(toggle), FALSE);
  g_assert_false(p->enabled);
  g_assert_true(says(GTK_WIDGET(plugins), "off"));
  gtk_switch_set_active(GTK_SWITCH(toggle), TRUE);
  g_assert_true(p->enabled);

  run_command(&app, "Plugins: Reload Installed Plugins"); /* the old Plugin pointers go */
  run_for(700);                                           /* the window looks again */
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count"));
  run_command(&app, "Plugins: Manage Plugins");
  run_for(20);
  g_assert_true(window_titled("Plugins") == plugins);
  gtk_window_destroy(plugins);
  run_for(50);
  g_assert_null(window_titled("Plugins"));
}

/* The windows in Turkish: each opens and has its texts in it (a format string taken wrong would warn or crash). */
static void test_turkish_windows(void)
{
  char *path = put(app.project.root, "sablon.c", "int main(void) { return 0; }\n", 0644);

  if (!g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) {
    g_test_skip("msgfmt is not installed");
    g_free(path);
    return;
  }
  open_file(&app, path);
  run_for(100);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  g_assert_nonnull(tab);
  i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");

  show_plugins_window_at(&app, "word-count", FALSE);
  run_for(50);
  GtkWindow *shown = window_titled("Eklentiler");
  g_assert_nonnull(shown);
  g_assert_true(says(GTK_WIDGET(shown), "GETİRDİKLERİ"));
  g_assert_true(says(GTK_WIDGET(shown), "eklenti klasörünüz"));
  gtk_window_destroy(shown);

  show_processes(&app);
  run_for(100);
  g_assert_nonnull(shown = window_titled("Süreç İzleyici"));
  g_assert_true(says(GTK_WIDGET(shown), "Sahibine göre"));
  g_assert_true(says(GTK_WIDGET(shown), "Süreçler"));
  gtk_window_destroy(shown);

  show_save_template(&app, tab);
  run_for(50);
  g_assert_nonnull(shown = window_titled("Şablon Olarak Kaydet"));
  g_assert_true(says(GTK_WIDGET(shown), "sablon.c dosyasını şablon olarak kaydet"));
  gtk_window_destroy(shown);

  show_lsp_install(&app, "pylsp");
  run_for(50);
  g_assert_nonnull(shown = window_titled("pylsp Kurulumu"));
  g_assert_true(says(GTK_WIDGET(shown), "Python dil sunucusu (pylsp) kurulu değil"));
  gtk_window_destroy(shown);

  show_keybinds(&app);
  run_for(50);
  g_assert_nonnull(shown = window_titled("Klavye Kısayolları"));
  g_assert_true(says(GTK_WIDGET(shown), "Sekmeye geç"));
  g_assert_true(says(GTK_WIDGET(shown), "Tıklama"));
  g_assert_true(says(GTK_WIDGET(shown), "Ctrl+J")); /* a command's keys stay */
  gtk_window_destroy(shown);

  char *summary = project_summary(&app);
  g_assert_null(strstr(summary, "Nothing"));
  g_free(summary);
  i18n_load_file(NULL);
  remove_tab(tab);
  run_for(50);
  g_unlink(path);
  g_free(path);
}

/* The Plugins panel (left dock, its own icon, "View: Toggle Plugins"): a row per plugin with its
 * switch; the switch turns Word Count off and on, a click on its row opens the Plugins window on it. */
static void test_plugins_panel(void)
{
  Plugin *p = plugin_find(&app, "word-count");
  GtkWidget *panel, *list, *row = NULL, *toggle;
  GtkWindow *plugins;

  g_assert_nonnull(p);
  g_assert_true(panel_dock(&app, "plugins") == side_first_dock(&app, 0));
  g_assert_cmpstr(panel_icon("plugins"), ==, "tcode-plugins-symbolic");
  run_command(&app, "View: Toggle Plugins");
  run_for(50);
  g_assert_true(panel_shown(&app, "plugins"));
  panel = gtk_stack_get_child_by_name(panel_stack(&app, "plugins"), "plugins");
  list = find_widget(panel, GTK_TYPE_LIST_BOX, NULL, NULL);
  g_assert_cmpint(count_of(list, GTK_TYPE_LIST_BOX_ROW), ==, (int)app.plugins->len);
  for (GtkWidget *r = gtk_widget_get_first_child(list); r; r = gtk_widget_get_next_sibling(r))
    if (!g_strcmp0(g_object_get_data(G_OBJECT(r), "plugin-id"), "word-count"))
      row = r;
  g_assert_nonnull(row);
  g_assert_true(says(row, "Word Count"));

  toggle = find_widget(row, GTK_TYPE_SWITCH, NULL, NULL);
  g_assert_true(gtk_switch_get_active(GTK_SWITCH(toggle)));
  gtk_switch_set_active(GTK_SWITCH(toggle), FALSE);
  g_assert_false(p->enabled);
  run_for(50); /* the rows are built again */
  row = NULL;
  for (GtkWidget *r = gtk_widget_get_first_child(list); r; r = gtk_widget_get_next_sibling(r))
    if (!g_strcmp0(g_object_get_data(G_OBJECT(r), "plugin-id"), "word-count"))
      row = r;
  toggle = find_widget(row, GTK_TYPE_SWITCH, NULL, NULL);
  g_assert_false(gtk_switch_get_active(GTK_SWITCH(toggle)));
  gtk_switch_set_active(GTK_SWITCH(toggle), TRUE);
  g_assert_true(p->enabled);
  run_for(50);

  g_signal_emit_by_name(list, "row-activated", gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0));
  run_for(50);
  plugins = window_titled("Plugins");
  g_assert_nonnull(plugins);
  g_assert_true(says(GTK_WIDGET(plugins), ((Plugin *)g_ptr_array_index(app.plugins, 0))->name));
  for (guint i = 0; i < app.plugins->len; i++) /* a second click, on Word Count: the same window shows it */
    if (g_ptr_array_index(app.plugins, i) == p)
      g_signal_emit_by_name(list, "row-activated", gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), (int)i));
  run_for(50);
  g_assert_true(window_titled("Plugins") == plugins);
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count: Count Words in the Selection or Tab"));
  gtk_window_destroy(plugins);
  run_command(&app, "View: Toggle Plugins");
  run_for(50);
}

/* The first-run question about the plugin called name, or NULL. */
static GtkWindow *question_of(const char *name)
{
  char *title = g_strdup_printf("Last heads-up before %s runs", name);
  GtkWindow *found = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(gtk_window_get_toplevels()); i++) {
    GtkWindow *window = g_list_model_get_item(gtk_window_get_toplevels(), i);
    if (gtk_widget_get_visible(GTK_WIDGET(window)) && says(GTK_WIDGET(window), title))
      found = window;
    g_object_unref(window);
  }
  g_free(title);
  return found;
}

static gboolean window_open(gconstpointer title)
{
  return window_titled(title) != NULL;
}

/* Settings, Keyboard Shortcuts and the Process Monitor carry "tcode-dialog": an edge that shows on
 * black themes too. */
static void test_dialog_edge(void)
{
  static const char *const dialogs[][2] = { { "Settings…", "Settings" },
                                            { "Keyboard Shortcuts", "Keyboard Shortcuts" },
                                            { "Help: Process Monitor", "Process Monitor" } };

  for (size_t i = 0; i < G_N_ELEMENTS(dialogs); i++) {
    run_command(&app, dialogs[i][0]);
    run_until(window_open, dialogs[i][1]); /* a slow run (ASan) may need longer than a fixed wait */
    GtkWindow *window = window_titled(dialogs[i][1]);
    g_assert_nonnull(window);
    g_assert_true(gtk_widget_has_css_class(GTK_WIDGET(window), "tcode-dialog"));
    gtk_window_destroy(window);
    run_for(20);
  }
}

/* The first run's question goes over the main window when the Plugins window, still open, is behind it
 * (over that one it went unseen and the command seemed dead), and over the Plugins window when the main
 * window is not in front (under it, the question blocked the main window unseen); asked again
 * meanwhile, the status bar says the question is open instead of nothing. */
static void test_plugins_run_question(void)
{
  Plugin quiet = { .id = "quiet", .name = "Quiet", .provider = "" };
  GtkWindow *plugins, *question = NULL;
  GtkWidget *not_now;

  run_command(&app, "Plugins: Manage Plugins");
  run_for(50);
  plugins = window_titled("Plugins");
  g_assert_nonnull(plugins);
  gtk_window_present(app.window);
  for (int i = 0; i < 40 && !gtk_window_is_active(app.window); i++)
    run_for(50);
  if (!gtk_window_is_active(app.window)) { /* Windows: a program not in front may not bring a window there */
    gtk_window_destroy(plugins);
    run_for(50);
    g_test_skip("the system did not make the main window active");
    return;
  }
  plugins_confirm_run(&app, &quiet, "go");
  run_for(50);
  question = question_of("Quiet");
  g_assert_nonnull(question);
  g_assert_true(gtk_window_get_transient_for(question) == app.window);

  plugins_confirm_run(&app, &quiet, "go"); /* while it is open */
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Quiet waits for your answer: its question is open");

  not_now = gtk_widget_get_ancestor(label_under(GTK_WIDGET(question), "Not Now"), GTK_TYPE_BUTTON);
  g_assert_nonnull(not_now);
  gtk_widget_activate(not_now);
  for (int i = 0; i < 40 && question_of("Quiet"); i++)
    run_for(50);
  g_assert_null(question_of("Quiet"));
  status_say(&app, "");
  plugins_confirm_run(&app, &quiet, "go"); /* answered: it asks again */
  run_for(50);
  question = question_of("Quiet");
  g_assert_nonnull(question);
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "");
  gtk_widget_activate(gtk_widget_get_ancestor(label_under(GTK_WIDGET(question), "Not Now"), GTK_TYPE_BUTTON));
  for (int i = 0; i < 40 && question_of("Quiet"); i++)
    run_for(50);

  /* neither the main window nor the Plugins window active (the question that turned the plugin on has
   * just closed): over the Plugins window, which stays above the main window */
  GtkWidget *other = gtk_window_new();
  gtk_window_present(GTK_WINDOW(other));
  for (int i = 0; i < 40 && gtk_window_is_active(app.window); i++)
    run_for(50);
  g_assert_false(gtk_window_is_active(app.window));
  plugins_confirm_run(&app, &quiet, "go");
  run_for(50);
  question = question_of("Quiet");
  g_assert_nonnull(question);
  g_assert_true(gtk_window_get_transient_for(question) == plugins);
  gtk_widget_activate(gtk_widget_get_ancestor(label_under(GTK_WIDGET(question), "Not Now"), GTK_TYPE_BUTTON));
  run_for(50);
  gtk_window_destroy(GTK_WINDOW(other));
  gtk_window_destroy(plugins);
  run_for(50);
}

/* A file URI before a path: Windows' paths start with the drive (file:///C:/...). */
#ifdef G_OS_WIN32
#define FILE_URI "file:///"
#else
#define FILE_URI "file://"
#endif

/* Browse: the registry's index ($TCODE_REGISTRY, a file here, signed with the test key) lists its plugins with their review
 * badges; Install on a reviewed one downloads its pinned archive (file:// here), checks it and puts it
 * in the user's plugins folder, switched on, with its record; the button then says Installed. */
static void test_plugins_browse(void)
{
  char *work = g_dir_make_tmp("t-code-registry-XXXXXX", NULL),
       *plugin = g_build_filename(work, "b-c0ffee", "tidy", NULL);
  char *repo = g_build_filename(work, "repo", NULL), *tree, *index, *json, *archive, *signature;
  const char *commit = "c0ffee0000000000000000000000000000000000";
  GtkWindow *plugins;
  GtkWidget *stack, *install;
  Plugin *p;

  g_free(write_at(plugin, "plugin.json", "{\"api\": \"tapi_1\", \"name\": \"Tidy\", \"id\": \"tidy\"}", -1, 0644));
  tree = registry_tree_hash(plugin, NULL);
  g_mkdir_with_parents(repo, 0755);
  archive = g_strdup_printf("%s/%s.tar.gz", repo, commit);
#ifdef G_OS_WIN32 /* Windows' own bsdtar, as registry.c takes: MSYS2's reads "C:" as a host */
  char *tar_exe = g_build_filename(g_getenv("SystemRoot"), "System32", "tar.exe", NULL);
#else
  char *tar_exe = g_strdup("tar");
#endif
  const char *tar[] = { tar_exe, "-czf", archive, "-C", work, "b-c0ffee", NULL };
  g_assert_true(g_spawn_sync(NULL, (char **)tar, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(tar_exe);
  json = g_strdup_printf(
      "{\"plugins\": [{\"id\": \"tidy\", \"name\": \"Tidy\", \"provider\": \"Tidy Team\", \"api\": \"tapi_1\", "
      "\"repository\": \"" FILE_URI "%s\", \"commit\": \"%s\", \"path\": \"tidy\", "
      "\"tree-sha256\": \"%s\", \"reviewed\": true, \"categories\": [\"text\"], \"versions\": ["
      "{\"commit\": \"%s\", \"tree-sha256\": \"%s\", \"version\": \"1.0\", \"api\": \"tapi_1\", \"reviewed\": true},"
      "{\"commit\": \"beef000000000000000000000000000000000000\", \"tree-sha256\": \"%s\", \"version\": \"2.0\","
      " \"api\": \"tapi_1_99\"}]},"
      " {\"id\": \"wild\", \"name\": \"Wild\", \"api\": \"tapi_1\", \"repository\": \"" FILE_URI "%s\","
      " \"commit\": \"%s\", \"tree-sha256\": \"%s\"},"
      " {\"id\": \"future\", \"name\": \"Future\", \"api\": \"tapi_9\", \"repository\": \"" FILE_URI "%s\","
      " \"commit\": \"%s\", \"tree-sha256\": \"%s\"}]}",
      repo, commit, tree, commit, tree, tree, repo, commit, tree, repo, commit, tree);
  index = write_at(work, "index.json", json, -1, 0644);
  signature = test_sign(json, strlen(json));
  g_free(write_at(work, "index.json.sig", signature, -1, 0644));
  g_free(signature);
  g_setenv("TCODE_REGISTRY", index, TRUE);
  g_setenv("TCODE_REGISTRY_KEY", TEST_REGISTRY_KEY, TRUE);

  run_command(&app, "Plugins: Manage Plugins");
  run_for(50);
  plugins = window_titled("Plugins");
  stack = find_widget(GTK_WIDGET(plugins), GTK_TYPE_STACK, NULL, NULL);
  gtk_stack_set_visible_child_name(GTK_STACK(stack), "browse");
  run_for(100);
  g_assert_true(says(GTK_WIDGET(plugins), "Reviewed by a maintainer"));
  g_assert_true(says(GTK_WIDGET(plugins), "Not reviewed yet: checks passed, no human has read it"));
  g_assert_true(says(GTK_WIDGET(plugins), "Needs a newer t-code")); /* tapi_9 */
  g_assert_true(says(GTK_WIDGET(plugins), "by Tidy Team · text"));  /* who publishes it, beside the version */

  /* the first row's button: Tidy's */
  install = find_widget(gtk_stack_get_child_by_name(GTK_STACK(stack), "browse"), GTK_TYPE_BUTTON, NULL, NULL);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(install)), ==, "Install");
  gtk_widget_activate(install);
  for (int i = 0; i < 100 && !plugin_find(&app, "tidy"); i++)
    run_for(50);
  p = plugin_find(&app, "tidy");
  g_assert_nonnull(p);
  g_assert_true(p->enabled); /* reviewed: on at once */
  g_assert_nonnull(p->record);
  g_assert_cmpstr(p->record->commit, ==, commit);
  g_assert_true(p->record->reviewed);
  run_for(100);
  g_assert_true(says(GTK_WIDGET(plugins), "Installed"));
  /* its newest commit asks for a plugin API this t-code does not speak: no Update to it, a note */
  g_assert_true(says(GTK_WIDGET(plugins), "Version 2.0 needs a newer t-code (plugin API tapi_1_99)"));
  g_assert_false(says(GTK_WIDGET(plugins), "Update"));

  /* the registry changed meanwhile: Reload fetches its index again */
  g_free(write_at(work, "index.json", "{\"plugins\": []}", -1, 0644));
  signature = test_sign("{\"plugins\": []}", strlen("{\"plugins\": []}"));
  g_free(write_at(work, "index.json.sig", signature, -1, 0644));
  g_free(signature);
  GtkWidget *reload = find_widget(gtk_window_get_titlebar(plugins), GTK_TYPE_BUTTON, NULL, NULL);
  g_signal_emit_by_name(reload, "clicked"); /* Reload (activate would click it 250 ms later) */
  run_for(200);
  g_assert_true(says(GTK_WIDGET(plugins), "The registry is empty for now. Be the first to publish one!"));

  p = plugin_find(&app, "tidy"); /* Reload loaded the plugins again */
  g_assert_true(plugin_uninstall(&app, p, NULL));
  gtk_window_destroy(plugins);
  run_for(50);
  g_unsetenv("TCODE_REGISTRY");
  g_unsetenv("TCODE_REGISTRY_KEY");
  const char *rm[] = { "rm", "-rf", work, NULL };
  g_spawn_sync(NULL, (char **)rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(index);
  g_free(json);
  g_free(archive);
  g_free(tree);
  g_free(repo);
  g_free(plugin);
  g_free(work);
}

/* Whether tab's text is data (a string). */
static gboolean text_is(gconstpointer data)
{
  const char *const *pair = data;
  Tab *tab = find_tab(&app, TAB_EDITOR, pair[0]);
  GtkTextIter start, end;
  char *text;
  gboolean same;

  if (!tab)
    return FALSE;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  same = strcmp(text, pair[1]) == 0;
  g_free(text);
  return same;
}

/* Whether the editor of path shows a diagnostic whose message holds data[1]. */
static gboolean shows_diagnostic(gconstpointer data)
{
  const char *const *pair = data;
  Tab *tab = find_tab(&app, TAB_EDITOR, pair[0]);
  GPtrArray *list = tab ? diagnostics_of(tab) : NULL;

  for (guint i = 0; list && i < list->len; i++)
    if (strstr(diagnostic_message(g_ptr_array_index(list, i)), pair[1]))
      return TRUE;
  return FALSE;
}

static void write_program(const char *dir, const char *name, const char *text)
{
  char *path = write_at(dir, name, text, -1, 0755);

  add_cmd(path);
  g_free(path);
}

/* plugins/builtin against this window, through the real socket: Text Tools edits the buffer (the
 * whole of it without a selection, the selection with one); ShellCheck, started with the project,
 * turns a fake shellcheck's findings on an opened script into diagnostics; MATLAB runs a .m file in
 * a fake MATLAB's terminal tab and turns its error into a diagnostic, then closes the session; CMake
 * configures with a fake cmake and shows its error on the opened CMakeLists.txt; Java runs a file
 * with a fake JDK and shows its exception. */
static void test_example_plugins(void)
{
#ifdef G_OS_WIN32
  char *python = win32_find_program("python3");
#else
  char *python = g_find_program_in_path("python3");
#endif
  char *bin = g_dir_make_tmp("t-code-fake-bin-XXXXXX", NULL), *old_path = g_strdup(g_getenv("PATH"));
  char *path_env = g_strconcat(bin, G_SEARCHPATH_SEPARATOR_S, old_path ? old_path : "", NULL),
       *matlab = g_build_filename(bin, "matlab", NULL);
  char *text_file = file("tools.txt"), *script = file("check.sh"), *m_file = file("script1.m");
  char *lists = file("CMakeLists.txt");
  int shells = shell_count(&app);

  if (!python) {
    g_test_skip("no python3");
    g_free(bin);
    g_free(old_path);
    g_free(path_env);
    g_free(matlab);
    g_free(text_file);
    g_free(script);
    g_free(m_file);
    g_unlink(lists);
    g_free(lists);
    return;
  }
  write_program(bin, "cmake",
                "#!/bin/sh\n"
                "echo '-- The C compiler identification is GNU'\n"
                "printf 'CMake Error at CMakeLists.txt:2 (foo_bar):\\n  Unknown CMake command \"foo_bar\".\\n\\n' >&2\n"
                "exit 1\n");
  write_program(bin, "shellcheck",
                "#!/usr/bin/env python3\n"
                "import json\n"
                "print(json.dumps({'comments': [{'line': 2, 'column': 6, 'endLine': 2, 'endColumn': 8, 'level': "
                "'info', 'code': 2086, 'message': 'Double quote to prevent globbing and word splitting.'}]}))\n");
  write_program(
      bin, "matlab",
      "#!/usr/bin/env python3\n"
      "import re, sys\n"
      "def handle(line, message):\n"
      "    m = re.search(r\"diary\\('([^']*)'\\); disp\\('([^']*)'\\).*run\\('([^']*)'\\).*disp\\('([^']*)'\\)\", "
      "line)\n"
      "    if m:\n"
      "        stem = m.group(3)[:-2]\n"
      "        with open(m.group(1), 'w') as f:\n"
      "            f.write(f\"{m.group(2)}\\n{message}\\n\\n\"\n"
      "                    f\"Error in {stem} (line 2)\\ny = x + 1;\\n{m.group(4)}\\n\")\n"
      "if sys.argv[1:2] == ['-batch']:\n"
      "    handle(sys.argv[2], 'Batch: undefined x.')\n"
      "    sys.exit(0)\n"
      "for line in sys.stdin:\n"
      "    if line.strip() == 'exit':\n"
      "        sys.exit(0)\n"
      "    handle(line, \"Undefined function or variable 'x'.\")\n"
      "    print('>> ', end='', flush=True)\n");
  char *octave = g_build_filename(bin, "octave", NULL);
  write_program(
      bin, "octave",
      "#!/usr/bin/env python3\n"
      "import re, sys\n"
      "for line in sys.stdin:\n"
      "    if line.strip() == 'exit':\n"
      "        sys.exit(0)\n"
      "    m = re.search(r\"diary\\('([^']*)'\\); disp\\('([^']*)'\\).*run\\('([^']*)'\\).*disp\\('([^']*)'\\)\", "
      "line)\n"
      "    if m:\n"
      "        folder = re.search(r\"cd\\('([^']*)'\\)\", line).group(1)\n"
      "        with open(m.group(1), 'w') as f:\n"
      "            f.write(f\"{m.group(2)}\\nerror: 'x' undefined near line 2, column 5\\n\"\n"
      "                    f\"    script1 at line 2 column 1 ({folder}/{m.group(3)})\\n\"\n"
      "                    f\"    run at line 93 column 5 (/usr/share/octave/run.m)\\n{m.group(4)}\\n\")\n"
      "    print('>> ', end='', flush=True)\n");
  g_setenv("PATH", path_env, TRUE);
  g_setenv("TCODE_MATLAB", matlab, TRUE);
  g_setenv("TCODE_OCTAVE", octave, TRUE);
  close_everything();
  char *builtin = g_canonicalize_filename("plugins/builtin", NULL); /* the tests run in the source tree */
  plugins_scan_dir(&app, builtin);
  g_free(builtin);
  g_assert_nonnull(plugin_find(&app, "text-tools"));
  g_assert_nonnull(plugin_find(&app, "shellcheck"));
  g_assert_nonnull(plugin_find(&app, "matlab"));
  g_assert_nonnull(plugin_find(&app, "octave"));
  g_assert_nonnull(plugin_find(&app, "cmake"));
  g_assert_nonnull(plugin_find(&app, "java"));

  /* Text Tools */
  g_assert_true(g_file_set_contents(text_file, "b\na\nb\n", -1, NULL));
  open_file(&app, text_file);
  run_until(has_tab, text_file);
  run_until(loaded, find_tab(&app, TAB_EDITOR, text_file));
  plugin_run_command(&app, "text-tools", "unique");
  run_until(text_is, (const char *const[]){ text_file, "b\na\n" });
  Tab *tab = find_tab(&app, TAB_EDITOR, text_file);
  GtkTextIter start, end;
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, 1);
  end = start;
  gtk_text_iter_forward_char(&end);
  gtk_text_buffer_select_range(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  plugin_run_command(&app, "text-tools", "upper");
  run_until(text_is, (const char *const[]){ text_file, "b\nA\n" });
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer)); /* one edit, one undo step */
  g_assert_true(text_is((const char *const[]){ text_file, "b\na\n" }));

  /* Word Count (installed in the user's folder by main, started with the project): the active tab's
   * count at the right of the status bar, unsaved edits included, following the typing; its command
   * says the selection's count. Its program is compiled first, which takes a busy machine many seconds */
  for (int i = 0; i < 600 && !label_under(GTK_WIDGET(app.status.plugins), "2 words, 2 lines"); i++)
    run_for(50);
  g_assert_nonnull(label_under(GTK_WIDGET(app.status.plugins), "2 words, 2 lines"));
  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(tab->buffer), &start);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &start, "c ", -1);
  for (int i = 0; i < 100 && !label_under(GTK_WIDGET(app.status.plugins), "3 words, 2 lines"); i++)
    run_for(50);
  g_assert_nonnull(label_under(GTK_WIDGET(app.status.plugins), "3 words, 2 lines"));
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, 1);
  end = start;
  gtk_text_iter_forward_char(&end);
  gtk_text_buffer_select_range(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  status_say(&app, "");
  plugin_run_command(&app, "word-count", "count");
  for (int i = 0; i < 100 && strcmp(gtk_label_get_text(app.status.build), "Word Count: 1 word, 1 line selected") != 0;
       i++)
    run_for(50);
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Word Count: 1 word, 1 line selected");
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer)); /* the "c " goes */
  g_assert_true(text_is((const char *const[]){ text_file, "b\na\n" }));
  /* Process Monitor (also in the T-Code menu): t-code and Word Count's program under its owner, the
   * terminal's shell too; End stops the plugin the way Stop does (no failure) */
  {
    GtkWidget *bar = find_widget(GTK_WIDGET(app.window), GTK_TYPE_POPOVER_MENU_BAR, NULL, NULL);
    char *target = menu_target(gtk_popover_menu_bar_get_menu_model(GTK_POPOVER_MENU_BAR(bar)), "Process Monitor…");
    g_assert_cmpstr(target, ==, "Help: Process Monitor");
    g_free(target);
    /* the "count" command ran as a program of its own: wait until only the start program is left,
     * or the pid taken may be one that has exited and is not yet waited for */
    int word_count = 0, found = 0;
    for (int i = 0; i < 100 && found != 1; i++) {
      GHashTable *owners = procs_owners_new();
      GHashTableIter iter;
      gpointer key, value;
      found = 0;
      plugins_own_processes(owners);
      g_hash_table_iter_init(&iter, owners);
      while (g_hash_table_iter_next(&iter, &key, &value))
        if (strcmp(((ProcOwner *)value)->label, "Plugin: Word Count") == 0) {
          word_count = GPOINTER_TO_INT(key);
          found++;
        }
      g_hash_table_unref(owners);
      if (found != 1)
        run_for(50);
    }
    g_assert_cmpint(found, ==, 1);
    g_assert_cmpint(word_count, >, 0);

    run_command(&app, "Help: Process Monitor");
    run_for(50);
    GtkWindow *monitor = window_titled("Process Monitor");
    g_assert_nonnull(monitor);
    g_assert_true(says(GTK_WIDGET(monitor), "t-code"));
    g_assert_true(says(GTK_WIDGET(monitor), "Plugin: Word Count"));
    g_assert_true(says(GTK_WIDGET(monitor), "Terminal: Terminal"));
#ifdef G_OS_WIN32 /* Windows' own names for them */
    g_assert_true(says(GTK_WIDGET(monitor), "Private"));
    g_assert_true(says(GTK_WIDGET(monitor), "Working set"));
#else
    g_assert_true(says(GTK_WIDGET(monitor), "Memory (PSS)"));
    g_assert_true(says(GTK_WIDGET(monitor), "RSS"));
#endif
    MonitorEnd find = { GTK_WIDGET(monitor), g_strdup_printf("%d", word_count), NULL };
    /* the rows are rebuilt when a later look finds other processes: wait for Word Count's End button */
    run_until(monitor_end_found, &find);
    GtkWidget *end = find.end;
    if (!GTK_IS_BUTTON(end)) /* what the grid showed instead: for a failure seen only on slow runners */
      g_printerr("Process Monitor: no End button for pid %s; the grid's pids: %s; Word Count: state %d\n", find.pid,
                 monitor_pids(GTK_WIDGET(monitor)), plugin_find(&app, "word-count")->state);
    g_free(find.pid);
    g_assert_true(GTK_IS_BUTTON(end));
    run_command(&app, "Help: Process Monitor"); /* the same window again */
    g_assert_true(window_titled("Process Monitor") == monitor);
    g_signal_emit_by_name(end, "clicked");
    for (int i = 0; i < 100 && plugin_find(&app, "word-count")->state == PLUGIN_RUNNING; i++)
      run_for(50);
    g_assert_cmpint(plugin_find(&app, "word-count")->state, ==, PLUGIN_STOPPED);
    run_for(400); /* looked at again: its row is gone */
    g_assert_false(says(GTK_WIDGET(monitor), "Plugin: Word Count"));
    gtk_window_destroy(monitor);
    run_for(20);
  }

  /* off from here: the socket tests count the subscribers, and a project switch would start it again */
  plugin_set_enabled(&app, plugin_find(&app, "word-count"), FALSE);
  run_for(200);

  /* ShellCheck */
  g_assert_true(g_file_set_contents(script, "#!/bin/sh\necho $1\n", -1, NULL));
  g_assert_true(plugin_start(&app, plugin_find(&app, "shellcheck")));
  run_for(500); /* it connects and subscribes */
  open_file(&app, script);
  run_until(shows_diagnostic, (const char *const[]){ script, "Double quote" });
  plugin_stop(plugin_find(&app, "shellcheck"));

  /* MATLAB */
  g_assert_true(g_file_set_contents(m_file, "x = 1;\ny = x + 1;\n", -1, NULL));
  open_file(&app, m_file);
  run_until(has_tab, m_file);
  run_until(loaded, find_tab(&app, TAB_EDITOR, m_file));
  plugin_run_command(&app, "matlab", "run");
  run_until(shows_diagnostic, (const char *const[]){ m_file, "Undefined function or variable 'x'." });
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "MATLAB");
  /* Restart: the session types exit, ends by itself and a new one opens in its place */
  VteTerminal *session = shell_at(&app, shells);
  g_object_add_weak_pointer(G_OBJECT(session), (gpointer *)&session); /* NULL once its tab is gone */
  plugin_run_command(&app, "matlab", "restart");
  for (int i = 0; i < 100 && (shell_count(&app) != shells + 1 || session); i++)
    run_for(50);
  g_assert_null(session);
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  plugin_run_command(&app, "matlab", "close"); /* exit, typed: the fake MATLAB ends, its tab closes */
  for (int i = 0; i < 100 && shell_count(&app) > shells; i++)
    run_for(50);
  g_assert_cmpint(shell_count(&app), ==, shells);
  /* Run in Batch: matlab -batch in a shell tab, its error a diagnostic again */
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(find_tab(&app, TAB_EDITOR, m_file)->buffer), "x = 2;\ny = x + 1;\n", -1);
  plugin_run_command(&app, "matlab", "batch");
  run_until(shows_diagnostic, (const char *const[]){ m_file, "Batch: undefined x." });
  g_assert_true(shows_diagnostic((const char *const[]){ m_file, "Batch: undefined x." }));
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "MATLAB Batch");
  close_shell_tab(&app, shell_at(&app, shells));
  /* Octave: its own report format (each frame's file), its own tab */
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(find_tab(&app, TAB_EDITOR, m_file)->buffer), "x = 3;\ny = x + 1;\n", -1);
  plugin_run_command(&app, "octave", "run");
  run_until(shows_diagnostic, (const char *const[]){ m_file, "'x' undefined near line 2, column 5" });
  g_assert_true(shows_diagnostic((const char *const[]){ m_file, "'x' undefined near line 2, column 5" }));
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "Octave");
  plugin_run_command(&app, "octave", "close");
  for (int i = 0; i < 100 && shell_count(&app) > shells; i++)
    run_for(50);
  g_assert_cmpint(shell_count(&app), ==, shells);
  /* .m with Objective-C next to it: colored as Objective-C, and Run does not hand it to MATLAB */
  char *objc_dir = g_build_filename(app.project.root, "objc", NULL);
  char *objc_m = write_at(objc_dir, "Widget.m", "", -1, 0), *objc_h = write_at(objc_dir, "Widget.h", "", -1, 0);
  g_assert_cmpstr(gtk_source_language_get_id(editor_language(objc_m, "")), ==, "objc");
  g_assert_cmpstr(gtk_source_language_get_id(editor_language(m_file, "x = 1;\n")), ==, "matlab");
  g_unlink(objc_h);
  g_unlink(objc_m);
  g_rmdir(objc_dir);
  g_free(objc_h);
  g_free(objc_m);
  g_free(objc_dir);

  /* CMake */
  g_assert_true(g_file_set_contents(lists, "project(x)\nfoo_bar()\n", -1, NULL));
  open_file(&app, lists);
  run_until(has_tab, lists);
  run_until(loaded, find_tab(&app, TAB_EDITOR, lists));
  /* colored as CMake: a whole-name glob, matched on the file's name, not its path */
  g_assert_cmpstr(gtk_source_language_get_id(gtk_source_buffer_get_language(find_tab(&app, TAB_EDITOR, lists)->buffer)),
                  ==, "cmake");
  g_assert_cmpstr(gtk_source_language_get_id(editor_language("/some/where/Makefile", NULL)), ==, "makefile");
  plugin_run_command(&app, "cmake", "configure");
  run_until(shows_diagnostic, (const char *const[]){ lists, "Unknown CMake command \"foo_bar\"." });

  /* Java: Run (F5) on a plain folder's file builds it with javac and runs its class in the "Java"
   * tab; the exception's frame in the project becomes a diagnostic */
  write_program(bin, "javac", "#!/bin/sh\nexit 0\n");
  write_program(bin, "java",
                "#!/bin/sh\n"
                "echo 'hello from java'\n"
                "printf 'Exception in thread \"main\" java.lang.ArithmeticException: / by zero\\n"
                "\\tat com.example.App.main(App.java:4)\\n' >&2\n"
                "exit 1\n");
  char *java_dir = g_build_filename(app.project.root, "jsrc", "com", "example", NULL);
  char *java_file = write_at(java_dir, "App.java",
                             "package com.example;\npublic class App {\n  public static void main(String[] a) {\n"
                             "    System.out.println(1 / 0);\n  }\n}\n",
                             -1, 0);
  g_assert_nonnull(plugin_find(&app, "java"));
  PluginCommand *java_run = plugins_run_command_for(&app, java_file);
  g_assert_nonnull(java_run);
  g_assert_cmpstr(java_run->plugin->id, ==, "java");
  open_file(&app, java_file);
  run_until(has_tab, java_file);
  run_until(loaded, find_tab(&app, TAB_EDITOR, java_file));
  shells = shell_count(&app);
  build_project(&app, TRUE);
  run_until(shows_diagnostic, (const char *const[]){ java_file, "ArithmeticException: / by zero" });
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "Java");
  close_shell_tab(&app, shell_at(&app, shells));
  char *java_top = g_build_filename(app.project.root, "jsrc", NULL);
  const char *rm_java[] = { "rm", "-rf", java_top, NULL };
  g_spawn_sync(NULL, (char **)rm_java, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(java_top);
  g_free(java_file);
  g_free(java_dir);

  close_everything();
  g_unlink(lists);
  plugins_reload(&app); /* back to t-code's own */
  g_setenv("PATH", old_path, TRUE);
  g_unsetenv("TCODE_MATLAB");
  g_unsetenv("TCODE_OCTAVE");
  g_free(octave);
  const char *rm[] = { "rm", "-rf", bin, NULL };
  g_spawn_sync(NULL, (char **)rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(python);
  g_free(bin);
  g_free(old_path);
  g_free(path_env);
  g_free(matlab);
  g_free(text_file);
  g_free(script);
  g_free(m_file);
  g_free(lists);
}

#ifdef G_OS_WIN32
/* What a window manager does, and Windows does not for a program that is not in front (the tests run on
 * a desktop of their own, or behind the user's windows): a window that shows takes the focus, and when
 * none of t-code's windows has it, the main window takes it back (as after a dialog closed). */
static GtkWindow *given; /* the window activate() was last called for, while it lives */

static void activate(GtkWindow *active)
{
  GListModel *toplevels = gtk_window_get_toplevels();

  for (guint i = 0; i < g_list_model_get_n_items(toplevels); i++) {
    GtkWindow *window = g_list_model_get_item(toplevels, i);
    if (window != active && gtk_widget_get_realized(GTK_WIDGET(window)) && gtk_window_is_active(window)) {
      HWND other = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
      SendMessageW(other, WM_KILLFOCUS, 0, 0);
      SendMessageW(other, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
    }
    g_object_unref(window);
  }
  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(active)));
  SendMessageW(hwnd, WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 0), 0);
  SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
  g_set_weak_pointer(&given, active);
}

static gboolean on_window_mapped(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n G_GNUC_UNUSED, const GValue *values,
                                 gpointer data G_GNUC_UNUSED)
{
  GObject *widget = g_value_get_object(&values[0]);

  if (GTK_IS_WINDOW(widget) && !gtk_window_is_active(GTK_WINDOW(widget)))
    activate(GTK_WINDOW(widget));
  return TRUE; /* stays */
}

static gboolean refocus(gpointer data G_GNUC_UNUSED)
{
  GListModel *toplevels = gtk_window_get_toplevels();
  static int none; /* turns in a row */
  gboolean any = FALSE;

  if (!app.window || app.closing || !gtk_widget_get_mapped(GTK_WIDGET(app.window)))
    return G_SOURCE_CONTINUE;
  for (guint i = 0; i < g_list_model_get_n_items(toplevels) && !any; i++) {
    GtkWindow *window = g_list_model_get_item(toplevels, i);
    any = gtk_widget_get_mapped(GTK_WIDGET(window)) && gtk_window_is_active(window);
    g_object_unref(window);
  }
  none = any ? 0 : none + 1;
  /* GTK says that a window just activated is active only later, on a busy machine much later: a shown one
   * keeps the focus meanwhile */
  if (none >= (given && given != app.window && gtk_widget_get_mapped(GTK_WIDGET(given)) ? 40 : 1))
    activate(app.window);
  return G_SOURCE_CONTINUE;
}
#endif

static void on_activate(GApplication *gapp, gpointer data G_GNUC_UNUSED)
{
  int *status = g_object_get_data(G_OBJECT(gapp), "status");

  build_window(&app, GTK_APPLICATION(gapp));
  app.settings.check_updates = FALSE; /* the tests must not ask GitHub for new releases */
  run_for(100);
#ifdef G_OS_WIN32
  g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0, on_window_mapped, NULL, NULL);
  g_timeout_add(50, refocus, NULL);
#endif
  *status = g_test_run();
  app.closing = TRUE;
  gtk_window_destroy(app.window);
}

/* Debugging ------------------------------------------------------------------------------------ */

static gboolean stopped_at(gconstpointer line)
{
  return app.debug.stop_path && app.debug.stop_line == GPOINTER_TO_INT(line);
}

/* Waits (gdb takes a moment to start) until the program stopped at line, and checks it did. */
static void wait_stop(int line)
{
  gint64 end = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

  while (!stopped_at(GINT_TO_POINTER(line)) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpint(app.debug.stop_line, ==, line);
}

/* Waits until list() (the Variables or the Watch) holds line ("m = 6*"). */
static void wait_line(char *(*list)(void), const char *line)
{
  gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  char *text = NULL;

  do {
    g_free(text);
    g_main_context_iteration(NULL, FALSE);
    text = list();
  } while (!strstr(text, line) && g_get_monotonic_time() < end);
  if (!strstr(text, line))
    g_error("no \"%s\" in:\n%s", line, text);
  g_free(text);
}

static void wait_variable(const char *line)
{
  wait_line(debug_view_variables_text, line);
}

static void wait_end(void)
{
  gint64 end = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

  while (debug_active(&app) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_false(debug_active(&app));
}

/* A plugin's debugger listening on a TCP port (java-debug's way), played by a thread: it answers each
 * request, stops at the first breakpoint after configurationDone, and names its scope "Local". */
typedef struct {
  GSocketListener *listener;
  char *path; /* the source file the stack names */
} FakeAdapter;

static void fake_adapter_send(GOutputStream *out, const char *json)
{
  char *message = g_strdup_printf("Content-Length: %zu\r\n\r\n%s", strlen(json), json);

  g_output_stream_write_all(out, message, strlen(message), NULL, NULL, NULL);
  g_free(message);
}

static gpointer fake_adapter(gpointer data)
{
  FakeAdapter *fake = data;
  GSocketConnection *connection = g_socket_listener_accept(fake->listener, NULL, NULL, NULL);
  GDataInputStream *in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
  int seq = 100;

  for (;;) {
    gsize length = 0;
    char *line;
    while ((line = g_data_input_stream_read_line(in, NULL, NULL, NULL)) && *g_strstrip(line)) {
      if (g_str_has_prefix(line, "Content-Length:"))
        length = (gsize)g_ascii_strtoull(line + 15, NULL, 10);
      g_free(line);
    }
    if (!line)
      break;
    g_free(line);
    char *text = g_malloc0(length + 1);
    if (!g_input_stream_read_all(G_INPUT_STREAM(in), text, length, NULL, NULL, NULL)) {
      g_free(text);
      break;
    }
    JsonNode *message = json_from_string(text, NULL);
    const char *command = json_string_at(message, "command");
    const char *body = "{}";
    char *owned = NULL;
    if (g_strcmp0(command, "setBreakpoints") == 0)
      body = "{\"breakpoints\":[{\"id\":1,\"verified\":true,\"line\":5}]}";
    else if (g_strcmp0(command, "threads") == 0)
      body = "{\"threads\":[{\"id\":1,\"name\":\"main\"}]}";
    else if (g_strcmp0(command, "stackTrace") == 0) {
      char *quoted = json_quote(fake->path);
      body = owned = g_strdup_printf("{\"stackFrames\":[{\"id\":1,\"name\":\"App.twice(int)\",\"line\":5,\"column\":1,"
                                     "\"source\":{\"name\":\"App.java\",\"path\":%s}}],\"totalFrames\":1}",
                                     quoted);
      g_free(quoted);
    } else if (g_strcmp0(command, "scopes") == 0)
      body = "{\"scopes\":[{\"name\":\"Local\",\"variablesReference\":3,\"expensive\":false}]}";
    else if (g_strcmp0(command, "variables") == 0)
      body = "{\"variables\":[{\"name\":\"n\",\"value\":\"21\",\"type\":\"int\",\"variablesReference\":0}]}";
    char *quoted = json_quote(command ? command : "");
    char *reply = g_strdup_printf("{\"seq\":%d,\"type\":\"response\",\"request_seq\":%" G_GINT64_FORMAT
                                  ",\"command\":%s,\"success\":true,\"body\":%s}",
                                  ++seq, json_int_at(message, "seq", 0), quoted, body);
    fake_adapter_send(out, reply);
    if (g_strcmp0(command, "initialize") == 0)
      fake_adapter_send(out, "{\"seq\":1,\"type\":\"event\",\"event\":\"initialized\"}");
    else if (g_strcmp0(command, "configurationDone") == 0)
      fake_adapter_send(out, "{\"seq\":2,\"type\":\"event\",\"event\":\"stopped\",\"body\":{\"reason\":"
                             "\"breakpoint\",\"threadId\":1}}");
    gboolean done = g_strcmp0(command, "disconnect") == 0 || g_strcmp0(command, "continue") == 0;
    if (g_strcmp0(command, "continue") == 0) /* java-debug's way: "exited" twice */
      for (int i = 0; i < 2; i++)
        fake_adapter_send(out, "{\"seq\":4,\"type\":\"event\",\"event\":\"exited\",\"body\":{\"exitCode\":0}}");
    if (done)
      fake_adapter_send(out, "{\"seq\":3,\"type\":\"event\",\"event\":\"terminated\"}");
    g_free(reply);
    g_free(quoted);
    g_free(owned);
    json_node_unref(message);
    g_free(text);
    if (done)
      break;
  }
  g_object_unref(in);
  g_object_unref(connection);
  return NULL;
}

/* debug-start with a debugger listening on a port: it stops where it says, its "Local" scope's
 * variables show, Stop ends it; again, and Continue runs it to its end, said once. */
static void test_debugging_plugin_adapter(void)
{
  FakeAdapter fake = { g_socket_listener_new(), g_build_filename(app.project.root, "App.java", NULL) };
  GError *error = NULL;
  guint16 port = listen_loopback(fake.listener, &error);

  g_assert_no_error(error);
  g_assert_true(
      g_file_set_contents(fake.path, "class App {\n\n\n\n  int twice(int n) { return n * 2; }\n}\n", -1, NULL));
  GThread *thread = g_thread_new("adapter", fake_adapter, &fake);
  TapiConn c = tapi_connect("hello tapi_1");
  char *request = g_strdup_printf("debug-start {\"name\":\"Fake\",\"adapter-id\":\"java\",\"connect\":\"127.0.0.1:%u\","
                                  "\"arguments\":{\"mainClass\":\"App\"}}",
                                  port);
  tapi_expect(&c, request, "ok");
  g_assert_true(debug_active(&app));
  tapi_expect(&c, request, "error busy a debugging session runs already");
  wait_stop(5);
  g_assert_cmpstr(app.debug.stop_path, ==, fake.path);
  wait_variable("n = 21\n");
  debug_stop(&app);
  wait_end();
  g_thread_join(thread);

  thread = g_thread_new("adapter", fake_adapter, &fake);
  tapi_expect(&c, request, "ok");
  wait_stop(5);
  debug_start_or_continue(&app);
  wait_end();
  g_thread_join(thread);
  /* this run's lines: after its "▶"; the end comes a moment later, and only once */
  gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC, settled = 0;
  char *said = NULL;
  const char *run = NULL, *first = NULL;
  while (g_get_monotonic_time() < until && (!first || g_get_monotonic_time() < settled)) {
    g_main_context_iteration(NULL, FALSE);
    g_free(said);
    said = vte_terminal_get_text_format(app.debug.term, VTE_FORMAT_TEXT);
    run = g_strrstr(said, "▶ Fake");
    if (!first && run && (first = strstr(run, "exited with code 0")))
      settled = g_get_monotonic_time() + G_USEC_PER_SEC / 2; /* a second one would come by then */
    else if (first && run)
      first = strstr(run, "exited with code 0");
  }
  g_assert_nonnull(first);
  g_assert_null(strstr(first + 1, "exited with code 0"));
  g_free(said);
  tapi_close(&c);
  close_everything();
  g_free(request);
  g_unlink(fake.path);
  g_free(fake.path);
  g_socket_listener_close(fake.listener);
  g_object_unref(fake.listener);
}

/* F5's list of a Makefile project's programs: what a build made, not a script or a library. */
static void test_debug_program_list(void)
{
#ifdef G_OS_WIN32
  static const char program[] = "MZ\x90", *const names[] = { "prog.exe", "run.cmd", "lib.dll" };
#else
  static const char program[] = "\x7f"
                                "ELF",
                    *const names[] = { "prog", "run.sh", "lib.so" };
#endif
  char *paths[G_N_ELEMENTS(names)];

  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    paths[i] = g_build_filename(app.project.root, names[i], NULL);
    g_assert_true(g_file_set_contents(paths[i], i == 1 ? "#!/bin/sh\n" : program, -1, NULL));
    g_assert_cmpint(g_chmod(paths[i], 0755), ==, 0);
  }
  debug_select_program(&app);
  run_until(entry_focused, NULL);
  run_for(50);
  GtkListBox *list = GTK_LIST_BOX(find_widget(app.layout.search_bar, GTK_TYPE_LIST_BOX, NULL, NULL));
  g_assert_cmpstr(first_row_label(list), ==, names[0]);
  g_assert_null(gtk_list_box_get_row_at_index(list, 1));
  g_signal_emit_by_name(focused_entry(), "stop-search");
  run_for(50);
  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    g_unlink(paths[i]);
    g_free(paths[i]);
  }
}

/* A program built with -g runs under gdb: it stops at a breakpoint, which the editor shows; it steps
 * over, out, on to a breakpoint put in while it is stopped, and to its end; Stop ends it at once. */
static void test_debugging(void)
{
  static const char source[] = "#include <stdio.h>\n"        /* 1 */
                               "static int twice(int n)\n"   /* 2 */
                               "{\n"                         /* 3 */
                               "  int m = n * 2;\n"          /* 4 */
                               "  return m;\n"               /* 5 */
                               "}\n"                         /* 6 */
                               "int main(void)\n"            /* 7 */
                               "{ int b[3] = { 1, 2, 3 };\n" /* 8 */
                               "  int a = twice(3);\n"       /* 9 */
                               "  printf(\"%d\\n\", a);\n"   /* 10 */
                               "  return 0;\n"               /* 11 */
                               "}\n";                        /* 12 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "prog.c", NULL),
       *exe = g_build_filename(app.project.root, "prog", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 3); /* line 4 */

  debug_launch(&app, exe);
  g_assert_true(debug_active(&app));
  wait_stop(4);
  g_assert_cmpstr(app.debug.stop_path, ==, path);
  wait_variable("n = 3\n");
  wait_variable("m = "); /* its value before the step, garbage */
  char *stack = debug_view_stack_text();
  g_assert_cmpstr(stack, ==, "twice prog.c:4\nmain prog.c:9\n");
  g_free(stack);
  debug_step_over(&app);
  wait_stop(5);
  wait_variable("m = 6*\n"); /* changed since the last pause */
  wait_variable("n = 3\n");  /* not changed */
  debug_step_out(&app);
  wait_stop(9);
  wait_variable("b = {1, 2, 3}\n"); /* an array's value, made from its elements */
  breakpoint_toggle(tab, 9);        /* line 10, while stopped: gdb hears of it */
  debug_start_or_continue(&app);
  wait_stop(10);
  debug_start_or_continue(&app);
  wait_end();
  g_assert_null(app.debug.stop_path);

  debug_launch(&app, exe); /* again, and Stop while it is stopped */
  wait_stop(4);
  debug_stop(&app);
  wait_end();

  breakpoints_remove_all(&app);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

static int debugged_again;

static void debug_again(App *t G_GNUC_UNUSED)
{
  debugged_again++;
}

/* A test's program runs under gdb with its arguments, in the folder given; Restart asks the test's own
 * way of starting again instead of F5's build. */
static void test_debugging_arguments(void)
{
  static const char source[] = "#include <string.h>\n"                                /* 1 */
                               "int main(int argc, char **argv)\n"                    /* 2 */
                               "{\n"                                                  /* 3 */
                               "  int chosen = 0;\n"                                  /* 4 */
                               "  if (argc > 1 && strcmp(argv[1], \"--yes\") == 0)\n" /* 5 */
                               "    chosen = 1;\n"                                    /* 6 */
                               "  return !chosen;\n"                                  /* 7 */
                               "}\n";                                                 /* 8 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "args.c", NULL),
       *exe = g_build_filename(app.project.root, "args", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  const char *args[] = { "--yes", NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 5); /* line 6: only with --yes */

  debugged_again = 0;
  debug_launch_test(&app, exe, args, app.project.root, debug_again);
  g_assert_true(debug_active(&app));
  wait_stop(6);
  debug_restart(&app);
  wait_end();
  g_assert_cmpint(debugged_again, ==, 1);

  breakpoints_remove_all(&app);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

/* A breakpoint on a line without code moves to the line gdb stops at; a condition set while paused
 * stops only when it is true; a watch expression is evaluated at each pause. */
static void test_debugging_conditions(void)
{
  static const char source[] = "#include <stdio.h>\n"            /* 1 */
                               "int main(void)\n"                /* 2 */
                               "{\n"                             /* 3 */
                               "  int total = 0;\n"              /* 4 */
                               "\n"                              /* 5 */
                               "  for (int i = 0; i < 5; i++)\n" /* 6 */
                               "    total += i;\n"               /* 7 */
                               "  printf(\"%d\\n\", total);\n"   /* 8 */
                               "  return 0;\n"                   /* 9 */
                               "}\n";                            /* 10 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "loop.c", NULL),
       *exe = g_build_filename(app.project.root, "loop", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 4); /* line 5: blank */
  debug_view_add_watch(&app, "total * 10");
  char *watch = debug_view_watch_text();
  g_assert_cmpstr(watch, ==, "total * 10 = not available: the program is not paused\n");
  g_free(watch);

  debug_launch(&app, exe);
  wait_stop(6); /* gdb put it on the next line with code, and so does the editor */
  GArray *list = breakpoints_in(&app, path);
  g_assert_cmpint(list->len, ==, 1);
  g_assert_cmpint(g_array_index(list, Breakpoint, 0).line, ==, 6);

  breakpoint_toggle(tab, 5);                  /* off */
  breakpoint_set_condition(tab, 6, "i == 3"); /* line 7, while paused */
  g_assert_true(says(GTK_WIDGET(panel_dock(&app, "run")->stack), "when i == 3"));
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) { /* the row in Turkish */
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    debug_view_breakpoints_changed(&app);
    i18n_load_file(NULL);
    g_assert_true(says(GTK_WIDGET(panel_dock(&app, "run")->stack), "koşul: i == 3"));
  }
  debug_start_or_continue(&app);
  wait_stop(7);
  wait_variable("i = 3\n");
  wait_line(debug_view_watch_text, "total * 10 = 30\n"); /* 0 + 1 + 2 */
  debug_stop(&app);
  wait_end();

  breakpoints_remove_all(&app);
  char *none[] = { NULL };
  debug_view_set_watches(none);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

static gboolean disassembly_ready(gconstpointer data G_GNUC_UNUSED)
{
  Tab *tab = app.debug.disassembly ? find_tab(&app, TAB_EDITOR, app.debug.disassembly) : NULL;

  return tab && !tab->view->loading && app.debug.disassembly_line > 0;
}

/* The line of the Disassembly View's text the arrow is on. */
static char *disassembly_line_text(void)
{
  Tab *tab = find_tab(&app, TAB_EDITOR, app.debug.disassembly);
  GtkTextIter start, end;

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, app.debug.disassembly_line - 1);
  end = start;
  gtk_text_iter_forward_to_line_end(&end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, FALSE);
}

/* The Disassembly View shows the paused function's instructions with its source lines, the arrow on
 * the next one; in front, F10 steps one instruction (the source line stays); the Registers are listed
 * after the variables. */
static void test_disassembly(void)
{
  static const char source[] = "int main(void)\n"   /* 1 */
                               "{\n"                /* 2 */
                               "  int x = 2;\n"     /* 3 */
                               "  x = x * 21;\n"    /* 4 */
                               "  return x - 42;\n" /* 5 */
                               "}\n";               /* 6 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "asm.c", NULL),
       *exe = g_build_filename(app.project.root, "asm", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 3); /* line 4 */
  debug_launch(&app, exe);
  wait_stop(4);
  wait_variable("Registers = ");
  disassembly_open(&app);
  gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (!disassembly_ready(NULL) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_true(disassembly_ready(NULL));
  Tab *view = find_tab(&app, TAB_EDITOR, app.debug.disassembly);
  g_assert_true(view->view->readonly);
  char *text = text_of(view);
  g_assert_nonnull(strstr(text, "x = x * 21;")); /* the source lines between the instructions */
  g_assert_null(strstr(text, "=>"));
  g_free(text);
  char *first = disassembly_line_text();
  g_assert_true(g_str_has_prefix(first, "   0x"));

  select_tab(view); /* in front: F10 is one instruction */
  int before = app.debug.disassembly_line;
  debug_step_over(&app);
  end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (app.debug.disassembly_line <= before && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpint(app.debug.disassembly_line, >, before);
  g_assert_cmpint(app.debug.stop_line, ==, 4); /* x = x * 21 takes more than one instruction */
  char *second = disassembly_line_text();
  g_assert_cmpstr(first, !=, second);
  g_free(second);
  g_free(first);

  debug_stop(&app);
  wait_end();
  g_assert_cmpint(app.debug.disassembly_line, ==, 0);
  breakpoints_remove_all(&app);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

int main(int argc, char **argv)
{
  char *home = g_dir_make_tmp("t-code-window-XXXXXX", NULL);
  char *config = g_build_filename(home, "config", NULL);
  GtkApplication *gapp;
  int status = 0;

  char *cache = g_build_filename(home, "cache", NULL);

  g_setenv("XDG_CONFIG_HOME", config, TRUE); /* not the real session.ini */
  g_setenv("TCODE_TESTING", "1", TRUE);      /* the registry takes file:// repositories */
  g_setenv("XDG_CACHE_HOME", cache, TRUE);   /* nor the real recovery journals */
  g_free(cache);
  start_broadway();
  gtk_test_init(&argc, &argv, NULL);
#ifdef G_OS_WIN32
  win32_job_init();            /* as t-code does: what GLib's spawn helper started stays in reach */
  win32_path_add_unix_tools(); /* and a git with Windows' paths */
  g_unsetenv("SHELL");         /* MSYS2's, which reports no folder: started from Windows, t-code has none */
#endif
  ignore_gtk_noise();
  app.project.root = g_build_filename(home, "project", NULL);
  app.settings.font_scale = 1;
  app.settings.preview_scale = 1.0;
  app.settings.html_preview_scale = 1.0;
  g_mkdir_with_parents(app.project.root, 0755);
  char *session = g_build_filename(config, "t-code", "session.ini", NULL), *dir = g_path_get_dirname(session);
  g_mkdir_with_parents(dir, 0700);
  g_assert_true(g_file_set_contents(session, "[settings]\nminimap=false\n", -1, NULL)); /* before 0.3 */
  g_free(dir);
  g_free(session);
  /* Word Count in the user's plugins folder, as Browse installs it (plugins/builtin is not loaded) */
  char *user_plugins = g_build_filename(config, "t-code", "plugins", NULL);
  const char *copy[] = { "cp", "-r", "plugins/builtin/word-count", user_plugins, NULL };
  g_mkdir_with_parents(user_plugins, 0700);
  g_assert_true(g_spawn_sync(NULL, (char **)copy, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(user_plugins);
  session_load_settings(&app);
  app.settings.autosave = FALSE; /* edits stay unsaved for the test to see */

  g_test_add_func("/window/first-run-layout", test_first_run_layout);
  g_test_add_func("/window/font-fallback", test_font_fallback);
  g_test_add_func("/window/fuzzy-long", test_fuzzy_long);
  g_test_add_func("/window/save-keeps-format", test_save_keeps_format);
  g_test_add_func("/window/save-binary-refused", test_save_binary_refused);
  g_test_add_func("/window/recovery-bar-keeps-journal", test_recovery_bar_keeps_journal);
  g_test_add_func("/window/settings-moved", test_settings_moved);
  g_test_add_func("/window/commit-message-kept", test_commit_message_kept);
  g_test_add_func("/window/settings-edited", test_settings_edited);
  g_test_add_func("/window/settings-typo", test_settings_typo);
  g_test_add_func("/window/minimal-mode", test_minimal_mode);
  g_test_add_func("/window/tab-keys", test_tab_keys);
  g_test_add_func("/window/key-hints", test_key_hints);
  g_test_add_func("/window/completion-closed", test_completion_closed);
  g_test_add_func("/window/open-user-files", test_open_user_files);
  g_test_add_func("/window/settings-pages", test_settings_pages);
  g_test_add_func("/window/settings-clangd-presets", test_settings_clangd_presets);
  g_test_add_func("/window/problem-window", test_problem_window);
  g_test_add_func("/window/interface-font", test_interface_font);
  g_test_add_func("/window/language-setting", test_language_setting);
  g_test_add_func("/window/user-shortcuts", test_user_shortcuts);
  g_test_add_func("/window/keybindings-file", test_keybindings_file);
  g_test_add_func("/window/plugins-window", test_plugins_window);
  g_test_add_func("/window/turkish-windows", test_turkish_windows);
  g_test_add_func("/window/plugins-panel", test_plugins_panel);
  g_test_add_func("/window/plugins-run-question", test_plugins_run_question);
  g_test_add_func("/window/plugins-browse", test_plugins_browse);
  g_test_add_func("/window/example-plugins", test_example_plugins);
  g_test_add_func("/window/panel-menu", test_panel_buttons);
  g_test_add_func("/window/interface-off", test_interface_off);
  g_test_add_func("/window/search-bar", test_search_bar);
  g_test_add_func("/window/panel-resize", test_panel_resize);
  g_test_add_func("/window/own-icons", test_own_icons);
  g_test_add_func("/window/preview-alert-icons", test_preview_alert_icons);
  g_test_add_func("/window/dock-tree", test_dock_tree);
  g_test_add_func("/window/panel-drop", test_panel_drop);
  g_test_add_func("/window/terminal-tabs", test_terminal_tabs);
#ifdef G_OS_WIN32
  g_test_add_func("/window/terminal-powershell-folder", test_terminal_powershell_folder);
#endif
  g_test_add_func("/window/terminal-panes", test_terminal_panes);
  g_test_add_func("/window/terminal-tab-top", test_terminal_tab_top);
  g_test_add_func("/window/terminal-text-scale", test_terminal_text_scale);
  g_test_add_func("/window/thin-layout", test_thin_layout);
  g_test_add_func("/window/temporary-tabs", test_temporary);
  g_test_add_func("/window/temporary-per-group", test_temporary_per_group);
  g_test_add_func("/window/opens-at-left-edge", test_opens_at_left_edge);
  g_test_add_func("/window/comparison-one-tab", test_comparison_one_tab);
  g_test_add_func("/window/comparison-excerpts", test_comparison_excerpts);
  g_test_add_func("/window/comparison-first-tab", test_comparison_first_tab);
  g_test_add_func("/window/comparison-first-tab-long", test_comparison_first_tab_long);
  g_test_add_func("/window/comparison-temporary", test_comparison_temporary);
  g_test_add_func("/window/trust-bar", test_trust_bar);
  g_test_add_func("/window/shell-control-chars", test_shell_control_chars);
  g_test_add_func("/window/preview-web-images", test_preview_web_images);
  g_test_add_func("/window/socket-and-links-private", test_socket_and_links_private);
  g_test_add_func("/window/hg-comparison", test_hg_comparison);
  g_test_add_func("/window/comparison-first-change", test_comparison_first_change);
  g_test_add_func("/window/comparisons-in-a-row", test_comparisons_in_a_row);
  g_test_add_func("/window/save-conflict", test_save_conflict);
  g_test_add_func("/window/large-file", test_large_file);
  g_test_add_func("/window/recovery-journal", test_recovery_journal);
  g_test_add_func("/window/file-moved", test_file_moved);
  g_test_add_func("/window/close-saves", test_close_saves);
  g_test_add_func("/window/running-asks", test_running_asks);
  g_test_add_func("/window/file-deleted", test_file_deleted);
  g_test_add_func("/window/file-moved-outside", test_file_moved_outside);
#ifdef G_OS_UNIX
  g_test_add_func("/window/file-symlink", test_file_symlink);
#endif
  g_test_add_func("/window/session-survives", test_session_survives);
  g_test_add_func("/window/session-window-size", test_session_window_size);
  g_test_add_func("/window/socket-requests", test_socket_requests);
  g_test_add_func("/window/socket-while-closing", test_socket_while_closing);
  g_test_add_func("/window/socket-tapi", test_socket_tapi);
  g_test_add_func("/window/frames", test_frames);
  g_test_add_func("/window/socket-tapi-editing", test_socket_tapi_editing);
  g_test_add_func("/window/socket-tapi-loading", test_socket_tapi_loading);
  g_test_add_func("/window/picker-scrolls", test_picker_scrolls);
  g_test_add_func("/window/socket-tapi-pick", test_socket_tapi_pick);
  g_test_add_func("/window/socket-tapi-diagnostics", test_socket_tapi_diagnostics);
  g_test_add_func("/window/socket-tapi-terminals", test_socket_tapi_terminals);
  g_test_add_func("/window/terminal-keeps-focus", test_terminal_keeps_focus);
  g_test_add_func("/window/socket-tapi-views", test_socket_tapi_views);
  g_test_add_func("/window/socket-tapi-view-chat", test_socket_tapi_view_chat);
  g_test_add_func("/window/socket-tapi-view-chat-scroll", test_socket_tapi_view_chat_scroll);
  g_test_add_func("/window/socket-tapi-view-selects", test_socket_tapi_view_selects);
  g_test_add_func("/window/socket-tapi-view-attach", test_socket_tapi_view_attach);
  g_test_add_func("/window/socket-tapi-view-scroll", test_socket_tapi_view_scroll);
  g_test_add_func("/window/end-programs", test_end_programs);
  g_test_add_func("/window/socket-events", test_socket_events);
  g_test_add_func("/window/socket-stalled-subscriber", test_socket_stalled_subscriber);
  g_test_add_func("/window/update-check-now", test_update_check_now);
  g_test_add_func("/window/status-say", test_status_say);
  g_test_add_func("/window/memory-dump", test_memory_dump);
  g_test_add_func("/window/no-lsp", test_no_lsp);
  g_test_add_func("/window/status-problems-click", test_status_problems_click);
  g_test_add_func("/window/lsp-installed-while-open", test_lsp_installed_while_open);
  g_test_add_func("/window/outline", test_outline);
  g_test_add_func("/window/project-switch-clears-state", test_project_switch_clears_state);
  g_test_add_func("/window/second-window", test_second_window);
  g_test_add_func("/window/tab-strip", test_tab_strip);
  g_test_add_func("/window/group-tree", test_group_tree);
  g_test_add_func("/window/group-focus", test_group_focus);
  g_test_add_func("/window/drop-markers", test_drop_markers);
  g_test_add_func("/window/drop-split", test_drop_split);
  g_test_add_func("/window/open-tabs", test_open_tabs);
  g_test_add_func("/window/context-menus", test_context_menus);
  g_test_add_func("/window/switch-source-header", test_switch_source_header);
  g_test_add_func("/window/theme-preview", test_theme_preview);
  g_test_add_func("/window/plugin-themes", test_plugin_themes);
  g_test_add_func("/window/theme-current-line", test_theme_current_line);
  g_test_add_func("/window/theme-insane-dark", test_theme_insane_dark);
  g_test_add_func("/window/theme-extreme-family", test_theme_extreme_family);
  g_test_add_func("/window/panel-fades", test_panel_fades);
  g_test_add_func("/window/theme-terminal-background", test_theme_terminal_background);
  g_test_add_func("/window/selection-opacity", test_selection_opacity);
  g_test_add_func("/window/dialog-edge", test_dialog_edge);
  g_test_add_func("/window/theme-renamed", test_theme_renamed);
  g_test_add_func("/window/preview-look", test_preview_look);
  g_test_add_func("/window/preview-math", test_preview_math);
  g_test_add_func("/window/preview-github", test_preview_github);
  g_test_add_func("/window/preview-table-lines", test_preview_table_lines);
  g_test_add_func("/window/preview-table-widths", test_preview_table_widths);
  g_test_add_func("/window/preview-again", test_preview_again);
  g_test_add_func("/window/preview-big", test_preview_big);
  g_test_add_func("/window/preview-long-paragraph", test_preview_long_paragraph);
  g_test_add_func("/window/preview-html-scope", test_preview_html_scope);
  g_test_add_func("/window/preview-lists", test_preview_lists);
  g_test_add_func("/window/preview-svg-text", test_preview_svg_text);
  g_test_add_func("/window/preview-close-key", test_preview_close_key);
  g_test_add_func("/window/files-only", test_files_only);
  g_test_add_func("/window/recent-last-closed", test_recent_last_closed);
  g_test_add_func("/window/preview-one-tab", test_preview_one_tab);
  g_test_add_func("/window/no-lsp-gone-while-opening", test_no_lsp_gone_while_opening);
#ifdef HAVE_WEBKIT
  g_test_add_func("/window/preview-html", test_preview_html);
  g_test_add_func("/window/socket-tapi-web-views", test_socket_tapi_web_views);
#endif
  g_test_add_func("/window/open-images", test_open_images);
  g_test_add_func("/window/run-scripts", test_run_scripts);
  g_test_add_func("/window/run-tests", test_run_tests);
  g_test_add_func("/window/run-projects", test_run_projects);
  g_test_add_func("/window/debug-program-list", test_debug_program_list);
  g_test_add_func("/window/debugging", test_debugging);
  g_test_add_func("/window/debugging-plugin-adapter", test_debugging_plugin_adapter);
  g_test_add_func("/window/debugging-arguments", test_debugging_arguments);
  g_test_add_func("/window/debugging-conditions", test_debugging_conditions);
  g_test_add_func("/window/disassembly", test_disassembly);

  gapp = gtk_application_new("io.github.suacayipkisi.tcode.test", G_APPLICATION_NON_UNIQUE);
  g_object_set_data(G_OBJECT(gapp), "status", &status);
  g_signal_connect(gapp, "activate", G_CALLBACK(on_activate), NULL);
  g_application_run(G_APPLICATION(gapp), 1, argv);
  g_object_unref(gapp);
  stop_broadway();
  stop_socket(&app);
  remove_temp_dir(&app);
  files_delete(home, NULL);
  g_free(config);
  g_free(home);
  return status;
}
