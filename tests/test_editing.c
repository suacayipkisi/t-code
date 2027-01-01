/*
 * Tests for the editor's editing commands and typing help (src/editor/editing.c) and its find bar
 * (src/editor/findbar.c), on a real GtkSourceView. The editor page's files are included to reach
 * their static functions: keys are fed to the typing help the way the view's key controller would.
 */
#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */

#include "editor_page.h"
#include "broadway.h"
#include "util.h"
#include "widgets.h"

#include <glib/gstdio.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>

static App app;

/* An editor tab (not in a window) holding text as C, the cursor at the start. */
static Tab *new_tab(const char *text)
{
  Tab *tab = g_new0(Tab, 1);
  GtkTextIter start;

  tab->app = &app;
  tab->kind = TAB_EDITOR;
  tab->path = g_strdup("/test/a.c");
  tab->page = g_object_ref_sink(editor_page());
  editor_view_init(tab, FALSE);
  gtk_source_buffer_set_language(
      tab->buffer, gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), "c"));
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer), text, -1);
  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(tab->buffer), &start);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &start);
  return tab;
}

static void free_tab(Tab *tab)
{
  editor_view_free(tab->view);
  g_object_unref(tab->page);
  g_free(tab->path);
  g_free(tab);
}

/* The whole text; the caller frees it. */
static char *text_of(Tab *tab)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
}

static void assert_text(Tab *tab, const char *expected)
{
  char *text = text_of(tab);

  g_assert_cmpstr(text, ==, expected);
  g_free(text);
}

static void select_lines(Tab *tab, int line, int column, int to_line, int to_column)
{
  GtkTextIter a, b;

  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &a, line, column);
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &b, to_line, to_column);
  gtk_text_buffer_select_range(GTK_TEXT_BUFFER(tab->buffer), &b, &a);
}

static void cursor_at(Tab *tab, int line, int column)
{
  select_lines(tab, line, column, line, column);
}

static void assert_cursor(Tab *tab, int line, int column)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter iter;

  gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
  g_assert_cmpint(gtk_text_iter_get_line(&iter), ==, line);
  g_assert_cmpint(gtk_text_iter_get_line_offset(&iter), ==, column);
}

/* A key as typed: the typing help first, then (unless it took the key) what the view would do. */
static void type_key(Tab *tab, guint key)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);

  if (on_typing_key(NULL, key, 0, 0, tab))
    return;
  if (key == GDK_KEY_BackSpace) {
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
    gtk_text_buffer_backspace(buffer, &iter, TRUE, TRUE);
  } else if (key == GDK_KEY_Return) {
    gtk_text_buffer_insert_at_cursor(buffer, "\n", -1);
  } else {
    char c[8] = { 0 };
    g_unichar_to_utf8(gdk_keyval_to_unicode(key), c);
    gtk_text_buffer_delete_selection(buffer, TRUE, TRUE);
    gtk_text_buffer_insert_at_cursor(buffer, c, -1);
  }
}

static void type_text(Tab *tab, const char *text)
{
  for (const char *p = text; *p; p++)
    type_key(tab, gdk_unicode_to_keyval((guchar)*p));
}

/* The selected text; the caller frees it. */
static char *selection_of(Tab *tab)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_selection_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
}

/* Multiple cursors --------------------------------------------------------------------------- */

/* A key to the multiple cursors' handler (TRUE: it took it). */
static gboolean multi_key(Tab *tab, guint key, GdkModifierType state)
{
  return mc_on_key(NULL, key, 0, state, tab->view->multi);
}

/* Ctrl+D: the name at the cursor, then its next occurrences, round to the top; typing changes them
 * all, and one undo takes it back. */
static void test_multi_add_next(void)
{
  Tab *tab = new_tab("foo bar foo\nfoo\n");

  cursor_at(tab, 1, 1);
  multicursor_add_next(tab); /* no selection: the name */
  g_assert_false(multicursor_active(tab));
  char *selected = selection_of(tab);
  g_assert_cmpstr(selected, ==, "foo");
  g_free(selected);
  multicursor_add_next(tab); /* past the end: from the top */
  multicursor_add_next(tab);
  multicursor_add_next(tab); /* none left */
  g_assert_cmpuint(tab->view->multi->extra->len, ==, 2);
  g_assert_true(multi_key(tab, GDK_KEY_x, 0));
  g_assert_true(multi_key(tab, GDK_KEY_y, 0));
  assert_text(tab, "xy bar xy\nxy\n");
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer));
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer));
  assert_text(tab, "foo bar foo\nfoo\n");
  g_assert_true(multi_key(tab, GDK_KEY_Escape, 0));
  g_assert_false(multicursor_active(tab));
  free_tab(tab);
}

/* A word typed at several cursors goes with one Ctrl+Z (also after Escape) and comes back with one
 * Ctrl+Shift+Z; a space starts the next word, another edit ends it. */
static void test_multi_undo_word(void)
{
  Tab *tab = new_tab("ab ab\n");

  cursor_at(tab, 0, 0);
  multicursor_add_next(tab);
  multicursor_add_next(tab);
  for (const char *p = "new v"; *p; p++)
    g_assert_true(multi_key(tab, gdk_unicode_to_keyval((guchar)*p), 0));
  assert_text(tab, "new v new v\n");
  g_assert_true(multi_key(tab, GDK_KEY_Escape, 0));
  g_assert_true(multi_key(tab, GDK_KEY_z, GDK_CONTROL_MASK)); /* " v" */
  assert_text(tab, "new new\n");
  g_assert_true(multicursor_undo(tab, TRUE)); /* Ctrl+Y */
  assert_text(tab, "new v new v\n");
  g_assert_true(multicursor_undo(tab, FALSE));
  assert_text(tab, "new new\n");
  g_assert_true(multicursor_undo(tab, FALSE)); /* "new" */
  assert_text(tab, "ab ab\n");
  g_assert_false(multicursor_undo(tab, FALSE)); /* nothing left of ours: GTK's own */

  multicursor_add_next(tab);
  multicursor_add_next(tab);
  g_assert_true(multi_key(tab, GDK_KEY_x, 0));
  g_assert_true(multi_key(tab, GDK_KEY_y, 0));
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "!", -1); /* another edit */
  g_assert_false(multicursor_undo(tab, FALSE));
  free_tab(tab);
}

/* Ctrl+Shift+L: every occurrence; copying gives one line each, and pasting as many lines gives one
 * each. */
static void test_multi_select_all(void)
{
  Tab *tab = new_tab("a1 = a1 + a1;\n");
  char *text;

  cursor_at(tab, 0, 0);
  multicursor_select_all(tab);
  g_assert_cmpuint(tab->view->multi->extra->len, ==, 2);
  text = multicursor_selected_text(tab);
  g_assert_cmpstr(text, ==, "a1\na1\na1");
  g_free(text);
  multicursor_paste(tab, "x\ny\nz\n"); /* a last line break ends the last line */
  assert_text(tab, "x = y + z;\n");
  multicursor_paste(tab, "w"); /* not one line each: the whole text everywhere */
  assert_text(tab, "xw = yw + zw;\n");
  free_tab(tab);
}

/* Ctrl+Shift+Down twice: three cursors in one column; Backspace, End and Enter (with the line's
 * indentation) act on each; brackets do not pair themselves meanwhile. */
static void test_multi_lines(void)
{
  Tab *tab = new_tab("  abc\n  abc\n  abc\n");

  cursor_at(tab, 0, 3);
  multicursor_add_line(tab, TRUE);
  multicursor_add_line(tab, TRUE);
  g_assert_cmpuint(tab->view->multi->extra->len, ==, 2);
  multi_key(tab, GDK_KEY_BackSpace, 0);
  assert_text(tab, "  bc\n  bc\n  bc\n");
  multi_key(tab, GDK_KEY_End, 0);
  g_assert_false(on_typing_key(NULL, GDK_KEY_parenleft, 0, 0, tab)); /* the typing help steps aside */
  multi_key(tab, GDK_KEY_parenleft, 0);
  multi_key(tab, GDK_KEY_Return, 0);
  assert_text(tab, "  bc(\n  \n  bc(\n  \n  bc(\n  \n");
  multi_key(tab, GDK_KEY_Home, 0); /* already at the indentation: the line's start */
  multi_key(tab, GDK_KEY_Delete, 0);
  assert_text(tab, "  bc(\n \n  bc(\n \n  bc(\n \n");
  free_tab(tab);
}

/* Shift+Alt+drag: a column, cut at short lines' ends; cursors that meet become one. */
static void test_multi_box(void)
{
  Tab *tab = new_tab("hello\nhi\nworld\n");
  char *text;
  GtkTextIter iter;

  multicursor_box(tab, 0, 1, 2, 4);
  text = multicursor_selected_text(tab);
  g_assert_cmpstr(text, ==, "ell\ni\norl");
  g_free(text);
  multicursor_type(tab, "_");
  assert_text(tab, "h_o\nh_\nw_d\n");
  multicursor_move(tab, MULTI_UP, FALSE);
  multicursor_move(tab, MULTI_UP, FALSE); /* all on the first line: one cursor */
  multicursor_move(tab, MULTI_UP, FALSE);
  g_assert_false(multicursor_active(tab));

  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &iter, 1, 1);
  multicursor_toggle_at(tab, &iter); /* Alt+Click */
  g_assert_true(multicursor_active(tab));
  multicursor_toggle_at(tab, &iter); /* again: gone */
  g_assert_false(multicursor_active(tab));
  free_tab(tab);
}

/* Snippets ------------------------------------------------------------------------------------ */

static GtkSourceSnippet *snippet(const char *language, const char *trigger)
{
  return gtk_source_snippet_manager_get_snippet(gtk_source_snippet_manager_get_default(), NULL, language, trigger);
}

/* t-code's snippets load for their languages (make test runs in the repository); one goes into an
 * editor with its fields, Tab moving to the next. */
static void test_snippets_builtin(void)
{
  const char *const path[] = { "snippets", NULL };
  static const char *const wanted[][2] = {
    { "c", "main" },     { "cpp", "forr" },      { "python3", "def" }, { "go", "iferr" },
    { "rust", "match" }, { "typescript", "af" }, { "sh", "bash" },     { "chdr", "struct" },
  };
  Tab *tab = new_tab("");
  GtkSourceSnippet *s;
  GtkTextIter end;

  gtk_source_snippet_manager_set_search_path(gtk_source_snippet_manager_get_default(), path);
  for (gsize i = 0; i < G_N_ELEMENTS(wanted); i++) {
    s = snippet(wanted[i][0], wanted[i][1]);
    g_assert_nonnull(s);
    g_object_unref(s);
  }
  g_assert_null(snippet("python3", "iferr")); /* Go's */

  s = snippet("c", "for");
  gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(tab->buffer), &end);
  gtk_source_view_push_snippet(tab->source, s, &end);
  /* The snippet's tab is the editor's indentation. */
  int width = gtk_source_view_get_indent_width(tab->source) > 0 ? gtk_source_view_get_indent_width(tab->source)
                                                                : (int)gtk_source_view_get_tab_width(tab->source);
  char *indent =
      gtk_source_view_get_insert_spaces_instead_of_tabs(tab->source) ? g_strnfill(width, ' ') : g_strdup("\t");
  char *expected = g_strdup_printf("for (int i = 0; i < n; i++) {\n%s\n}", indent);
  assert_text(tab, expected);
  g_free(expected);
  g_free(indent);
  char *field = selection_of(tab);
  g_assert_cmpstr(field, ==, "int"); /* the first field, selected to type over */
  g_free(field);
  g_object_unref(s);
  free_tab(tab);
}

/* The user's file starts valid (a manager of its own: the default one has read its files). */
static void test_snippets_user(void)
{
  char *dir = g_dir_make_tmp("t-code-snippets-XXXXXX", NULL), *file = g_build_filename(dir, "user.snippets", NULL);
  const char *const path[] = { dir, NULL };
  GtkSourceSnippetManager *manager = g_object_new(GTK_SOURCE_TYPE_SNIPPET_MANAGER, NULL);
  GtkSourceSnippet *s;

  g_assert_true(g_file_set_contents(file, snippets_template, -1, NULL));
  gtk_source_snippet_manager_set_search_path(manager, path);
  s = gtk_source_snippet_manager_get_snippet(manager, NULL, "c", "todo");
  g_assert_nonnull(s);
  g_object_unref(s);
  g_object_unref(manager);
  g_remove(file);
  g_rmdir(dir);
  g_free(file);
  g_free(dir);
}

/* Comments ----------------------------------------------------------------------------------- */

