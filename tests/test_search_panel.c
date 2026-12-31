/* Tests for the Search panel (src/search/search.c) as the user drives it: typing, the options, results
 * grouped by file, folding, opening a result, the result limit and switching projects. Needs a
 * display; skipped without one. */
#define _DEFAULT_SOURCE
#include "search/search.h"
#include "application/i18n.h"
#include "util.h"
#include "widgets.h"

#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

/* What the panel opened last (open_file_at stands in for editor.c). */
static struct {
  char *path;
  int line, column;
} opened;

void open_file_at(App *t G_GNUC_UNUSED, const char *path, int line, int column)
{
  g_set_str(&opened.path, path);
  opened.line = line;
  opened.column = column;
}

/* clang-format off */
void open_file(App *t G_GNUC_UNUSED, const char *path G_GNUC_UNUSED) {}
void open_to_side(App *t G_GNUC_UNUSED, const char *path G_GNUC_UNUSED) {}
void show_sidebar_page(App *t G_GNUC_UNUSED, const char *page G_GNUC_UNUSED) {}
void files_reveal(App *t G_GNUC_UNUSED, const char *path G_GNUC_UNUSED) {}
/* clang-format on */

static Tab *open_tab; /* the one file "open in an editor", or NULL */

Tab *find_tab(App *t G_GNUC_UNUSED, TabKind kind G_GNUC_UNUSED, const char *path)
{
  return open_tab && g_strcmp0(open_tab->path, path) == 0 ? open_tab : NULL;
}

static char *said; /* status_say's last message */

void status_say(App *t G_GNUC_UNUSED, const char *message)
{
  g_set_str(&said, message);
}

static App app;
static GtkWidget *panel;
static char *tmp, *other;

static GtkEditable *entry(void)
{
  return GTK_EDITABLE(find_widget(panel, GTK_TYPE_ENTRY, NULL, NULL));
}

static GtkListView *list(void)
{
  return GTK_LIST_VIEW(find_widget(panel, GTK_TYPE_LIST_VIEW, NULL, NULL));
}

static const char *summary(void)
{
  return gtk_label_get_text(GTK_LABEL(find_widget(panel, GTK_TYPE_LABEL, NULL, "summary")));
}

static GtkToggleButton *option(const char *tooltip)
{
  return GTK_TOGGLE_BUTTON(find_widget(panel, GTK_TYPE_TOGGLE_BUTTON, tooltip, NULL));
}

/* Runs the main loop until the search asked for (also by typing) has ended, or 10s pass. */
static void wait_for_results(void)
{
  gint64 until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

  while (search_busy() && g_get_monotonic_time() < until)
    g_main_context_iteration(NULL, FALSE);
  g_assert_false(search_busy());
}

/* Types the text and presses Enter. */
static void search_for(const char *text)
{
  gtk_editable_set_text(entry(), text);
  g_signal_emit_by_name(entry(), "activate");
  wait_for_results();
}

static int rows(gboolean headings, gboolean visible_only)
{
  return search_count_rows(headings, visible_only);
}

/* The row widget under root that shows item, or NULL. */
static GtkWidget *widget_showing(GtkWidget *root, gpointer item)
{
  if (g_object_get_data(G_OBJECT(root), "search-row") == item)
    return root;
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
    GtkWidget *found = widget_showing(child, item);
    if (found)
      return found;
  }
  return NULL;
}

/* What row index shows on screen: its visible labels' text, joined by spaces (empty ones left out);
 * NULL past the last row. */
static char *text_of(int index)
{
  GListModel *model = G_LIST_MODEL(gtk_list_view_get_model(list()));
  gpointer item = g_list_model_get_item(model, (guint)index);
  GtkWidget *wrap;
  GString *out = g_string_new(NULL);

  if (!item) {
    g_string_free(out, TRUE);
    return NULL;
  }
  run_for(50); /* the list binds its rows at the next layout */
  wrap = widget_showing(GTK_WIDGET(list()), item);
  g_assert_nonnull(wrap);
  for (GtkWidget *part = gtk_widget_get_first_child(wrap); part; part = gtk_widget_get_next_sibling(part)) {
    if (!gtk_widget_get_visible(part))
      continue;
    GtkWidget *labels[8];
    int n = 0;
    if (GTK_IS_LABEL(part))
      labels[n++] = part;
    for (GtkWidget *c = gtk_widget_get_first_child(part); c && n < 8; c = gtk_widget_get_next_sibling(c))
      if (GTK_IS_LABEL(c))
        labels[n++] = c;
    for (int i = 0; i < n; i++) {
      const char *text = gtk_label_get_text(GTK_LABEL(labels[i]));
      if (*text)
        g_string_append_printf(out, "%s%s", out->len ? " " : "", text);
    }
  }
  g_object_unref(item);
  return g_string_free(out, FALSE);
}

