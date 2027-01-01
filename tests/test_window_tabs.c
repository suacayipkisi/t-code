#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: tabs: temporary ones (a click in the Files panel), editor groups, the second window, Open Tabs, the
 * right-click menus, comparisons in one tab
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

static void open_temporary(const char *name)
{
  char *path = file(name);

  open_file_temporary(&app, path);
  g_free(path);
  wait_loaded();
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
  run_until(compare_done, NULL); /* the second round's: the first one's tabs were there already */
  g_assert_true(compare_done(NULL));
  close_everything();
  for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
    g_free(paths[i]);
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

/* Whether widget holds no right-click menu any more (it went once it closed and its item ran). */
static gboolean menu_shown(gconstpointer widget)
{
  for (GtkWidget *child = gtk_widget_get_first_child((GtkWidget *)widget); child;
       child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER_MENU(child) && gtk_widget_get_visible(child))
      return TRUE;
  return FALSE;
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

static gboolean split_laid_out(gconstpointer paned)
{
  return gtk_widget_get_width(GTK_WIDGET(paned)) > 0 && gtk_paned_get_position(GTK_PANED(paned)) > 0;
}

/* A new split stays where it is when one side asks for more room (a tab's close button shows under the
 * pointer): the other side's text jumped to the side and back. */
static void test_split_stays(void)
{
  open_kept("st1.txt");
  open_kept("st2.txt");
  GtkNotebook *left = window_first_group(&app, 0);
  move_tab(named_tab("st2.txt"), split_group(left, SPLIT_RIGHT));
  GtkPaned *split = split_parent(tab_group_widget(left));
  assert_soon(split_laid_out, split);
  int position = gtk_paned_get_position(split), max = 0;
  g_object_get(split, "max-position", &max, NULL);
  g_assert_cmpint(ABS(position - max / 2), <=, 1);

  gtk_widget_set_size_request(tab_group_widget(left), position - 20, -1);
  gtk_test_widget_wait_for_draw(GTK_WIDGET(split));
  g_assert_cmpint(gtk_paned_get_position(split), ==, position);
  gtk_widget_set_size_request(tab_group_widget(left), -1, -1);
  close_everything();
}

static void add_tests(void)
{
  g_test_add_func("/window/temporary-tabs", test_temporary);
  g_test_add_func("/window/temporary-per-group", test_temporary_per_group);
  g_test_add_func("/window/opens-at-left-edge", test_opens_at_left_edge);
  g_test_add_func("/window/comparison-one-tab", test_comparison_one_tab);
  g_test_add_func("/window/comparison-excerpts", test_comparison_excerpts);
  g_test_add_func("/window/comparison-first-tab", test_comparison_first_tab);
  g_test_add_func("/window/comparison-first-tab-long", test_comparison_first_tab_long);
  g_test_add_func("/window/comparison-temporary", test_comparison_temporary);
  g_test_add_func("/window/hg-comparison", test_hg_comparison);
  g_test_add_func("/window/comparison-first-change", test_comparison_first_change);
  g_test_add_func("/window/comparisons-in-a-row", test_comparisons_in_a_row);
  g_test_add_func("/window/second-window", test_second_window);
  g_test_add_func("/window/tab-strip", test_tab_strip);
  g_test_add_func("/window/group-tree", test_group_tree);
  g_test_add_func("/window/group-focus", test_group_focus);
  g_test_add_func("/window/open-tabs", test_open_tabs);
  g_test_add_func("/window/split-stays", test_split_stays);
  g_test_add_func("/window/context-menus", test_context_menus);
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