static void test_comment_lines(void)
{
  Tab *tab = new_tab("int a;\n  int b;\n\nint c;\n");

  select_lines(tab, 0, 0, 2, 0); /* ends at line 2's start: lines 0 and 1 */
  editor_toggle_comment(tab);
  assert_text(tab, "// int a;\n//   int b;\n\nint c;\n");
  editor_toggle_comment(tab);
  assert_text(tab, "int a;\n  int b;\n\nint c;\n");
  free_tab(tab);
}

/* Blank lines stay blank; the comment goes at the indentation. */
static void test_comment_indented(void)
{
  Tab *tab = new_tab("{\n    x();\n\n    y();\n}\n");

  select_lines(tab, 1, 0, 3, 3);
  editor_toggle_comment(tab);
  assert_text(tab, "{\n    // x();\n\n    // y();\n}\n");
  /* Partly commented: all of them get one. */
  cursor_at(tab, 1, 0);
  editor_toggle_comment(tab);
  select_lines(tab, 1, 0, 3, 3);
  editor_toggle_comment(tab);
  assert_text(tab, "{\n    // x();\n\n    // // y();\n}\n");
  free_tab(tab);
}

static void test_block_comment(void)
{
  Tab *tab = new_tab("a { color: red; }\n");

  gtk_source_buffer_set_language(
      tab->buffer, gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), "css"));
  editor_toggle_comment(tab);
  assert_text(tab, "/* a { color: red; } */\n");
  editor_toggle_comment(tab);
  assert_text(tab, "a { color: red; }\n");
  free_tab(tab);
}

/* Alt+C: an empty block comment at the cursor (the cursor inside), around a selection; Shift+Alt+C
 * around the cursor's line; each one out again. */
static void test_toggle_block_comment(void)
{
  Tab *tab = new_tab("int a;\n    \nint b = 1;\n");

  cursor_at(tab, 1, 4);
  editor_toggle_block_comment(tab);
  assert_text(tab, "int a;\n    /*  */\nint b = 1;\n");
  assert_cursor(tab, 1, 7);
  cursor_at(tab, 0, 6); /* after code too: the line stays as it is */
  editor_toggle_block_comment(tab);
  assert_text(tab, "int a;/*  */\n    /*  */\nint b = 1;\n");
  assert_cursor(tab, 0, 9);
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer), "int a;\n    /*  */\nint b = 1;\n", -1);

  select_lines(tab, 2, 8, 2, 9); /* the 1 */
  editor_toggle_block_comment(tab);
  assert_text(tab, "int a;\n    /*  */\nint b = /* 1 */;\n");
  editor_toggle_block_comment(tab); /* the selection is still on the comment */
  assert_text(tab, "int a;\n    /*  */\nint b = 1;\n");

  cursor_at(tab, 0, 2);
  editor_toggle_lines_block_comment(tab);
  assert_text(tab, "/* int a; */\n    /*  */\nint b = 1;\n");
  editor_toggle_lines_block_comment(tab);
  assert_text(tab, "int a;\n    /*  */\nint b = 1;\n");
  free_tab(tab);
}

/* Enter in a slash-star comment: a star under the opener's star, the closer after the cursor on a
 * line of its own; not in a line comment, a string or after the closer. */
static void test_enter_in_block_comment(void)
{
  Tab *tab = new_tab("x(); /* one */\n\t/* two */\n// /* three\nchar *s = \"/* four\";\n/* five */ y();\n");
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  gtk_source_buffer_ensure_highlight(tab->buffer, &start, &end);
  cursor_at(tab, 0, 11); /* after "one", before the closer */
  type_key(tab, GDK_KEY_Return);
  assert_text(tab,
              "x(); /* one\n      * \n      */\n\t/* two */\n// /* three\nchar *s = \"/* four\";\n/* five */ y();\n");
  assert_cursor(tab, 1, 8);
  type_text(tab, "more");
  type_key(tab, GDK_KEY_Return); /* on a star line: the same column */
  assert_cursor(tab, 2, 8);

  cursor_at(tab, 4, 7); /* after "two": the tab before the opener stays a tab */
  type_key(tab, GDK_KEY_Return);
  assert_cursor(tab, 5, 4);

  cursor_at(tab, 7, 11); /* after "three", in a line comment */
  type_key(tab, GDK_KEY_Return);
  cursor_at(tab, 9, 18); /* in the string */
  type_key(tab, GDK_KEY_Return);
  cursor_at(tab, 11, 15); /* after "y();", past the closer */
  type_key(tab, GDK_KEY_Return);
  assert_text(tab, "x(); /* one\n      * more\n      * \n      */\n\t/* two\n\t * \n\t */\n// /* three\n\nchar *s = "
                   "\"/* four\n\";\n/* five */ y();\n\n");
  free_tab(tab);
}

/* Lines -------------------------------------------------------------------------------------- */

static void test_duplicate(void)
{
  Tab *tab = new_tab("a\nb\n");

  cursor_at(tab, 0, 1);
  editor_duplicate_lines(tab);
  assert_text(tab, "a\na\nb\n");
  assert_cursor(tab, 1, 1); /* on the copy */
  select_lines(tab, 1, 0, 2, 1);
  editor_duplicate_lines(tab);
  assert_text(tab, "a\na\nb\na\nb\n");
  free_tab(tab);
}

static void test_delete_line(void)
{
  Tab *tab = new_tab("a\nb\nc");

  cursor_at(tab, 1, 0);
  editor_delete_lines(tab);
  assert_text(tab, "a\nc");
  cursor_at(tab, 1, 1); /* the last line: the line break before it goes too */
  editor_delete_lines(tab);
  assert_text(tab, "a");
  free_tab(tab);
}

static void test_undo_redo(void)
{
  Tab *tab = new_tab("a\n");

  gtk_text_buffer_set_enable_undo(GTK_TEXT_BUFFER(tab->buffer), TRUE);
  editor_duplicate_lines(tab);
  assert_text(tab, "a\na\n");
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer));
  assert_text(tab, "a\n");
  editor_redo(tab);
  assert_text(tab, "a\na\n");
  free_tab(tab);
}

/* Typing help -------------------------------------------------------------------------------- */

static void test_brackets(void)
{
  Tab *tab = new_tab("");

  type_text(tab, "f(");
  assert_text(tab, "f()");
  type_text(tab, "x[1");
  assert_text(tab, "f(x[1])");
  type_text(tab, "])"); /* steps over both */
  assert_text(tab, "f(x[1])");
  assert_cursor(tab, 0, 7);
  type_text(tab, ";");
  assert_text(tab, "f(x[1]);");
  free_tab(tab);
}

/* Before a letter outside ASCII, "(" is just "(" too (U+0100's low byte is 0, which strchr finds). */
static void test_no_pair_unicode(void)
{
  Tab *tab = new_tab("\xc4\x80x"); /* "Āx" */

  type_text(tab, "(");
  assert_text(tab, "(\xc4\x80x");
  free_tab(tab);
}

/* A ")" that was there already is typed, not stepped over. */
static void test_closer_not_ours(void)
{
  Tab *tab = new_tab("g(a)");

  cursor_at(tab, 0, 3);
  type_text(tab, ")");
  assert_text(tab, "g(a))");
  free_tab(tab);
}

/* Before a word, "(" is just "(". After a letter, "'" is an apostrophe. */
static void test_no_pair(void)
{
  Tab *tab = new_tab("abc");

  type_text(tab, "(");
  assert_text(tab, "(abc");
  cursor_at(tab, 0, 4);
  type_text(tab, " don't");
  assert_text(tab, "(abc don't");
  free_tab(tab);
}

static void test_backspace_pair(void)
{
  Tab *tab = new_tab("");

  type_text(tab, "x = \"");
  assert_text(tab, "x = \"\"");
  type_key(tab, GDK_KEY_BackSpace);
  assert_text(tab, "x = ");
  free_tab(tab);
}

static void test_wrap_selection(void)
{
  Tab *tab = new_tab("a + b");
  GtkTextIter start, end;
  char *selected;

  select_lines(tab, 0, 0, 0, 5);
  type_text(tab, "(");
  assert_text(tab, "(a + b)");
  g_assert_true(gtk_text_buffer_get_selection_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end));
  selected = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  g_assert_cmpstr(selected, ==, "a + b");
  g_free(selected);
  free_tab(tab);
}

static void test_enter_between_braces(void)
{
  Tab *tab = new_tab("");

  app.settings.tab_size = 4;
  app.settings.tabs_to_spaces = TRUE;
  editor_view_apply_settings(tab);
  type_text(tab, "  if (x) {");
  type_key(tab, GDK_KEY_Return);
  assert_text(tab, "  if (x) {\n      \n  }");
  assert_cursor(tab, 1, 6);
  free_tab(tab);
}

/* Enter after any opening bracket goes one level deeper, blanks after the bracket dropped; not in a
 * comment. */
static void test_enter_after_open(void)
{
  Tab *tab = new_tab("  call(\n  int a[] = { \n  x = (a, b);\n// (\n");
  GtkTextIter start, end;

  app.settings.tab_size = 4;
  app.settings.tabs_to_spaces = TRUE;
  editor_view_apply_settings(tab);
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  gtk_source_buffer_ensure_highlight(tab->buffer, &start, &end);

  cursor_at(tab, 0, 7);
  type_key(tab, GDK_KEY_Return);
  assert_cursor(tab, 1, 6);
  cursor_at(tab, 2, 13); /* after "{ " */
  type_key(tab, GDK_KEY_Return);
  assert_cursor(tab, 3, 6);
  cursor_at(tab, 4, 7); /* "(|a, b)": the rest goes deeper */
  type_key(tab, GDK_KEY_Return);
  assert_cursor(tab, 5, 6);
  cursor_at(tab, 6, 4); /* in a comment: a plain line break */
  type_key(tab, GDK_KEY_Return);
  assert_text(tab, "  call(\n      \n  int a[] = {\n      \n  x = (\n      a, b);\n// (\n\n");
  free_tab(tab);
}

static void test_outdent_brace(void)
{
  Tab *tab = new_tab("{\n    x;\n    ");

  app.settings.tab_size = 4;
  app.settings.tabs_to_spaces = TRUE;
  editor_view_apply_settings(tab);
  cursor_at(tab, 2, 4);
  type_text(tab, "}");
  assert_text(tab, "{\n    x;\n}");
  free_tab(tab);
}

/* No brackets closed in a comment. */
static void test_no_pair_in_comment(void)
{
  Tab *tab = new_tab("// a\n");
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  gtk_source_buffer_ensure_highlight(tab->buffer, &start, &end);
  cursor_at(tab, 0, 4);
  type_text(tab, "(");
  assert_text(tab, "// a(\n");
  free_tab(tab);
}

/* Words ------------------------------------------------------------------------------------ */

/* What a double click on line, column selects. */
static char *double_click(Tab *tab, int line, int column)
{
  GtkTextIter at, start, end;
  gboolean stop = FALSE;

  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &at, line, column);
  start = end = at;
  g_signal_emit_by_name(tab->source, "extend-selection", GTK_TEXT_EXTEND_SELECTION_WORD, &at, &start, &end, &stop);
  g_assert_true(stop);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
}

/* A double click selects the name only, without the brackets and punctuation around it. */
static void test_double_click(void)
{
  Tab *tab = new_tab("x = f(a_1, [b])->c<T>;\n");
  char *word;

  word = double_click(tab, 0, 4); /* on "f" */
  g_assert_cmpstr(word, ==, "f");
  g_free(word);
  word = double_click(tab, 0, 7); /* in "a_1" */
  g_assert_cmpstr(word, ==, "a_1");
  g_free(word);
  word = double_click(tab, 0, 12); /* on "b" in "[b]" */
  g_assert_cmpstr(word, ==, "b");
  g_free(word);
  word = double_click(tab, 0, 19); /* on "T" in "<T>" */
  g_assert_cmpstr(word, ==, "T");
  g_free(word);
  word = double_click(tab, 0, 15); /* on the "-" of "->": nothing */
  g_assert_cmpstr(word, ==, "");
  g_free(word);
  free_tab(tab);
}

/* A selected name's whole-word occurrences are highlighted and their lines marked; not a part of a
 * name, and an edit clears them. */