static void activate_row(int index)
{
  g_signal_emit_by_name(list(), "activate", (guint)index);
}

static void reset_options(void)
{
  gtk_toggle_button_set_active(option("Match Case"), FALSE);
  gtk_toggle_button_set_active(option("Match Whole Word"), FALSE);
  gtk_toggle_button_set_active(option("Use Regular Expression"), FALSE);
}

static void test_results(void)
{
  char *text;

  reset_options();
  search_for("foo");
  g_assert_cmpstr(summary(), ==, "4 results in 2 files");
  g_assert_cmpint(rows(TRUE, FALSE), ==, 2);
  g_assert_cmpint(rows(FALSE, FALSE), ==, 4);

  /* Sorted by path: a.c first, with its folder empty and one result. */
  text = text_of(0);
  g_assert_cmpstr(text, ==, "▾ a.c 1");
  g_free(text);
  text = text_of(1);
  g_assert_cmpstr(text, ==, "return foo();");
  g_free(text);
  text = text_of(2);
  g_assert_cmpstr(text, ==, "▾ b.h sub 3");
  g_free(text);
}

/* The same with grep (ripgrep missing): grep lists files in folder order, the panel still sorts them. */
static void test_results_grep(void)
{
  char *grep = g_find_program_in_path("grep");

  if (!grep) {
    g_test_skip("no grep");
    return;
  }
  char *bin = g_build_filename(tmp, ".bin", NULL);
  char *link = g_build_filename(bin, "grep", NULL);
  char *path = g_strdup(g_getenv("PATH"));

  g_mkdir_with_parents(bin, 0755);
#ifdef G_OS_WIN32 /* no symlink without a right users seldom have: grep's own folder, which has no rg */
  char *grep_dir = g_path_get_dirname(grep);
  g_setenv("PATH", grep_dir, TRUE);
  g_free(grep_dir);
#else
  g_assert_cmpint(symlink(grep, link), ==, 0);
  g_setenv("PATH", bin, TRUE);
#endif
  test_results();
  g_setenv("PATH", path, TRUE);
  g_unlink(link);
  g_rmdir(bin);
  g_free(path);
  g_free(link);
  g_free(bin);
  g_free(grep);
}

static void test_open(void)
{
  char *expected = g_build_filename(tmp, "a.c", NULL);

  reset_options();
  search_for("foo");
  activate_row(1);
  g_assert_cmpstr(opened.path, ==, expected);
  g_assert_cmpint(opened.line, ==, 3);
  g_assert_cmpint(opened.column, ==, 12);

  /* sub/b.h "Foo foo FOO": the third match. */
  activate_row(5);
  g_assert_true(g_str_has_suffix(opened.path, "/sub/b.h"));
  g_assert_cmpint(opened.line, ==, 1);
  g_assert_cmpint(opened.column, ==, 9);
  g_free(expected);
}

static void test_fold(void)
{
  reset_options();
  search_for("foo");
  char *text = text_of(2);
  g_assert_cmpstr(text, ==, "▾ b.h sub 3");
  g_free(text);
  activate_row(2); /* sub/b.h */
  g_assert_cmpint(rows(FALSE, TRUE), ==, 1);
  text = text_of(2); /* the same row put back: its chevron follows */
  g_assert_cmpstr(text, ==, "▸ b.h sub 3");
  g_free(text);
  activate_row(2);
  g_assert_cmpint(rows(FALSE, TRUE), ==, 4);

  /* Collapse All folds both files, pressed again unfolds them. */
  GtkWidget *fold = find_widget(panel, GTK_TYPE_BUTTON, "Collapse / Expand All", NULL);
  g_signal_emit_by_name(fold, "clicked");
  g_assert_cmpint(rows(FALSE, TRUE), ==, 0);
  text = text_of(0);
  g_assert_cmpstr(text, ==, "▸ a.c 1");
  g_free(text);
  g_signal_emit_by_name(fold, "clicked");
  g_assert_cmpint(rows(FALSE, TRUE), ==, 4);
}

