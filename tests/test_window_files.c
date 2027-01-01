#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: files and projects: saving, recovery journals, files moved or changed by other programs, closing with
 * unsaved text, the session, trusted folders, switching projects, files opened without one
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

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

static gboolean in_conflict(gconstpointer tab)
{
  return editor_in_conflict((Tab *)tab);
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
 * the current editor; a small one keeps its minimap and hides the label. (.txt: no language server reads
 * it too.) */
static void test_large_file(void)
{
  char *big = g_build_filename(app.project.root, "large.txt", NULL),
       *small = g_build_filename(app.project.root, "small.txt", NULL);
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
  for (int i = 0; i < 4 && !loaded(tab); i++) /* 70 ms; half a minute when six programs share a core */
    run_until(loaded, tab);
  g_assert_true(loaded(tab));
  g_assert_true(tab->view->large);
  g_assert_false(gtk_widget_get_visible(tab->view->map));
  g_assert_true(gtk_widget_get_visible(GTK_WIDGET(app.status.large)));

  open_file(&app, small);
  other = find_tab(&app, TAB_EDITOR, small);
  assert_soon(loaded, other);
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

static void went_on(App *t G_GNUC_UNUSED, const char *arg)
{
  g_assert_cmpstr(arg, ==, "arg");
  runs++;
}

static gboolean has_run(gconstpointer data G_GNUC_UNUSED)
{
  return runs > 0;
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

  assert_soon(shell_ready, NULL);
  assert_soon(shell_runs, NULL);
  runs = 0;
  before_leaving(&app, "Close?", "Close", went_on, "arg"); /* at the prompt: no question */
  g_assert_cmpint(runs, ==, 1);

  run_in_shell(&app, command);
  assert_soon(shell_runs, name);
  runs = 0;
  before_leaving(&app, "Close?", "Close", went_on, "arg");
  assert_soon(asks, NULL);
  g_signal_emit_by_name(alert(), "response", 0);
  run_for(50);
  g_assert_cmpint(runs, ==, 0);
  g_assert_true(shell_runs(name));
  before_leaving(&app, "Close?", "Close", went_on, "arg");
  assert_soon(asks, NULL);
  g_signal_emit_by_name(alert(), "response", 1);
  assert_soon(has_run, NULL);
  shell_type(app.shell.term, "\x03", 1);
  assert_soon(shell_runs, NULL);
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
  /* (no exec: the shell keeps its output open, or t-code takes the server for gone) */
  char *body = g_strdup_printf("#!/bin/sh\ntouch '%s'\ncat >/dev/null\n", marker);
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

static void add_tests(void)
{
  g_test_add_func("/window/save-keeps-format", test_save_keeps_format);
  g_test_add_func("/window/save-binary-refused", test_save_binary_refused);
  g_test_add_func("/window/recovery-bar-keeps-journal", test_recovery_bar_keeps_journal);
  g_test_add_func("/window/commit-message-kept", test_commit_message_kept);
  g_test_add_func("/window/trust-bar", test_trust_bar);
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
  g_test_add_func("/window/update-check-now", test_update_check_now);
  g_test_add_func("/window/memory-dump", test_memory_dump);
  g_test_add_func("/window/no-lsp", test_no_lsp);
  g_test_add_func("/window/status-problems-click", test_status_problems_click);
  g_test_add_func("/window/lsp-installed-while-open", test_lsp_installed_while_open);
  g_test_add_func("/window/outline", test_outline);
  g_test_add_func("/window/project-switch-clears-state", test_project_switch_clears_state);
  g_test_add_func("/window/switch-source-header", test_switch_source_header);
  g_test_add_func("/window/files-only", test_files_only);
  g_test_add_func("/window/recent-last-closed", test_recent_last_closed);
  g_test_add_func("/window/no-lsp-gone-while-opening", test_no_lsp_gone_while_opening);
  g_test_add_func("/window/open-images", test_open_images);
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