static void test_occurrences(void)
{
  Tab *tab = new_tab("int count;\nint counter;\ncount++;\n/* x.count */\n");
  GtkTextTag *tag = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(GTK_TEXT_BUFFER(tab->buffer)), TAG);
  GArray *lines = g_array_new(FALSE, FALSE, sizeof(int));
  GtkTextIter iter;

  select_lines(tab, 0, 4, 0, 9);
  run_for(200);
  occurrences_lines(tab, lines);
  g_assert_cmpint(lines->len, ==, 3);
  g_assert_cmpint(g_array_index(lines, int, 0), ==, 0);
  g_assert_cmpint(g_array_index(lines, int, 1), ==, 2);
  g_assert_cmpint(g_array_index(lines, int, 2), ==, 3);
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &iter, 3, 5);
  g_assert_true(gtk_text_iter_has_tag(&iter, tag));
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &iter, 1, 4); /* "counter" */
  g_assert_false(gtk_text_iter_has_tag(&iter, tag));

  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "s", -1);
  g_array_set_size(lines, 0);
  occurrences_lines(tab, lines);
  g_assert_cmpint(lines->len, ==, 0);

  select_lines(tab, 0, 4, 0, 7); /* "cou": part of a name */
  run_for(200);
  occurrences_lines(tab, lines);
  g_assert_cmpint(lines->len, ==, 0);
  g_array_free(lines, TRUE);
  free_tab(tab);
}

/* The strip's marks sit beside their lines in the minimap, also once the minimap scrolled; lines it
 * does not show go to its edges; a click there goes to the line beside it. */
static void test_strip_follows_map(void)
{
  GString *text = g_string_new(NULL);
  GtkWidget *window = gtk_window_new();
  GtkTextView *map;
  Tab *tab;

  for (int i = 0; i < 2000; i++)
    g_string_append_printf(text, "line %d\n", i);
  app.settings.minimap = TRUE;
  tab = new_tab(text->str);
  map = GTK_TEXT_VIEW(tab->view->map);
  gtk_window_set_default_size(GTK_WINDOW(window), 600, 300);
  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !gtk_widget_get_mapped(GTK_WIDGET(map)) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, TRUE);
  run_for(300);
  if (!gtk_widget_get_mapped(GTK_WIDGET(map))) {
    g_test_skip("the window was not shown");
  } else {
    int height = gtk_widget_get_height(tab->view->overview);
    for (int round = 0; round < 2; round++) {
      GdkRectangle shown;
      GtkTextIter iter;
      int top, bottom, middle, y, h, window_y;
      gtk_text_view_get_visible_rect(map, &shown);
      gtk_text_view_get_line_at_y(map, &iter, shown.y, NULL);
      top = gtk_text_iter_get_line(&iter);
      gtk_text_view_get_line_at_y(map, &iter, shown.y + shown.height - 1, NULL);
      bottom = gtk_text_iter_get_line(&iter);
      middle = (top + bottom) / 2;
      g_assert_cmpint(bottom, <, 1999); /* the minimap shows a part only */

      gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, middle);
      gtk_text_view_get_line_yrange(map, &iter, &y, &h);
      gtk_text_view_buffer_to_window_coords(map, GTK_TEXT_WINDOW_WIDGET, 0, y, NULL, &window_y);
      g_assert_cmpfloat(fabs(strip_y(tab, middle, height) + MARK_HEIGHT / 2 - (window_y + h / 2.0)), <=, 1);
      g_assert_cmpint(abs(strip_line(tab, window_y + h / 2.0, height) - middle), <=, 1);
      if (top > 0)
        g_assert_cmpfloat(strip_y(tab, 0, height), ==, 0);
      g_assert_cmpfloat(strip_y(tab, 1999, height), ==, height - MARK_HEIGHT);

      /* Far down: the minimap scrolls with the view. */
      gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, 1500);
      gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
      gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(tab->source), &iter, 0, TRUE, 0, 0.5);
      run_for(300);
    }
  }
  gtk_window_set_child(GTK_WINDOW(window), NULL); /* the tab keeps the page */
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(tab);
  g_string_free(text, TRUE);
  app.settings.minimap = FALSE;
}

/* Snippets ----------------------------------------------------------------------------------- */

/* A completed function's snippet: its first parameter selected and typed over. Tab then moves to
 * the next one only with enable-snippets on (GtkSourceView's key handler checks it even for pushed
 * snippets); the key itself cannot be fed here, the handler wants a real GdkEvent. */
static void test_snippet_tab(void)
{
  Tab *tab = new_tab("");
  GtkSourceSnippet *snippet = gtk_source_snippet_new_parsed("f(${1:int a}, ${2:int b})$0", NULL);
  GtkTextIter start;
  char *selected;

  g_assert_true(gtk_source_view_get_enable_snippets(tab->source));
  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(tab->buffer), &start);
  gtk_source_view_push_snippet(tab->source, snippet, &start);
  selected = selection_of(tab);
  g_assert_cmpstr(selected, ==, "int a");
  g_free(selected);
  type_text(tab, "x");
  assert_text(tab, "f(x, int b)");
  g_assert_cmpint(gtk_source_snippet_get_focus_position(snippet), ==, 1); /* still in the snippet */
  g_object_unref(snippet);
  free_tab(tab);
}

/* Find bar ----------------------------------------------------------------------------------- */

/* Runs the main loop until the find bar has counted the matches. */
static void wait_for_count(FindBar *f)
{
  gint64 deadline = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;

  while (gtk_source_search_context_get_occurrences_count(f->context) < 0 && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, FALSE);
  update_count(f);
}

static void test_find(void)
{
  Tab *tab = new_tab("foo bar foo baz foo\n");
  FindBar *f;

  findbar_show(tab, FALSE);
  f = tab->view->find;
  gtk_editable_set_text(GTK_EDITABLE(f->find), "foo");
  wait_for_count(f);
  g_assert_cmpstr(gtk_label_get_text(f->count), ==, "1 of 3");
  findbar_next(tab, FALSE);
  g_assert_cmpstr(gtk_label_get_text(f->count), ==, "2 of 3");
  findbar_next(tab, TRUE);
  g_assert_cmpstr(gtk_label_get_text(f->count), ==, "1 of 3");
  findbar_next(tab, TRUE); /* wraps around */
  g_assert_cmpstr(gtk_label_get_text(f->count), ==, "3 of 3");

  gtk_editable_set_text(GTK_EDITABLE(f->find), "nothing");
  wait_for_count(f);
  g_assert_cmpstr(gtk_label_get_text(f->count), ==, "No results");
  free_tab(tab);
}

/* Whether every part of the find bar's first row lies inside the bar, width px wide; below: whether the tools
 * (options, count, arrows) are under the entry. */
static gboolean find_bar_fits(FindBar *f, int width, gboolean *below)
{
  GtkWidget *row = gtk_widget_get_first_child(f->bar);
  graphene_rect_t entry, part;
  gboolean fits = TRUE;
  int height;

  gtk_widget_measure(f->bar, GTK_ORIENTATION_VERTICAL, width, &height, NULL, NULL, NULL);
  gtk_widget_size_allocate(f->bar, &(GtkAllocation){ 0, 0, width, height }, -1);
  g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(f->find), row, &entry));
  for (GtkWidget *child = gtk_widget_get_first_child(row); child; child = gtk_widget_get_next_sibling(child)) {
    g_assert_true(gtk_widget_compute_bounds(child, row, &part));
    fits = fits && part.origin.x >= 0 && part.origin.x + part.size.width <= gtk_widget_get_width(row) &&
           part.origin.y + part.size.height <= gtk_widget_get_height(row);
  }
  g_assert_true(gtk_widget_compute_bounds(gtk_widget_get_parent(GTK_WIDGET(f->count)), row, &part));
  *below = part.origin.y >= entry.origin.y + entry.size.height;
  return fits;
}

/* The find bar fits in a narrow editor: its entries shrink first, then the options, the count and the arrows go
 * under the entry. Given the room, all are on one line. */
static void test_find_narrow(void)
{
  Tab *tab = new_tab("foo\n");
  int min, natural;
  gboolean below;

  findbar_show(tab, TRUE);
  gtk_widget_measure(tab->view->find->bar, GTK_ORIENTATION_HORIZONTAL, -1, &min, &natural, NULL, NULL);
  g_test_message("find bar: %d to %d px", min, natural);
  g_assert_cmpint(min, <=, 300);
  g_assert_cmpint(natural, >=, 500);
  g_assert_true(find_bar_fits(tab->view->find, natural, &below));
  g_assert_false(below);
  g_assert_true(find_bar_fits(tab->view->find, 430, &below)); /* a shorter entry */
  g_assert_false(below);
  g_assert_true(find_bar_fits(tab->view->find, min, &below));
  g_assert_true(below);
  free_tab(tab);
}

static void test_replace(void)
{
  Tab *tab = new_tab("foo bar foo baz foo\n");
  FindBar *f;

  findbar_show(tab, TRUE);
  f = tab->view->find;
  g_assert_true(gtk_widget_get_visible(f->replace_row));
  gtk_editable_set_text(GTK_EDITABLE(f->find), "foo");
  gtk_editable_set_text(GTK_EDITABLE(f->replace), "x");
  wait_for_count(f);
  on_replace(f); /* the selected first match, then on to the next */
  assert_text(tab, "x bar foo baz foo\n");
  on_replace_all(f);
  assert_text(tab, "x bar x baz x\n");
  free_tab(tab);
}

/* A big file is counted in the background: "x of N" once it is. */
static void test_find_big_file(void)
{
  GString *text = g_string_new(NULL);
  Tab *tab;
  FindBar *f;

  for (int i = 0; i < 5000; i++)
    g_string_append_printf(text, "line %d with a tab\n", i);
  tab = new_tab(text->str);
  cursor_at(tab, 2500, 0);
  findbar_show(tab, FALSE);
  f = tab->view->find;
  gtk_editable_set_text(GTK_EDITABLE(f->find), "tab");
  wait_for_count(f);
  g_assert_cmpstr(gtk_label_get_text(f->count), ==, "2501 of 5000");
  g_string_free(text, TRUE);
  free_tab(tab);
}

/* Ctrl+H on the match the bar selected keeps it: "1 of 3", and Replace takes that one. */
static void test_find_again(void)
{
  Tab *tab = new_tab("foo bar foo baz foo\n");
  FindBar *f;

  findbar_show(tab, FALSE);
  f = tab->view->find;
  gtk_editable_set_text(GTK_EDITABLE(f->find), "foo");
  wait_for_count(f);
  findbar_show(tab, TRUE);
  wait_for_count(f);
  g_assert_cmpstr(gtk_label_get_text(f->count), ==, "1 of 3");
  gtk_editable_set_text(GTK_EDITABLE(f->replace), "x");
  on_replace(f);
  assert_text(tab, "x bar foo baz foo\n");
  free_tab(tab);
}

/* Match Case on: the selection moves to a match that still is one. */
static void test_find_option(void)
{
  Tab *tab = new_tab("FOO foo\n");
  FindBar *f;
  GtkTextIter start, end;
  char *selected;

  findbar_show(tab, FALSE);
  f = tab->view->find;
  gtk_editable_set_text(GTK_EDITABLE(f->find), "foo");
  wait_for_count(f);
  gtk_source_search_settings_set_case_sensitive(f->settings, TRUE);
  on_option(NULL, f);
  g_assert_true(gtk_text_buffer_get_selection_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end));
  selected = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  g_assert_cmpstr(selected, ==, "foo");
  g_free(selected);
  free_tab(tab);
}

/* The selection on one line is what is looked for. */
static void test_find_selection(void)
{
  Tab *tab = new_tab("alpha beta alpha\n");

  select_lines(tab, 0, 6, 0, 10);
  findbar_show(tab, FALSE);
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(tab->view->find->find)), ==, "beta");
  wait_for_count(tab->view->find);
  g_assert_cmpstr(gtk_label_get_text(tab->view->find->count), ==, "1 of 1");
  free_tab(tab);
}

/* The buffer keeps a file's last line break (an empty last line): an unchanged file that ends in a
 * blank line has no marks, and a line break added at the end is an added line. */