static void test_options(void)
{
  reset_options();
  gtk_toggle_button_set_active(option("Match Case"), TRUE);
  search_for("foo");
  g_assert_cmpstr(summary(), ==, "2 results in 2 files");

  reset_options();
  gtk_toggle_button_set_active(option("Match Whole Word"), TRUE);
  search_for("fo");
  g_assert_cmpstr(summary(), ==, "No results found.");

  reset_options();
  gtk_toggle_button_set_active(option("Use Regular Expression"), TRUE);
  search_for("F[o]+ f");
  g_assert_cmpstr(summary(), ==, "1 result in 1 file");

  search_for("foo(");
  g_assert_cmpstr(summary(), ==, "Invalid regular expression");
  g_assert_cmpint(rows(TRUE, FALSE), ==, 0);
}

static void test_include_exclude(void)
{
  GtkWidget *details = find_widget(panel, GTK_TYPE_TOGGLE_BUTTON, "Toggle Search Details", NULL);
  GtkWidget *include, *exclude;

  reset_options();
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(details), TRUE);
  /* The include and exclude entries follow the row of ⇄ and ⋯. */
  GtkWidget *box = gtk_widget_get_next_sibling(gtk_widget_get_parent(details));
  include = find_widget(box, GTK_TYPE_ENTRY, NULL, NULL);
  exclude = find_widget(gtk_widget_get_last_child(box), GTK_TYPE_ENTRY, NULL, NULL);
  g_assert_true(include != exclude);

  gtk_editable_set_text(GTK_EDITABLE(include), "*.h");
  search_for("foo");
  g_assert_cmpstr(summary(), ==, "3 results in 1 file");
  gtk_editable_set_text(GTK_EDITABLE(include), "");
  gtk_editable_set_text(GTK_EDITABLE(exclude), "sub");
  wait_for_results();
  g_assert_cmpstr(summary(), ==, "1 result in 1 file");
  gtk_editable_set_text(GTK_EDITABLE(exclude), "");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(details), FALSE);
}

static void test_clear(void)
{
  reset_options();
  search_for("foo");
  g_signal_emit_by_name(find_widget(panel, GTK_TYPE_BUTTON, "Clear Search Results", NULL), "clicked");
  g_assert_cmpstr(gtk_editable_get_text(entry()), ==, "");
  g_assert_cmpstr(summary(), ==, "");
  g_assert_null(text_of(0));
}

static void test_limit(void)
{
  reset_options();
  gtk_editable_set_text(entry(), "many");
  g_signal_emit_by_name(entry(), "activate");

  gint64 until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  /* a short sleep only when nothing was waiting: rg's results come in many reads, and a sleep after
   * each of them took more than 10 s for 2000 results on a busy Windows machine */
  while (!strstr(summary(), "search stopped there") && g_get_monotonic_time() < until)
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  g_assert_cmpstr(summary(), ==, "2000 results in 1 file (search stopped there)");
  g_assert_cmpint(rows(FALSE, FALSE), ==, 2000);
}

static void test_project_switch(void)
{
  reset_options();
  search_for("foo");
  g_assert_cmpstr(summary(), ==, "4 results in 2 files");
  app.project.root = other;
  search_reset();
  wait_for_results();
  g_assert_cmpstr(summary(), ==, "1 result in 1 file");
  app.project.root = tmp;
  search_reset();
  wait_for_results();
}

/* A search started while another runs replaces it: only the last one's results stay. */
static void test_replace_running(void)
{
  reset_options();
  gtk_editable_set_text(entry(), "many");
  g_signal_emit_by_name(entry(), "activate");
  search_for("foo");
  g_assert_cmpstr(summary(), ==, "4 results in 2 files");
  g_assert_cmpint(rows(FALSE, FALSE), ==, 4);
}