static void test_trailing_newline(void)
{
  char *base = g_build_filename(g_get_tmp_dir(), "t-code-test-trailing.c", NULL);
  Tab *tab = new_tab("a\nb\n\n");
  gint64 until;

  g_assert_false(gtk_source_buffer_get_implicit_trailing_newline(tab->buffer));
  g_file_set_contents(base, "a\nb\n\n", -1, NULL);
  diff_gutter_compare_file(tab, base);
  for (until = g_get_monotonic_time() + G_USEC_PER_SEC; g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  for (guint i = 0; i < tab->view->diff->marks->len; i++)
    g_assert_cmpuint(g_array_index(tab->view->diff->marks, guint8, i), ==, LINE_SAME);
  g_remove(base);
  g_free(base);
  free_tab(tab);
}

/* Indent guides ------------------------------------------------------------------------------ */

/* Brackets in strings, characters and comments do not count. */
static void test_guide_brackets(void)
{
  GArray *found = brackets_of("f(\"(\", ')'); // {\n/* [ */ g[1]\n");
  GString *text = g_string_new(NULL);

  for (guint i = 0; i < found->len; i++)
    g_string_append_printf(text, "%c%d", g_array_index(found, Bracket, i).c, g_array_index(found, Bracket, i).line);
  g_assert_cmpstr(text->str, ==, "(0)0[1]1");
  g_string_free(text, TRUE);
  g_array_free(found, TRUE);
}

/* The block around offset in text (see enclosing_pair): "open-close", or "-" for none. */
static char *pair_at(const char *text, int offset)
{
  GArray *brackets = brackets_of(text);
  int open, close;
  char *pair = enclosing_pair(brackets, offset, &open, &close) ? g_strdup_printf("%d-%d", open, close) : g_strdup("-");

  g_array_free(brackets, TRUE);
  return pair;
}

static void check_pair(const char *text, const char *before_cursor, const char *expected)
{
  const char *at = strstr(text, before_cursor);
  char *pair;

  g_assert_nonnull(at);
  pair = pair_at(text, (int)g_utf8_pointer_to_offset(text, at + strlen(before_cursor)));
  g_assert_cmpstr(pair, ==, expected);
  g_free(pair);
}

/* The block around the cursor: the innermost one with lines between its brackets. */
static void test_guide_pair(void)
{
  const char *text = "void f(void)\n{\n  if (x) {\n    a();\n  }\n  b();\n}\n";

  check_pair(text, "  b", "1-6");
  check_pair(text, "    a", "2-4"); /* inside the if */
  check_pair(text, "vo", "-");      /* outside everything */
}

/* The cursor inside a comment or a string: the brackets in them still do not count, after it too. */
static void test_guide_pair_in_comment(void)
{
  const char *text = "int f()\n{\n  /* ( { */\n  s = \"(\";\n  x;\n}\n";

  check_pair(text, "/* (", "1-5");
  check_pair(text, "s = \"", "1-5");
  check_pair(text, "  x", "1-5");
}

/* Offsets count characters: a "ğ" before the cursor is one. */
static void test_guide_pair_utf8(void)
{
  check_pair("{ // ğğğ\n  a;\n\n}\n", "  a", "0-3");
}

/* A big file lists its brackets again once typing rests: until then the last block stays, then the
 * block around the cursor is the new one. */
static void test_guide_pair_big_file(void)
{
  Tab *tab = new_tab("void f(void)\n{\n  a();\n}\nvoid g(void)\n{\n  b();\n}\n");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  TcodeView *view = TCODE_VIEW(tab->source);
  int saved = brackets_big, open, close;
  GtkTextIter at;

  brackets_big = 1; /* every file is big */
  gtk_text_buffer_get_iter_at_line_offset(buffer, &at, 2, 2);
  gtk_text_buffer_place_cursor(buffer, &at);
  g_assert_true(cursor_pair(view, &open, &close)); /* the first listing: at once */
  g_assert_cmpint(open, ==, 1);
  g_assert_cmpint(close, ==, 3);

  gtk_text_buffer_get_start_iter(buffer, &at);
  gtk_text_buffer_insert(buffer, &at, "\n\n", -1);
  tab->view->changes++;
  gtk_text_buffer_get_iter_at_line_offset(buffer, &at, 8, 2); /* in g */
  gtk_text_buffer_place_cursor(buffer, &at);
  g_assert_true(cursor_pair(view, &open, &close));
  g_assert_cmpint(open, ==, 1); /* the old block, while typing goes on */
  g_assert_cmpuint(view->brackets_id, !=, 0);
  while (view->brackets_id)
    g_main_context_iteration(NULL, TRUE);
  g_assert_true(cursor_pair(view, &open, &close));
  g_assert_cmpint(open, ==, 7);
  g_assert_cmpint(close, ==, 9);
  /* A large file (editor.c, on loading) shows no block at all. */
  tab->view->large = TRUE;
  g_assert_false(cursor_pair(view, &open, &close));
  g_assert_cmpint(open, ==, -1);
  brackets_big = saved;
  free_tab(tab);
}

/* A blank line gets the guides of the lines around it. */
static void test_guide_blank_lines(void)
{
  Tab *tab = new_tab("{\n    a;\n\n    b;\n        c;\n\n}\n");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);

  g_assert_cmpint(guide_count(buffer, 1, 4), ==, 1);
  g_assert_cmpint(guide_count(buffer, 2, 4), ==, 1); /* between two lines of one level */
  g_assert_cmpint(guide_count(buffer, 4, 4), ==, 2);
  g_assert_cmpint(guide_count(buffer, 5, 4), ==, 1); /* where a block closes: the smaller */
  g_assert_cmpint(guide_count(buffer, 0, 4), ==, 0);
  free_tab(tab);
}

/* Indent dots: each space is one column, a tab the ones up to the next level. */
static void test_indent_dots(void)
{
  Tab *tab = new_tab("      x y;\n \t\tz\n\n");
  const struct {
    int line, column, width;
  } want[] = { { 0, 0, 1 }, { 0, 1, 1 }, { 0, 2, 1 }, { 0, 3, 1 }, { 0, 4, 1 },
               { 0, 5, 1 }, { 1, 0, 1 }, { 1, 1, 3 }, { 1, 4, 4 } };
  size_t n = 0;

  for (int line = 0; line < 3; line++) {
    GtkTextIter iter;
    Blank blank;
    int column = 0;
    gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, line);
    while (next_blank(&iter, 4, &column, &blank)) {
      g_assert_cmpuint(n, <, G_N_ELEMENTS(want));
      g_assert_cmpint(line, ==, want[n].line);
      g_assert_cmpint(blank.column, ==, want[n].column);
      g_assert_cmpint(blank.width, ==, want[n].width);
      n++;
    }
  }
  g_assert_cmpuint(n, ==, G_N_ELEMENTS(want));
  free_tab(tab);
}

/* Diff gutter -------------------------------------------------------------------------------- */

/* Typing on: a small text's marks and blocks come at most a moment after its first change; a big
 * one's once it rests (copying and going through all of it on each wait stopped typing there). */
static void test_gutter_waits(void)
{
  char *base = g_build_filename(g_get_tmp_dir(), "t-code-test-waits.c", NULL);
  Tab *tab = new_tab("void f(void)\n{\n  a();\n}\n");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  DiffGutter *g = tab->view->diff;
  Folding *f = tab->view->folding;
  int saved_marks = marks_big, saved_blocks = blocks_big;

  g_file_set_contents(base, "void f(void)\n{\n}\n", -1, NULL);
  diff_gutter_compare_file(tab, base);
  run_for(50);
  folding_blocks(tab); /* the first list */
  for (int big = 0; big < 2; big++) {
    marks_big = blocks_big = big ? 1 : saved_marks;
    gtk_text_buffer_insert_at_cursor(buffer, "x", -1);
    tab->view->changes++;
    folding_blocks(tab);
    guint marks = g->update_id, blocks = f->blocks_id;
    g_assert_cmpuint(marks, !=, 0);
    g_assert_cmpuint(blocks, !=, 0);
    gtk_text_buffer_insert_at_cursor(buffer, "y", -1);
    tab->view->changes++;
    folding_blocks(tab);
    if (big) { /* waiting again */
      g_assert_cmpuint(g->update_id, !=, marks);
      g_assert_cmpuint(f->blocks_id, !=, blocks);
    } else { /* the same wait */
      g_assert_cmpuint(g->update_id, ==, marks);
      g_assert_cmpuint(f->blocks_id, ==, blocks);
    }
  }
  marks_big = saved_marks;
  blocks_big = saved_blocks;
  g_remove(base);
  g_free(base);
  free_tab(tab);
}

/* The gutter compares with a file; typing changes the marks a moment later. */
static void test_diff_gutter(void)
{
  char *base = g_build_filename(g_get_tmp_dir(), "t-code-test-base.c", NULL);
  Tab *tab = new_tab("a\nb\nc\n");
  gint64 until;
  GtkTextIter start, end;

  g_file_set_contents(base, "a\nb\nc\n", -1, NULL);
  diff_gutter_compare_file(tab, base);
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, 1);
  end = start;
  gtk_text_iter_forward_char(&end);
  gtk_text_buffer_delete(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &start, "B", -1);       /* b -> B */
  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "new\n", -1); /* a line at the start */
  for (until = g_get_monotonic_time() + G_USEC_PER_SEC; g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  g_assert_nonnull(tab->view->diff->marks);
  g_assert_cmpuint(g_array_index(tab->view->diff->marks, guint8, 0), ==, LINE_ADDED);
  g_assert_cmpuint(g_array_index(tab->view->diff->marks, guint8, 1), ==, LINE_SAME);
  g_assert_cmpuint(g_array_index(tab->view->diff->marks, guint8, 2), ==, LINE_MODIFIED);
  PalColor color; /* the strip beside the minimap: the same marks, in the gutter's colors */
  g_assert_cmpint(diff_gutter_line_total(tab), >=, 4);
  g_assert_true(diff_gutter_mark(tab, 0, &color));
  g_assert_cmpint(color, ==, PAL_DIFF_ADDED);
  g_assert_false(diff_gutter_mark(tab, 1, &color));
  g_assert_true(diff_gutter_mark(tab, 2, &color));
  g_assert_cmpint(color, ==, PAL_DIFF_MODIFIED);
  g_remove(base);
  g_free(base);
  free_tab(tab);
}

/* Line blame -------------------------------------------------------------------------------- */

static void git_in(const char *dir, const char *const *args)
{
  GPtrArray *argv = g_ptr_array_new();
  int status;

  g_ptr_array_add(argv, "git");
  g_ptr_array_add(argv, "-C");
  g_ptr_array_add(argv, (gpointer)dir);
  g_ptr_array_add(argv, "-c");
  g_ptr_array_add(argv, "user.name=Ada");
  g_ptr_array_add(argv, "-c");
  g_ptr_array_add(argv, "user.email=ada@example.com");
  for (int i = 0; args[i]; i++)
    g_ptr_array_add(argv, (gpointer)args[i]);
  g_ptr_array_add(argv, NULL);
  g_assert_true(g_spawn_sync(NULL, (char **)argv->pdata, NULL,
                             G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                             NULL, NULL, &status, NULL));
  g_assert_true(g_spawn_check_wait_status(status, NULL));
  g_ptr_array_free(argv, TRUE);
}

static gboolean blame_shown(gconstpointer tab)
{
  return blame_text((Tab *)tab) != NULL;
}

/* A long subject is cut at SUMMARY_MAX - 1 characters, with "…" (a short one: test_line_blame). */
static void test_blame_summary(void)
{
  char *subject = g_strnfill(70, 'x'), *cut = g_strnfill(SUMMARY_MAX - 1, 'x');
  char *porcelain = g_strdup_printf("%040d 1 1 1\nauthor Ada\nauthor-time %" G_GINT64_FORMAT "\nsummary %s\n\tint a;",
                                    1, g_get_real_time() / G_USEC_PER_SEC, subject);
  char *text = blame_line_text(porcelain), *expected = g_strdup_printf(BLAME_GAP "Ada, just now · %s…", cut);

  g_assert_cmpstr(text, ==, expected);
  g_free(expected);
  g_free(text);
  g_free(porcelain);
  g_free(cut);
  g_free(subject);
}

/* A clicked line says who committed it, until the cursor leaves it or the text changes; the cursor
 * alone brings nothing. */
static void test_line_blame(void)
{
  char *dir = g_dir_make_tmp("t-code-blame-XXXXXX", NULL), *path;
  Tab *tab;

  git_in(dir, (const char *const[]){ "init", "-q", NULL });
  path = write_at(dir, "a.c", "int a;\nint b;\n", -1, 0);
  git_in(dir, (const char *const[]){ "add", "a.c", NULL });
  git_in(dir, (const char *const[]){ "commit", "-q", "-m", "First commit", NULL });
  app.settings.line_blame = TRUE;
  page_git_repo = dir;
  tab = new_tab("int a;\nint b;\n");
  g_set_str(&tab->path, path);
  cursor_at(tab, 1, 0); /* as the keyboard does */
  run_for(600);
  g_assert_null(blame_text(tab));

  blame_clicked(tab->view->blame, 1);
  run_until(blame_shown, tab);
  g_assert_cmpstr(blame_text(tab), ==, "Ada, just now · First commit");
  cursor_at(tab, 1, 3); /* along the line: it stays */
  g_assert_nonnull(blame_text(tab));
  cursor_at(tab, 0, 0);
  g_assert_null(blame_text(tab));
  cursor_at(tab, 1, 0); /* back on it: only a click shows it again */
  run_for(600);
  g_assert_null(blame_text(tab));

  blame_clicked(tab->view->blame, 0); /* the click is seen before the cursor moves */
  cursor_at(tab, 0, 0);
  run_until(blame_shown, tab);

  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "x", -1); /* the shown blame goes at once */
  g_assert_null(blame_text(tab));
  run_for(600);
  g_assert_null(blame_text(tab));
  blame_clicked(tab->view->blame, 0);
  run_until(blame_shown, tab);
  g_assert_cmpstr(blame_text(tab), ==, "Not committed yet");

  app.settings.line_blame = FALSE; /* off: it goes, and nothing is asked */
  blame_apply_setting(tab);
  g_assert_null(blame_text(tab));
  blame_clicked(tab->view->blame, 0);
  run_for(600);
  g_assert_null(blame_text(tab));

  app.settings.line_blame = TRUE;
  blame_clicked(tab->view->blame, 0);
  run_for(BLAME_MS + 1);
  free_tab(tab); /* while it is asked about: the answer is dropped */
  run_for(600);
  page_git_repo = NULL;
  app.settings.line_blame = FALSE;
  g_unlink(path);
  g_free(path);
  char *rm[] = { "rm", "-rf", dir, NULL };
  g_spawn_sync(NULL, rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(dir);
}

/* A long path in the breadcrumbs (a narrow, upright window) asks for no width: the editor would be
 * pushed aside and rewrap its lines, jumping while a selection is dragged. */
static void test_breadcrumbs_no_width(void)
{
  Tab *tab = new_tab("int a;\n");
  int bare, crumbs;

  app.settings.breadcrumbs = FALSE;
  breadcrumbs_update(tab);
  gtk_widget_measure(tab->view->column, GTK_ORIENTATION_HORIZONTAL, -1, &bare, NULL, NULL, NULL);
  app.settings.breadcrumbs = TRUE;
  g_set_str(&tab->path, "/a-very-long-folder-name/another-very-long-folder-name/yet-another-folder/and-one-more-"
                        "folder/with-a-long-file-name.c");
  breadcrumbs_update(tab);
  g_assert_true(gtk_widget_get_visible(tab->view->breadcrumbs));
  gtk_widget_measure(tab->view->column, GTK_ORIENTATION_HORIZONTAL, -1, &crumbs, NULL, NULL, NULL);
  g_assert_cmpint(crumbs, <=, bare);
  app.settings.breadcrumbs = FALSE;
  free_tab(tab);
}

/* Merge conflicts --------------------------------------------------------------------------- */

#define CONFLICT_TEXT                                                                                                  \
  "a\n<<<<<<< HEAD\nmine\n=======\ntheirs\n>>>>>>> feature\nb\n<<<<<<< HEAD\nx\n||||||| base\nold\n=======\ny\n"       \
  ">>>>>>> feature"

/* Clicks a conflict's link (current, incoming, both). */
static void accept_conflict(Tab *tab, guint index, const char *which)
{
  Conflicts *c = tab->view->conflicts;
  gboolean handled = FALSE;

  g_assert_cmpuint(index, <, c->list->len);
  g_signal_emit_by_name(g_array_index(c->list, Conflict, index).actions, "activate-link", which, &handled);
  g_assert_true(handled);
}

static void test_conflicts(void)
{
  static const struct {
    guint index;
    const char *which, *expected;
  } cases[] = {
    { 0, "current", "a\nmine\nb\n<<<<<<< HEAD\nx\n||||||| base\nold\n=======\ny\n>>>>>>> feature" },
    { 0, "incoming", "a\ntheirs\nb\n<<<<<<< HEAD\nx\n||||||| base\nold\n=======\ny\n>>>>>>> feature" },
    { 0, "both", "a\nmine\ntheirs\nb\n<<<<<<< HEAD\nx\n||||||| base\nold\n=======\ny\n>>>>>>> feature" },
    { 1, "current", "a\n<<<<<<< HEAD\nmine\n=======\ntheirs\n>>>>>>> feature\nb\nx\n" }, /* the common lines go */
    { 1, "incoming", "a\n<<<<<<< HEAD\nmine\n=======\ntheirs\n>>>>>>> feature\nb\ny\n" },
  };

  for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
    Tab *tab = new_tab(CONFLICT_TEXT);
    conflicts_scan(tab->view->conflicts);
    g_assert_cmpuint(tab->view->conflicts->list->len, ==, 2);
    accept_conflict(tab, cases[i].index, cases[i].which);
    assert_text(tab, cases[i].expected);
    g_assert_cmpuint(tab->view->conflicts->list->len, ==, 1); /* the other one is left */
    gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer));       /* one step */
    assert_text(tab, CONFLICT_TEXT);
    free_tab(tab);
  }
}

/* Lines like markers that make no block are left alone. */
static void test_conflicts_none(void)
{
  Tab *tab = new_tab("=======\n<<<<<<<< eight\n<<<<<<< HEAD\nno middle\n>>>>>>> x\n<<<<<<< HEAD\na\n=======\n");

  conflicts_scan(tab->view->conflicts);
  g_assert_cmpuint(tab->view->conflicts->list->len, ==, 0);
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer), "<<<<<<< HEAD\na\n=======\nb\n>>>>>>> x\n", -1);
  run_for(SCAN_MS + 200); /* looked for again after a change */
  g_assert_cmpuint(tab->view->conflicts->list->len, ==, 1);
  free_tab(tab);
}

/* Parameter hint ----------------------------------------------------------------------------- */

/* The view's adjustments can outlive the editor (a comparison's other side scrolls them): once
 * the editor goes, scrolling them must not reach its freed hint. */
static void test_signature_outlived(void)
{
  Tab *tab = new_tab("int a;\n");
  GtkAdjustment *vertical = g_object_ref(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(tab->source)));
  GtkAdjustment *horizontal = g_object_ref(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(tab->source)));

  g_assert_cmpuint(g_signal_handler_find(vertical, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, on_scrolled, NULL), !=, 0);
  free_tab(tab);
  g_assert_cmpuint(g_signal_handler_find(vertical, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, on_scrolled, NULL), ==, 0);
  g_assert_cmpuint(g_signal_handler_find(horizontal, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, on_scrolled, NULL), ==, 0);
  gtk_adjustment_set_value(vertical, 10);
  g_object_unref(vertical);
  g_object_unref(horizontal);
}

/* Side by side, the sides line up with gap rows: the new side's where lines were deleted (drawn
 * red), the old side's where lines were added (drawn black); changed lines and words are colored. */
static void test_comparison_gaps(void)
{
  Tab *new_side = new_tab("a\nadded\nb\n"), *old_side = new_tab("a\nb\nremoved\n");
  int new_px = 0, old_px = 0, above, below;
  gboolean new_red = FALSE, old_red = FALSE;

  diff_gutter_pair(new_side, old_side);
  for (int line = 0; line < 4; line++) {
    if (diff_gutter_line_gaps(new_side, line, &above, &below) && above + below > 0)
      new_red = TRUE;
    new_px += above + below;
    if (diff_gutter_line_gaps(old_side, line, &above, &below) && above + below > 0)
      old_red = TRUE;
    old_px += above + below;
  }
  g_assert_cmpint(new_px, >, 0); /* for "removed" */
  g_assert_cmpint(old_px, >, 0); /* for "added" */
  g_assert_cmpint(new_px, ==, old_px);
  g_assert_true(new_red);
  g_assert_false(old_red);

  /* Changed lines are tinted and their words colored (a tag); the same lines are not. */
  GtkTextIter at;
  GtkTextTag *words = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(GTK_TEXT_BUFFER(new_side->buffer)),
                                                "tcode-changed-words");
  g_assert_false(diff_gutter_line_changed(new_side, 0));
  g_assert_true(diff_gutter_line_changed(new_side, 1)); /* "added" */
  g_assert_true(diff_gutter_line_changed(old_side, 2)); /* "removed" */
  g_assert_nonnull(words);
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(new_side->buffer), &at, 1, 2);
  g_assert_true(gtk_text_iter_has_tag(&at, words));
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(new_side->buffer), &at, 0);
  g_assert_false(gtk_text_iter_has_tag(&at, words));

  diff_gutter_pair(new_side, NULL); /* no comparison: no colors */
  g_assert_false(diff_gutter_line_changed(new_side, 1));
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(new_side->buffer), &at, 1, 2);
  g_assert_false(gtk_text_iter_has_tag(&at, words));
  free_tab(old_side);
  free_tab(new_side);
}

/* With word wrap, the gaps are worked out from each line's height as the view lays it out: also for
 * lines that just fit, or just do not (the view keeps a pixel for the cursor), else every line below
 * one of them was out of step with the other side. */
static void test_wrapped_heights(void)
{
  GString *text = g_string_new(NULL);
  GtkWidget *window = gtk_window_new();
  Tab *tab;

  for (int length = 1; length <= 60; length++) { /* lines of every length, wrapped anywhere */
    for (int i = 0; i < length; i++)
      g_string_append_c(text, 'x');
    g_string_append_c(text, '\n');
  }
  app.settings.word_wrap = TRUE;
  tab = new_tab(text->str);
  editor_view_apply_settings(tab);
  gtk_window_set_default_size(GTK_WINDOW(window), 400, 300);
  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !gtk_widget_get_mapped(GTK_WIDGET(tab->source)) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, TRUE);
  run_for(300);
  if (!gtk_widget_get_mapped(GTK_WIDGET(tab->source)))
    g_test_skip("the window was not shown");
  /* A letter is ~9 pixels wide: one of ten widths in a row is where a line just fits, or not. */
  for (int margin = 2; margin < 12 && gtk_widget_get_mapped(GTK_WIDGET(tab->source)); margin++) {
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(tab->source), margin);
    run_for(100);
    int wrap, *heights = line_heights(tab, text->str, &wrap);
    GtkAdjustment *vertical = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(tab->source));
    for (int line = 0; line < 60; line++) {
      GtkTextIter iter;
      int y, h;
      gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, line);
      gtk_text_view_get_line_yrange(GTK_TEXT_VIEW(tab->source), &iter, &y, &h);
      gtk_adjustment_set_value(vertical, y); /* laid out for real, not estimated */
      run_for(10);
      gtk_text_view_get_line_yrange(GTK_TEXT_VIEW(tab->source), &iter, &y, &h);
      g_assert_cmpint(h, ==, heights[line]);
    }
    g_assert_cmpint(heights[59], >, heights[0]); /* the longest line wraps */
    g_free(heights);
  }
  gtk_window_set_child(GTK_WINDOW(window), NULL); /* the tab keeps the page */
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(tab);
  app.settings.word_wrap = FALSE;
  g_string_free(text, TRUE);
}

static int line_height(Tab *tab, int line)
{
  GtkTextIter iter;
  int y, height;

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, line);
  gtk_text_view_get_line_yrange(GTK_TEXT_VIEW(tab->source), &iter, &y, &height);
  return height;
}

/* What test_wrap_at_ruler waits for: a frame may take a second to come on Broadway. */
typedef struct {
  Tab *tab;
  int column; /* the last one that fits in a row (0: every line does) */
  int height; /* a row's (0: any) */
  int margin; /* the right margin (-1: any) */
} Wrapped;

static gboolean wrapped(gconstpointer data)
{
  const Wrapped *w = data;
  int one = line_height(w->tab, 0);

  if (one <= 0 || (w->height && one != w->height) || /* 0: not laid out yet */
      (w->margin >= 0 && gtk_text_view_get_right_margin(GTK_TEXT_VIEW(w->tab->source)) != w->margin))
    return FALSE;
  for (int line = 0; line < 60; line++) { /* each: GTK lays them out a part at a time, the rest keep their old height */
    int height = line_height(w->tab, line);
    if (w->column && line >= w->column ? height < 2 * one : height != one)
      return FALSE;
  }
  return TRUE;
}

static gboolean taller(gconstpointer data)
{
  const Wrapped *w = data;

  return line_height(w->tab, 0) > w->height && wrapped(&(Wrapped){ w->tab, w->column, 0, w->margin });
}

/* Wrap at ruler: a line as long as the ruler's column is one row, one character more is two; with
 * another ruler, font size or width too. A view narrower than the ruler wraps at its edge, and turned
 * off everything is as before. */