/* The entry with this placeholder under root. */
static GtkEditable *entry_with(GtkWidget *root, const char *placeholder)
{
  if (GTK_IS_ENTRY(root) && g_strcmp0(gtk_entry_get_placeholder_text(GTK_ENTRY(root)), placeholder) == 0)
    return GTK_EDITABLE(root);
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
    GtkEditable *found = entry_with(child, placeholder);
    if (found)
      return found;
  }
  return NULL;
}

/* ⇄: the results show each match struck out with its replacement after it; Replace All writes the
 * files (keeping their permissions), says how many, and the search runs again. */
static void test_replace_all(void)
{
  char *path = g_build_filename(tmp, "r", "rep.sh", NULL), *text, *row;
  gint64 until;
  GStatBuf info;

  reset_options();
  gtk_toggle_button_set_active(option("Use Regular Expression"), TRUE);
  search_for("ze(ta)");
  g_assert_cmpstr(summary(), ==, "2 results in 1 file");
  gtk_toggle_button_set_active(option("Toggle Replace"), TRUE);
  row = text_of(1); /* shown before the replacement is: its widget stays bound when the preview comes */
  g_assert_null(strstr(row, "<ta>"));
  g_free(row);
  gtk_editable_set_text(entry_with(panel, "Replace"), "<$1>");
  row = text_of(1);
  g_assert_nonnull(strstr(row, "zeta<ta>")); /* the match, struck out, then what replaces it */
  g_free(row);

  search_replace_run();
  until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (g_get_monotonic_time() < until && g_strcmp0(said, "Replaced 2 occurrences in 1 file") != 0)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpstr(said, ==, "Replaced 2 occurrences in 1 file");
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "echo <ta> beta <ta>\n");
  g_assert_cmpint(g_stat(path, &info), ==, 0);
#ifndef G_OS_WIN32                       /* no executable bit there */
  g_assert_true(info.st_mode & S_IXUSR); /* still executable */
#endif
  wait_for_results();
  g_assert_cmpstr(summary(), ==, "No results found.");
  gtk_toggle_button_set_active(option("Toggle Replace"), FALSE);
  g_free(text);
  g_free(path);
}

/* A Replace All whose file list comes after the project changed writes nothing: not in the new project's
 * files of the same name, nor in the old ones. */
static void test_replace_after_switch(void)
{
  char *mine = g_build_filename(tmp, "same.txt", NULL), *theirs = g_build_filename(other, "same.txt", NULL), *text;

  g_assert_true(g_file_set_contents(mine, "omega\n", -1, NULL));
  g_assert_true(g_file_set_contents(theirs, "omega\n", -1, NULL));
  reset_options();
  search_for("omega");
  gtk_toggle_button_set_active(option("Toggle Replace"), TRUE);
  gtk_editable_set_text(entry_with(panel, "Replace"), "OMEGA");
  search_replace_run();
  app.project.root = other; /* before rg's list comes back */
  search_reset();
  run_for(1000);
  g_assert_true(g_file_get_contents(theirs, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "omega\n");
  g_free(text);
  g_assert_true(g_file_get_contents(mine, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "omega\n");
  g_free(text);
  app.project.root = tmp;
  search_reset();
  wait_for_results();
  gtk_toggle_button_set_active(option("Toggle Replace"), FALSE);
  g_unlink(mine);
  g_unlink(theirs);
  g_free(theirs);
  g_free(mine);
}

static void write_file(const char *dir, const char *rel, const char *contents)
{
  g_free(write_at(dir, rel, contents, -1, 0));
}

/* A file open in an editor is replaced in there (left unsaved), not on disk: each replacement at its
 * place, characters of several bytes before them too. */
static void test_replace_in_editor(void)
{
  char *path = write_at(tmp, "u/uni.txt", "omega\n", -1, 0), *text;
  Tab tab = { .kind = TAB_EDITOR, .path = path };
  GtkTextIter start, end;
  gint64 until;

  tab.buffer = gtk_source_buffer_new(NULL);
  tab.source = GTK_SOURCE_VIEW(g_object_ref_sink(gtk_source_view_new_with_buffer(tab.buffer)));
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab.buffer), "\xc4\x9f\xc4\x9f omega x \xf0\x9f\x98\x80 omega!\n", -1);
  open_tab = &tab;
  reset_options();
  search_for("omega");
  gtk_toggle_button_set_active(option("Toggle Replace"), TRUE);
  gtk_editable_set_text(entry_with(panel, "Replace"), "\xce\xa9");
  g_clear_pointer(&said, g_free); /* the last test said the same */
  search_replace_run();
  until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (g_get_monotonic_time() < until && g_strcmp0(said, "Replaced 2 occurrences in 1 file") != 0)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpstr(said, ==, "Replaced 2 occurrences in 1 file");
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab.buffer), &start, &end);
  text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab.buffer), &start, &end, TRUE);
  g_assert_cmpstr(text, ==, "\xc4\x9f\xc4\x9f \xce\xa9 x \xf0\x9f\x98\x80 \xce\xa9!\n");
  g_free(text);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "omega\n"); /* the file itself: untouched */
  g_free(text);
  gtk_toggle_button_set_active(option("Toggle Replace"), FALSE);
  open_tab = NULL;
  g_unlink(path);
  g_object_unref(tab.source);
  g_object_unref(tab.buffer);
  g_free(path);
}