static void test_wrap_at_ruler(void)
{
  GString *text = g_string_new(NULL);
  GtkWidget *window = gtk_window_new();
  int ruler = app.settings.ruler;
  double scale = app.settings.font_scale;
  Tab *tab;

  for (int length = 1; length <= 60; length++) {
    for (int i = 0; i < length; i++)
      g_string_append_c(text, 'x');
    g_string_append_c(text, '\n');
  }
  app.settings.word_wrap = app.settings.wrap_at_ruler = TRUE;
  app.settings.ruler = 20;
  tab = new_tab(text->str);
  GtkTextView *view = GTK_TEXT_VIEW(tab->source);
  editor_view_apply_settings(tab);
  gtk_window_set_default_size(GTK_WINDOW(window), 900, 1600);
  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !gtk_widget_get_mapped(GTK_WIDGET(view)) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, TRUE);
  if (!gtk_widget_get_mapped(GTK_WIDGET(view))) {
    g_test_skip("the window was not shown");
  } else {
    run_until(wrapped, &(Wrapped){ tab, 20, 0, -1 });
    int one = line_height(tab, 0), margin = gtk_text_view_get_right_margin(view);
    g_assert_cmpint(line_height(tab, 19), ==, one);
    g_assert_cmpint(line_height(tab, 20), >, one);

    app.settings.ruler = 33;
    editor_view_apply_settings(tab);
    run_until(wrapped, &(Wrapped){ tab, 33, one, -1 });
    g_assert_cmpint(gtk_text_view_get_right_margin(view), <, margin);
    g_assert_cmpint(line_height(tab, 32), ==, one);
    g_assert_cmpint(line_height(tab, 33), >, one);
    margin = gtk_text_view_get_right_margin(view);

    app.settings.font_scale = scale * 1.3; /* zoomed: still the same column */
    editor_view_set_font(&app);
    run_until(taller, &(Wrapped){ tab, 33, one, -1 });
    int zoomed = line_height(tab, 0);
    g_assert_cmpint(zoomed, >, one);
    g_assert_cmpint(line_height(tab, 32), ==, zoomed);
    g_assert_cmpint(line_height(tab, 33), >, zoomed);
    app.settings.font_scale = scale;
    editor_view_set_font(&app);
    run_until(wrapped, &(Wrapped){ tab, 33, one, margin });
    g_assert_cmpint(gtk_text_view_get_right_margin(view), ==, margin);

    gtk_widget_set_margin_end(tab->page, 100); /* a narrower view: the margin gives way, not the column */
    run_until(wrapped, &(Wrapped){ tab, 33, one, margin - 100 });
    g_assert_cmpint(gtk_text_view_get_right_margin(view), ==, margin - 100);
    g_assert_cmpint(line_height(tab, 32), ==, one);
    g_assert_cmpint(line_height(tab, 33), >, one);
    gtk_widget_set_margin_end(tab->page, 0);
    run_until(wrapped, &(Wrapped){ tab, 33, one, margin });

    app.settings.ruler = 300; /* past the edge */
    editor_view_apply_settings(tab);
    run_until(wrapped, &(Wrapped){ tab, 0, one, 0 });
    g_assert_cmpint(gtk_text_view_get_right_margin(view), ==, 0);

    app.settings.ruler = 20;
    editor_view_apply_settings(tab);
    run_until(wrapped, &(Wrapped){ tab, 20, one, -1 });
    g_assert_cmpint(line_height(tab, 20), >, one);
    app.settings.wrap_at_ruler = FALSE;
    editor_view_apply_settings(tab);
    run_until(wrapped, &(Wrapped){ tab, 0, one, 0 });
    g_assert_cmpint(gtk_text_view_get_right_margin(view), ==, 0);
    g_assert_cmpint(line_height(tab, 20), ==, one);
  }
  gtk_window_set_child(GTK_WINDOW(window), NULL); /* the tab keeps the page */
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(tab);
  app.settings.word_wrap = app.settings.wrap_at_ruler = FALSE;
  app.settings.ruler = ruler;
  g_string_free(text, TRUE);
}

static void line_yrange(Tab *tab, int line, int *y, int *height)
{
  GtkTextIter iter;

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, line);
  gtk_text_view_get_line_yrange(GTK_TEXT_VIEW(tab->source), &iter, y, height);
}

/* Dragging a comparison's middle with word wrap on a long file: each width change made everything
 * again from every line's layout, twice (a second per frame on 3000 lines). Now the gaps follow the
 * width once it rests, once for both sides, and the sides still line up. */
static void test_comparison_resize(void)
{
  GString *old_text = g_string_new(NULL), *new_text = g_string_new(NULL);
  GtkWidget *window = gtk_window_new(), *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);

  for (int n = 0; n < 3000; n++) {
    char *line = g_strdup_printf("  call_%d(%.*s);\n", n, (n * 37) % 110,
                                 "first_argument, second_argument, third_argument, "
                                 "fourth_argument, fifth_argument, sixth_argument, seventh_argument, eighth");
    g_string_append(old_text, line);
    g_string_append(new_text, n % 300 == 5 ? "  changed_line(with_some_more_text_here_to_wrap_it);\n" : line);
    g_free(line);
  }
  app.settings.word_wrap = TRUE;
  Tab *new_side = new_tab(new_text->str), *old_side = new_tab(old_text->str);
  editor_view_apply_settings(new_side);
  editor_view_apply_settings(old_side);
  gtk_paned_set_start_child(GTK_PANED(paned), new_side->page);
  gtk_paned_set_end_child(GTK_PANED(paned), old_side->page);
  gtk_window_set_default_size(GTK_WINDOW(window), 1000, 600);
  gtk_window_set_child(GTK_WINDOW(window), paned);
  gtk_window_present(GTK_WINDOW(window));
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !gtk_widget_get_mapped(GTK_WIDGET(new_side->source)) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, TRUE);
  diff_gutter_pair(new_side, old_side);
  run_for(500);
  if (!gtk_widget_get_mapped(GTK_WIDGET(new_side->source))) {
    g_test_skip("the window was not shown");
  } else {
    DiffGutter *ng = new_side->view->diff, *og = old_side->view->diff;
    int new_width = ng->wrap_width, old_width = og->wrap_width;
    for (int step = 1; step <= 10; step++) { /* dragged: nothing is made again meanwhile */
      int width = gtk_widget_get_width(GTK_WIDGET(new_side->source));
      gtk_paned_set_position(GTK_PANED(paned), gtk_paned_get_position(GTK_PANED(paned)) - 15);
      for (gint64 until = g_get_monotonic_time() + G_USEC_PER_SEC;
           gtk_widget_get_width(GTK_WIDGET(new_side->source)) == width && g_get_monotonic_time() < until;)
        g_main_context_iteration(NULL, FALSE);
      diff_gutter_check_width(new_side);
      diff_gutter_check_width(old_side);
      if (ng->wrap_width != wrap_width(GTK_TEXT_VIEW(new_side->source))) /* a slow step may have let it rest */
        g_assert_cmpuint(ng->relayout_id, !=, 0); /* not made again at once: when the width rests */
      g_assert_cmpuint(og->relayout_id, ==, 0);   /* once, for both sides, on the new one */
    }
    run_for(RESIZE_MS + 400); /* it rests */
    g_assert_cmpint(ng->wrap_width, <, new_width);
    g_assert_cmpint(og->wrap_width, >, old_width);
    for (int line = 5; line < 3000; line += 300) { /* the sides line up at each change, laid out for real */
      int new_y, old_y, height;
      GtkAdjustment *vertical = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(new_side->source));
      line_yrange(new_side, line, &new_y, &height);
      gtk_adjustment_set_value(vertical, new_y);
      /* Until both views have laid out the lines shown (every line is shown and wraps: slow under
       * a sanitizer), their places are estimates. */
      for (gint64 until = g_get_monotonic_time() + time_scale() * G_USEC_PER_SEC;;) {
        run_for(30);
        line_yrange(new_side, line, &new_y, &height);
        line_yrange(old_side, line, &old_y, &height);
        if (new_y == old_y || g_get_monotonic_time() > until)
          break;
      }
      g_assert_cmpint(new_y, ==, old_y);
    }
  }
  gtk_window_set_child(GTK_WINDOW(window), NULL);
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(old_side);
  free_tab(new_side);
  app.settings.word_wrap = FALSE;
  g_string_free(old_text, TRUE);
  g_string_free(new_text, TRUE);
}

static void cursor_to_line(Tab *tab, int line)
{
  GtkTextIter at;

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &at, line);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &at);
}

/* The excerpt of tab's comparison (0: the new side's, 1: the old side's), or NULL. */
static Tab *excerpt_of(Tab *new_side, int side)
{
  Tab *left = new_side->compare.folded;

  return left && side ? left->compare.old_side : left;
}

/* A comparison shows its changes with three lines around each: in place of both sides, an excerpt
 * of each (read-only), numbered as in the file, with a row standing for each stretch of unchanged
 * lines left out (but the last line), the sides lined up. The toggle, a side's cursor moving or
 * typing in an excerpt shows the sides again. Hiding the lines in the sides' own views made each
 * frame walk them all: scrolling a long file's comparison stuttered. */
static void test_comparison_folds(void)
{
  GString *old_text = g_string_new(NULL), *new_text = g_string_new(NULL);
  GtkWidget *window = gtk_window_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  int row_px;

  for (int n = 0; n < 30; n++) {
    g_string_append_printf(old_text, "l%d\n", n);
    g_string_append_printf(new_text, n == 15 ? "changed\n" : "l%d\n", n);
  }
  Tab *new_side = new_tab(new_text->str), *old_side = new_tab(old_text->str);
  diff_gutter_pair(new_side, old_side);
  Tab *left = excerpt_of(new_side, 0), *right = excerpt_of(new_side, 1);
  g_assert_nonnull(left);
  g_assert_nonnull(right);
  g_assert_true(left->view->readonly && right->view->readonly);
  assert_text(left, "l12\nl13\nl14\nchanged\nl16\nl17\nl18\nl29\n");
  assert_text(right, "l12\nl13\nl14\nl15\nl16\nl17\nl18\nl29\n");
  g_assert_cmpint(diff_gutter_whole_line(left, 0), ==, 12);
  g_assert_cmpint(diff_gutter_whole_line(right, 7), ==, 29);
  g_assert_cmpint(diff_gutter_whole_line(left, 8), ==, 30); /* the empty line after the last break */
  g_assert_cmpint(diff_gutter_whole_line(new_side, 8), ==, 8);
  g_assert_true(diff_gutter_whole(left) == new_side);
  g_assert_true(diff_gutter_line_changed(left, 3));
  g_assert_true(diff_gutter_line_changed(right, 3));
  g_assert_false(diff_gutter_line_changed(left, 2));
  g_assert_cmpint(diff_gutter_line_folded(left, 0, &row_px), ==, 12);
  g_assert_cmpint(row_px, >, 0);
  g_assert_cmpint(diff_gutter_line_folded(right, 7, &row_px), ==, 10);
  g_assert_cmpint(diff_gutter_line_folded(left, 1, &row_px), ==, 0);
  g_assert_cmpint(diff_gutter_line_folded(new_side, 12, &row_px), ==, 0); /* the sides hide nothing */

  /* Laid out: the rows stand above their lines, the excerpts lined up. */
  gtk_box_append(GTK_BOX(box), left->page);
  gtk_box_append(GTK_BOX(box), right->page);
  gtk_window_set_default_size(GTK_WINDOW(window), 800, 600);
  gtk_window_set_child(GTK_WINDOW(window), box);
  gtk_window_present(GTK_WINDOW(window));
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !gtk_widget_get_mapped(GTK_WIDGET(left->source)) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, TRUE);
  run_for(400); /* the marks are made again too: the excerpts stay */
  g_assert_true(excerpt_of(new_side, 0) == left);
  if (gtk_widget_get_mapped(GTK_WIDGET(left->source))) {
    int y, height, line_px, left_y, right_y;
    diff_gutter_line_folded(left, 0, &row_px);
    line_yrange(left, 1, &y, &line_px);
    line_yrange(left, 0, &y, &height);
    g_assert_cmpint(y, ==, 0);
    g_assert_cmpint(height, ==, row_px + line_px);
    line_yrange(left, 3, &left_y, &height);
    line_yrange(right, 3, &right_y, &height);
    g_assert_cmpint(left_y, ==, row_px + 3 * line_px);
    g_assert_cmpint(right_y, ==, left_y);
    line_yrange(left, 7, &left_y, &height);
    line_yrange(right, 7, &right_y, &height);
    g_assert_cmpint(left_y, ==, row_px + 7 * line_px); /* its row starts there */
    g_assert_cmpint(right_y, ==, left_y);
  }

  diff_gutter_toggle_unchanged(old_side); /* either side's tab */
  g_assert_null(new_side->compare.folded);
  diff_gutter_toggle_unchanged(new_side);
  g_assert_nonnull(excerpt_of(new_side, 0));
  cursor_to_line(old_side, 3); /* a side's cursor moves: the sides show */
  g_assert_null(new_side->compare.folded);

  /* Typing in an excerpt types in the new side, where its cursor is. */
  diff_gutter_toggle_unchanged(new_side);
  g_assert_nonnull(excerpt_of(new_side, 0));
  cursor_to_line(excerpt_of(new_side, 0), 3);
  on_excerpt_key(NULL, GDK_KEY_x, 0, 0, excerpt_of(new_side, 0)->view->diff);
  g_assert_null(new_side->compare.folded);
  GtkTextIter start, end;
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(new_side->buffer), &start, 15);
  end = start;
  gtk_text_iter_forward_to_line_end(&end);
  char *line = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(new_side->buffer), &start, &end, FALSE);
  g_assert_cmpstr(line, ==, "xchanged");
  g_free(line);

  diff_gutter_toggle_unchanged(new_side);
  diff_gutter_pair(new_side, NULL); /* no comparison: no excerpts */
  g_assert_null(new_side->compare.folded);
  diff_gutter_toggle_unchanged(new_side);
  g_assert_null(new_side->compare.folded);
  gtk_window_set_child(GTK_WINDOW(window), NULL);
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(old_side);
  free_tab(new_side);
  g_string_free(old_text, TRUE);
  g_string_free(new_text, TRUE);
}