/* In Turkish the files come before the results (%2$s %1$s). */
static void test_turkish(void)
{
  const char *mo = "build/locale/tr/LC_MESSAGES/t-code.mo";

  if (!g_file_test(mo, G_FILE_TEST_EXISTS)) {
    g_test_skip("built without translations (no msgfmt)");
    return;
  }
  i18n_load_file(mo);
  reset_options();
  search_for("foo");
  char *text = g_strdup(summary());
  search_for("nothing has this");
  char *none = g_strdup(summary());
  i18n_load_file(NULL);
  g_assert_cmpstr(text, ==, "2 dosyada 4 sonuç");
  g_assert_cmpstr(none, ==, "Sonuç bulunamadı.");
  g_free(text);
  g_free(none);
}

int main(int argc, char **argv)
{
  GString *many = g_string_new(NULL);
  GtkWidget *window;
  int status;

  g_test_init(&argc, &argv, NULL);
  ignore_gtk_noise();
  if (!gtk_init_check()) {
    g_test_skip("no display");
    return g_test_run();
  }
  tmp = g_dir_make_tmp("t-code-panel-XXXXXX", NULL);
  other = g_dir_make_tmp("t-code-panel-XXXXXX", NULL);
  write_file(tmp, "a.c", "int main(void)\n{\n    return foo();\n}\n");
  write_file(tmp, "sub/b.h", "Foo foo FOO\n");
  for (int i = 0; i < 2500; i++)
    g_string_append(many, "many\n");
  write_file(tmp, "z/many.txt", many->str);
  write_file(other, "x.c", "foo\n");
  write_file(tmp, "r/rep.sh", "echo zeta beta zeta\n");
  char *script = g_build_filename(tmp, "r", "rep.sh", NULL);
  g_chmod(script, 0755);
  g_free(script);
  g_string_free(many, TRUE);

  app.project.root = tmp;
  panel = search_panel(&app);
  window = gtk_window_new();
  gtk_window_set_child(GTK_WINDOW(window), panel);
  gtk_window_present(GTK_WINDOW(window));

  g_test_add_func("/search-panel/results", test_results);
  g_test_add_func("/search-panel/turkish", test_turkish);
  g_test_add_func("/search-panel/results-grep", test_results_grep);
  g_test_add_func("/search-panel/open", test_open);
  g_test_add_func("/search-panel/fold", test_fold);
  g_test_add_func("/search-panel/options", test_options);
  g_test_add_func("/search-panel/include-exclude", test_include_exclude);
  g_test_add_func("/search-panel/clear", test_clear);
  g_test_add_func("/search-panel/limit", test_limit);
  g_test_add_func("/search-panel/project-switch", test_project_switch);
  g_test_add_func("/search-panel/replace-running", test_replace_running);
  g_test_add_func("/search-panel/replace-all", test_replace_all);
  g_test_add_func("/search-panel/replace-after-switch", test_replace_after_switch);
  g_test_add_func("/search-panel/replace-in-editor", test_replace_in_editor);
  status = g_test_run();

  gtk_window_destroy(GTK_WINDOW(window));
  char *rm[] = { "rm", "-rf", tmp, other, NULL };
  g_spawn_sync(NULL, rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(tmp);
  g_free(other);
  return status;
}