/* Folding ---------------------------------------------------------------------------------- */

static void place_cursor(Tab *tab, int line)
{
  GtkTextIter at;

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &at, line);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &at);
}

/* "h" for each folded-away line, "." for each shown one: "..hh.". */
static char *hidden_lines(Tab *tab)
{
  GString *out = g_string_new(NULL);

  for (int line = 0; line < gtk_text_buffer_get_line_count(GTK_TEXT_BUFFER(tab->buffer)); line++)
    g_string_append_c(out, line_hidden(tab->view->folding, line) ? 'h' : '.');
  return g_string_free(out, FALSE);
}

static void assert_hidden(Tab *tab, const char *want)
{
  char *now = hidden_lines(tab);

  g_assert_cmpstr(now, ==, want);
  g_free(now);
}

/* The cursor's line number is drawn bright: the line numbers follow the cursor to another line, by a
 * click or by typing, without the pointer going over the gutter. */
static void test_line_number_follows_cursor(void)
{
  Tab *tab = new_tab("a\nb\nc\nd\n");
  Folding *f = tab->view->folding;
  GtkTextIter end;

  place_cursor(tab, 2);
  g_assert_cmpint(f->bright_line, ==, 2);
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &end,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &end, "\n", -1);
  g_assert_cmpint(f->bright_line, ==, 3);
  free_tab(tab);
}

/* A block folds to its head and closing line, the head of an Allman block being the line above its
 * brace; the cursor going into it unfolds it, and so does deleting its brace. */
static void test_folding(void)
{
  Tab *tab = new_tab("void f()\n{\n  a();\n}\nint g() {\n  if (x) {\n    y();\n  }\n}\n");
  Folding *f = tab->view->folding;

  g_assert_nonnull(block_at(tab, 0));
  g_assert_null(block_at(tab, 1)); /* f's arrow is on its head, "void f()" */
  toggle(f, 0);
  assert_hidden(tab, ".hh.......");
  toggle(f, 0);
  assert_hidden(tab, "..........");

  place_cursor(tab, 6); /* in the if */
  fold_at_cursor(tab);
  assert_hidden(tab, "......h...");
  place_cursor(tab, 6); /* into it: it opens */
  assert_hidden(tab, "..........");

  fold_all(tab);
  assert_hidden(tab, ".hh..hhh..");
  unfold_all(tab);
  assert_hidden(tab, "..........");

  /* g's brace goes: its fold opens a moment later. */
  toggle(f, 4);
  assert_hidden(tab, ".....hhh..");
  GtkTextIter brace, after;
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &brace, 4, 8);
  after = brace;
  gtk_text_iter_forward_char(&after);
  gtk_text_buffer_delete(GTK_TEXT_BUFFER(tab->buffer), &brace, &after);
  tab->view->changes++; /* editor.c counts them in t-code */
  run_for(CHECK_MS + 200);
  assert_hidden(tab, "..........");
  free_tab(tab);
}

/* Sticky scroll: the heads of the blocks around the top line stay at the top, outermost first;
 * multi-line headers show all of their lines; a click on one goes to it; the setting turns them off. */
static void test_sticky(void)
{
  GString *text = g_string_new("namespace app {\nstatic int f(int a,\n             int b)\n{\n  for (;;) {\n");
  GtkWidget *window = gtk_window_new();
  Tab *tab;

  for (int i = 0; i < 300; i++)
    g_string_append_printf(text, "    step(%d);\n", i);
  g_string_append(text, "  }\n}\n}\n");
  app.settings.sticky_scroll = TRUE;
  tab = new_tab(text->str);
  gtk_window_set_default_size(GTK_WINDOW(window), 600, 300);
  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !gtk_widget_get_mapped(GTK_WIDGET(tab->source)) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, TRUE);
  run_for(300);
  if (!gtk_widget_get_mapped(GTK_WIDGET(tab->source))) {
    g_test_skip("the window was not shown");
  } else {
    Sticky *st = tab->view->sticky;
    GtkAdjustment *vertical = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(tab->source));
    g_assert_cmpint(st->count, ==, 0); /* at the top: nothing is above */
    gtk_adjustment_set_value(vertical, 100 * st->row);
    run_for(200);
    g_assert_cmpint(st->count, ==, 4);
    g_assert_cmpint(st->lines[0], ==, 0); /* namespace app { */
    g_assert_cmpint(st->lines[1], ==, 1); /* static int f(int a, */
    g_assert_cmpint(st->lines[2], ==, 2); /*              int b) */
    g_assert_cmpint(st->lines[3], ==, 4); /* for (;;) { */
    g_assert_true(gtk_widget_get_visible(st->area));

    on_sticky_click(NULL, 1, 10, st->row * 1.5, st); /* the second one */
    run_for(200);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &cursor,
                                     gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
    g_assert_cmpint(gtk_text_iter_get_line(&cursor), ==, 1);

    gtk_adjustment_set_value(vertical, 100 * st->row);
    app.settings.sticky_scroll = FALSE;
    editor_view_apply_settings(tab);
    run_for(200);
    g_assert_cmpint(st->count, ==, 0);
    g_assert_false(gtk_widget_get_visible(st->area));
  }
  gtk_window_set_child(GTK_WINDOW(window), NULL); /* the tab keeps the page */
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(tab);
  g_string_free(text, TRUE);
}

/* The minimap's width. */
static int map_width(Tab *tab)
{
  int minimum, natural;

  gtk_widget_measure(tab->view->map, GTK_ORIENTATION_HORIZONTAL, -1, &minimum, &natural, NULL, NULL);
  return natural;
}

/* The ruler: our own line after the chosen column (GtkSourceView's right margin moves on the
 * cursor's line), none at 0; the minimap, which follows that right margin, keeps its width. */
static void test_ruler(void)
{
  Tab *tab = new_tab("int a;\n");
  TcodeView *view = TCODE_VIEW(tab->source);
  GdkRectangle start;
  GtkTextIter iter;
  int width;

  app.settings.minimap = TRUE; /* a hidden one measures 0 */
  app.settings.ruler = 0;
  editor_view_apply_settings(tab);
  width = map_width(tab);
  g_assert_cmpfloat(ruler_x(view), <, 0);

  app.settings.ruler = 20;
  editor_view_apply_settings(tab);
  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(tab->buffer), &iter);
  gtk_text_view_get_iter_location(GTK_TEXT_VIEW(view), &iter, &start);
  g_assert_cmpfloat_with_epsilon(ruler_x(view), start.x + 20 * char_width(view), 1e-9);
  g_assert_cmpfloat(char_width(view), >, 0);
  g_assert_false(gtk_source_view_get_show_right_margin(tab->source));
  g_assert_cmpint(map_width(tab), ==, width);
  app.settings.ruler = 0;
  free_tab(tab);
}

/* The indentation in use: the settings, then the file's own, the config files, the project's
 * choice; a Makefile keeps tabs. */
static void test_indent_order(void)
{
  Tab *tab = new_tab("int a;\n");
  EditorView *v = tab->view;

  editor_view_apply_settings(tab);
  g_assert_false(v->tabs);
  g_assert_cmpint(v->width, ==, 4);
  g_assert_cmpstr(v->indent_from, ==, "Settings");

  v->own_indent = TRUE;
  v->own_tabs = FALSE;
  v->own_width = 2;
  editor_view_apply_settings(tab);
  g_assert_cmpint(v->width, ==, 2);

  v->config = (IndentStyle){ 1, 0 }; /* .editorconfig says tabs only: the file's width stays */
  v->config_from = ".editorconfig";
  editor_view_apply_settings(tab);
  g_assert_true(v->tabs);
  g_assert_cmpint(v->width, ==, 2);
  g_assert_cmpstr(v->indent_from, ==, ".editorconfig");
  g_assert_false(gtk_source_view_get_insert_spaces_instead_of_tabs(tab->source));

  app.project.indent.tabs = FALSE;
  app.project.indent.width = 8;
  editor_view_apply_settings(tab);
  g_assert_false(v->tabs);
  g_assert_cmpint(gtk_source_view_get_tab_width(tab->source), ==, 8);
  g_assert_true(gtk_source_view_get_insert_spaces_instead_of_tabs(tab->source));

  gtk_source_buffer_set_language(
      tab->buffer, gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), "makefile"));
  editor_view_apply_settings(tab);
  g_assert_true(v->tabs);
  g_assert_cmpint(v->width, ==, 8);

  app.project.indent.width = 0;
  free_tab(tab);
}

/* The breakpoints in path as "3,5 if i == 2" ("" for none). */
static char *breakpoints_of(const char *path)
{
  GArray *list = breakpoints_in(&app, path);
  GString *text = g_string_new("");

  for (guint i = 0; list && i < list->len; i++) {
    Breakpoint *b = &g_array_index(list, Breakpoint, i);
    g_string_append_printf(text, "%s%d", i ? "," : "", b->line);
    if (b->condition)
      g_string_append_printf(text, " if %s", b->condition);
    if (b->log)
      g_string_append_printf(text, " log %s", b->log);
  }
  return g_string_free(text, FALSE);
}

static void assert_breakpoints(const char *expected)
{
  char *lines = breakpoints_of("/test/a.c");

  g_assert_cmpstr(lines, ==, expected);
  g_free(lines);
}

/* Inserts text at the start (column 0) or the end of line (0-based). */
static void insert_at_line(Tab *tab, int line, gboolean at_end, const char *text)
{
  GtkTextIter at;

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &at, line);
  if (at_end)
    gtk_text_iter_forward_to_line_end(&at);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &at, text, -1);
}

/* A breakpoint moves with its line's text, two that come onto one line become one, and the table
 * every file's breakpoints are kept in follows. */
static void test_breakpoints(void)
{
  Tab *tab = new_tab("int a;\nint b;\nint c;\nint d;\n");

  breakpoint_toggle(tab, 1);
  breakpoint_toggle(tab, 3);
  assert_breakpoints("2,4");
  insert_at_line(tab, 1, FALSE, "\n"); /* Enter at the start of line 2: it goes down with its text */
  assert_breakpoints("3,5");
  insert_at_line(tab, 2, TRUE, "\n"); /* Enter at its end: it stays */
  assert_breakpoints("3,6");
  breakpoint_toggle(tab, 2); /* off again */
  assert_breakpoints("6");
  breakpoint_toggle(tab, 4);
  assert_breakpoints("5,6");
  GtkTextIter start, end; /* the line break between 5 and 6 goes: one breakpoint is left */
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, 4);
  gtk_text_iter_forward_to_line_end(&start);
  end = start;
  gtk_text_iter_forward_char(&end);
  gtk_text_buffer_delete(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  assert_breakpoints("5");
  breakpoint_toggle(tab, 4);
  assert_breakpoints("");
  g_assert_null(breakpoints_in(&app, "/test/a.c"));
  free_tab(tab);
}

/* The session keeps them as "line:path"; a file's breakpoints come back when it is opened (loaded). */
static void test_breakpoints_saved(void)
{
  Tab *tab = new_tab("one\ntwo\nthree\n");
  char **saved;

  char **conditions = NULL, **logs = NULL;

  breakpoint_toggle(tab, 2);
  breakpoint_set_condition(tab, 0, "i == 2");
  breakpoint_set_log(tab, 2, "n = {n}");
  saved = breakpoints_save(&app, &conditions, &logs);
  g_assert_cmpstrv(saved, ((const char *[]){ "1:/test/a.c", "3:/test/a.c", NULL }));
  g_assert_cmpstrv(conditions, ((const char *[]){ "i == 2", "", NULL }));
  g_assert_cmpstrv(logs, ((const char *[]){ "", "n = {n}", NULL }));
  g_strfreev(conditions);
  g_strfreev(logs);
  breakpoints_remove_all(&app);
  assert_breakpoints("");
  g_assert_null(breakpoints_save(&app, &conditions, &logs));
  g_strfreev(conditions);
  g_strfreev(logs);
  free_tab(tab);

  char *again[] = { "2:/test/a.c", "1:/test/a.c", "x:/test/a.c", "4:relative.c", NULL };
  char *ifs[] = { "", "n > 1", "", "", NULL };
  char *prints[] = { "x {x}", "", NULL }; /* shorter: the rest have none */
  breakpoints_restore(&app, again, ifs, prints);
  assert_breakpoints("1 if n > 1,2 log x {x}");
  tab = new_tab("one\ntwo\nthree\n");
  breakpoints_loaded(tab); /* as editor.c does once the file is in */
  GSList *marks = marks_on(tab, 1);
  g_assert_nonnull(marks);
  g_slist_free(marks);
  g_assert_cmpstr(breakpoint_condition(tab, 0), ==, "n > 1");
  insert_at_line(tab, 0, FALSE, "zero\n");
  assert_breakpoints("2 if n > 1,3 log x {x}"); /* the condition and the log go with their line */
  breakpoints_remove_all(&app);
  g_strfreev(saved);
  free_tab(tab);
}

/* A condition is set on a line with no breakpoint (one is made) or taken off (it stays, stopping
 * always); the debugger moves one to the line it really stops at, or takes one away, also in a file
 * that is not open. */
static void test_breakpoint_conditions(void)
{
  Tab *tab = new_tab("int a;\nint b;\nint c;\n");

  breakpoint_set_condition(tab, 1, "a > 0");
  assert_breakpoints("2 if a > 0");
  breakpoint_set_log(tab, 1, "a = {a}"); /* a logpoint keeps its condition */
  assert_breakpoints("2 if a > 0 log a = {a}");
  g_assert_cmpstr(breakpoint_log(tab, 1), ==, "a = {a}");
  breakpoint_set_condition(tab, 1, NULL);
  assert_breakpoints("2 log a = {a}");
  breakpoint_set_log(tab, 1, NULL);
  assert_breakpoints("2");
  g_assert_null(breakpoint_log(tab, 1));
  breakpoint_set_condition(tab, 1, "a > 0");
  breakpoint_set_condition(tab, 1, NULL);
  assert_breakpoints("2");
  g_assert_null(breakpoint_condition(tab, 1));
  breakpoint_toggle(tab, 1);
  assert_breakpoints("");
  free_tab(tab);

  char *saved[] = { "3:/test/b.c", "5:/test/b.c", NULL };
  char *ifs[] = { "x", "", NULL };
  breakpoints_restore(&app, saved, ifs, NULL);
  breakpoint_move(&app, "/test/b.c", 3, 4); /* gdb: line 3 has no code, it stops at 4 */
  char *now = breakpoints_of("/test/b.c");
  g_assert_cmpstr(now, ==, "4 if x,5");
  g_free(now);
  breakpoint_move(&app, "/test/b.c", 4, 5); /* onto another one: one is left */
  now = breakpoints_of("/test/b.c");
  g_assert_cmpstr(now, ==, "5");
  g_free(now);
  breakpoint_remove(&app, "/test/b.c", 5);
  g_assert_null(breakpoints_in(&app, "/test/b.c"));
}

/* The line the program stopped at is marked once the file is in; read-only old versions take no
 * breakpoints. */
static void test_breakpoints_stop(void)
{
  Tab *tab = new_tab("one\ntwo\nthree\n");

  app.debug.stop_path = g_strdup("/test/a.c");
  app.debug.stop_line = 2;
  breakpoints_loaded(tab);
  g_assert_cmpint(stop_line(tab), ==, 1);
  insert_at_line(tab, 0, FALSE, "zero\n"); /* it moves with the text */
  g_assert_cmpint(stop_line(tab), ==, 2);
  breakpoints_show_stop(&app, NULL, 0); /* running again: no tab gets it (none is in a group here) */
  g_assert_null(app.debug.stop_path);
  breakpoints_loaded(tab);
  g_assert_cmpint(stop_line(tab), ==, -1);

  tab->view->readonly = TRUE;
  breakpoint_toggle(tab, 0);
  assert_breakpoints("");
  free_tab(tab);
}

static void on_primary_read(GObject *source, GAsyncResult *result, gpointer data)
{
  char **out = data;
  *out = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, NULL);
}

static char *read_primary(GdkClipboard *primary)
{
  char *out = NULL;
  gdk_clipboard_read_text_async(primary, NULL, on_primary_read, &out);
  for (gint64 until = g_get_monotonic_time() + 2 * G_USEC_PER_SEC; !out && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, TRUE);
  return out;
}

static gboolean has_content(gconstpointer clipboard)
{
  return gdk_clipboard_get_content((GdkClipboard *)clipboard) != NULL;
}

static gboolean has_pasted(gconstpointer buffer)
{
  return gtk_text_buffer_get_char_count((GtkTextBuffer *)buffer) > (int)strlen("alpha beta gamma\n");
}

/* Primary selection: selecting text publishes a static copy to the primary clipboard, and clicking
 * elsewhere (collapsing the selection) does not clear it so middle-click paste keeps working. */
static void test_primary_selection(void)
{
  GtkWidget *window = gtk_window_new();
  Tab *tab = new_tab("alpha beta gamma\n");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter a, b;

  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  run_for(50);

  GdkClipboard *primary = gtk_widget_get_primary_clipboard(GTK_WIDGET(tab->source));
  g_assert_nonnull(primary);

  /* Select "beta": the selection must stay intact (not be cleared by clipboard ownership change). */
  gtk_text_buffer_get_iter_at_offset(buffer, &a, 6);
  gtk_text_buffer_get_iter_at_offset(buffer, &b, 10);
  gtk_text_buffer_select_range(buffer, &a, &b);
  run_for(20);
  g_assert_true(gtk_text_buffer_get_has_selection(buffer));

  /* Collapse the selection by moving the cursor elsewhere multiple times. */
  gtk_text_buffer_get_iter_at_offset(buffer, &a, 0);
  gtk_text_buffer_place_cursor(buffer, &a);
  gtk_text_buffer_get_iter_at_offset(buffer, &a, 16);
  gtk_text_buffer_place_cursor(buffer, &a);
  g_assert_false(gtk_text_buffer_get_has_selection(buffer));

  run_until(has_content, primary); /* published a moment later */

  /* The primary clipboard still holds "beta" and pasting from it inserts "beta". */
  char *text = read_primary(primary);
  g_assert_cmpstr(text, ==, "beta");
  g_free(text);

  gtk_text_buffer_paste_clipboard(buffer, primary, &a, TRUE);
  run_until(has_pasted, buffer);
  gtk_text_buffer_get_bounds(buffer, &a, &b);
  char *all = gtk_text_buffer_get_text(buffer, &a, &b, FALSE);
  g_assert_cmpstr(all, ==, "alpha beta gammabeta\n");
  g_free(all);

  gtk_window_set_child(GTK_WINDOW(window), NULL);
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(tab);
}

int main(int argc, char **argv)
{
  int status;

  g_test_init(&argc, &argv, NULL);
  ignore_gtk_noise();
  start_broadway();
  if (!gtk_init_check()) {
    g_test_skip("no display");
    return g_test_run();
  }
  gtk_source_init();
  app.settings.tab_size = 4;
  app.settings.tabs_to_spaces = TRUE;
  app.settings.font_scale = 1.0;
  app.paths.styles = g_canonicalize_filename("styles", NULL); /* run from the repository (make test) */
  g_test_add_func("/editing/comment-lines", test_comment_lines);
  g_test_add_func("/editing/breakpoints", test_breakpoints);
  g_test_add_func("/editing/breakpoints-saved", test_breakpoints_saved);
  g_test_add_func("/editing/breakpoints-stop", test_breakpoints_stop);
  g_test_add_func("/editing/breakpoint-conditions", test_breakpoint_conditions);
  g_test_add_func("/editing/enter-after-open", test_enter_after_open);
  g_test_add_func("/editing/enter-in-block-comment", test_enter_in_block_comment);
  g_test_add_func("/editing/double-click", test_double_click);
  g_test_add_func("/editing/occurrences", test_occurrences);
  g_test_add_func("/editing/strip-follows-map", test_strip_follows_map);
  g_test_add_func("/editing/indent-order", test_indent_order);
  g_test_add_func("/editing/comment-indented", test_comment_indented);
  g_test_add_func("/editing/block-comment", test_block_comment);
  g_test_add_func("/editing/toggle-block-comment", test_toggle_block_comment);
  g_test_add_func("/editing/duplicate", test_duplicate);
  g_test_add_func("/editing/delete-line", test_delete_line);
  g_test_add_func("/editing/undo-redo", test_undo_redo);
  g_test_add_func("/editing/brackets", test_brackets);
  g_test_add_func("/editing/closer-not-ours", test_closer_not_ours);
  g_test_add_func("/editing/no-pair-unicode", test_no_pair_unicode);
  g_test_add_func("/editing/no-pair", test_no_pair);
  g_test_add_func("/editing/backspace-pair", test_backspace_pair);
  g_test_add_func("/editing/wrap-selection", test_wrap_selection);
  g_test_add_func("/editing/enter-between-braces", test_enter_between_braces);
  g_test_add_func("/editing/outdent-brace", test_outdent_brace);
  g_test_add_func("/editing/no-pair-in-comment", test_no_pair_in_comment);
  g_test_add_func("/editing/snippet-tab", test_snippet_tab);
  g_test_add_func("/find/next-previous", test_find);
  g_test_add_func("/find/replace", test_replace);
  g_test_add_func("/find/narrow", test_find_narrow);
  g_test_add_func("/find/selection", test_find_selection);
  g_test_add_func("/find/again", test_find_again);
  g_test_add_func("/find/option", test_find_option);
  g_test_add_func("/find/big-file", test_find_big_file);
  g_test_add_func("/diff-gutter/marks", test_diff_gutter);
  g_test_add_func("/diff-gutter/waits", test_gutter_waits);
  g_test_add_func("/diff-gutter/trailing-newline", test_trailing_newline);
  g_test_add_func("/diff-gutter/comparison-gaps", test_comparison_gaps);
  g_test_add_func("/diff-gutter/comparison-folds", test_comparison_folds);
  g_test_add_func("/diff-gutter/comparison-resize", test_comparison_resize);
  g_test_add_func("/diff-gutter/wrapped-heights", test_wrapped_heights);
  g_test_add_func("/view/wrap-at-ruler", test_wrap_at_ruler);
  g_test_add_func("/folding/fold-unfold", test_folding);
  g_test_add_func("/folding/line-number-follows-cursor", test_line_number_follows_cursor);
  g_test_add_func("/sticky/heads", test_sticky);
  g_test_add_func("/settings/ruler", test_ruler);
  g_test_add_func("/guides/brackets", test_guide_brackets);
  g_test_add_func("/guides/pair", test_guide_pair);
  g_test_add_func("/guides/pair-in-comment", test_guide_pair_in_comment);
  g_test_add_func("/guides/pair-utf8", test_guide_pair_utf8);
  g_test_add_func("/guides/pair-big-file", test_guide_pair_big_file);
  g_test_add_func("/guides/blank-lines", test_guide_blank_lines);
  g_test_add_func("/guides/indent-dots", test_indent_dots);
  g_test_add_func("/signature/outlived", test_signature_outlived);
  g_test_add_func("/editing/line-blame", test_line_blame);
  g_test_add_func("/editing/blame-summary", test_blame_summary);
  g_test_add_func("/editing/multi-undo-word", test_multi_undo_word);
  g_test_add_func("/editing/conflicts", test_conflicts);
  g_test_add_func("/editing/breadcrumbs-no-width", test_breadcrumbs_no_width);
  g_test_add_func("/editing/conflicts-none", test_conflicts_none);
  g_test_add_func("/multicursor/add-next", test_multi_add_next);
  g_test_add_func("/multicursor/select-all", test_multi_select_all);
  g_test_add_func("/multicursor/lines", test_multi_lines);
  g_test_add_func("/multicursor/box", test_multi_box);
  g_test_add_func("/snippets/builtin", test_snippets_builtin);
  g_test_add_func("/snippets/user", test_snippets_user);
  g_test_add_func("/editing/primary-selection", test_primary_selection);
  status = g_test_run();
  stop_broadway();
  return status;
}
