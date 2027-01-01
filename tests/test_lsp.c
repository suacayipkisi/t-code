/*
 * Tests for the language server client (src/lsp/client/client.c) with real editors. The server is this
 * program run with --fake-server (fake_server.h), so the tests see whether the editor and the server
 * agree.
 */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <glib/gstdio.h>

#define TRIM_CHECK_SECONDS 1
#define TRIM_QUIET_SECONDS 0
#define HIDDEN_CHECK_SECONDS 1
#define FLUSH_MS 2
#define PULL_MS 2
/* The fake server is this program: Windows has no /proc/self/exe, so there it goes by its name, its
 * folder first on PATH (main). */
#ifdef G_OS_WIN32
#define SELF_EXE "test-lsp"
#define SELF_NAME "test-lsp"
#else
#define SELF_EXE "/proc/self/exe"
#define SELF_NAME "exe"
#endif
#define SERVER_ARGV SELF_EXE, "--fake-server",
/* The temporary folder: Windows' is MSYS2's /tmp, its path from the Makefile. */
#ifndef TEST_TMP
#define TEST_TMP "/tmp"
#define TEST_TMP_URI "file:///tmp"
#endif

#include "application/i18n.h"
#include "editor_page.h"
#include "util.h"
#include "widgets.h"
#include "fake_server.h"
#include "plugins/plugins.h"

/* The bytes the heap holds in use, its free memory given back first. Windows': the blocks of UCRT's
 * heap. */
static size_t heap_used(void)
{
#ifdef G_OS_WIN32
  _HEAPINFO entry = { 0 };
  size_t used = 0;

  _heapmin();
  while (_heapwalk(&entry) == _HEAPOK)
    if (entry._useflag == _USEDENTRY)
      used += entry._size;
  return used;
#else
  malloc_trim(0);
  return mallinfo2().uordblks;
#endif
}

/* Editors ------------------------------------------------------------------------------------ */

static App app;

/* What editor.c does in t-code: every change is counted (an answer about older text is dropped). */
static void count_change(GtkTextBuffer *buffer G_GNUC_UNUSED, Tab *tab)
{
  tab->view->changes++;
}

static Tab *new_tab(const char *path, const char *text)
{
  Tab *tab = g_new0(Tab, 1);

  tab->app = &app;
  tab->kind = TAB_EDITOR;
  tab->path = g_strdup(path);
  tab->page = g_object_ref_sink(editor_page());
  editor_view_init(tab, FALSE);
  g_signal_connect(tab->buffer, "changed", G_CALLBACK(count_change), tab);
  gtk_source_buffer_set_language(
      tab->buffer, gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), "c"));
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer), text, -1);
  picker_test_tab = tab;
  return tab;
}

static void free_tab(Tab *tab)
{
  g_signal_handlers_disconnect_by_func(tab->buffer, count_change, tab);
  editor_view_free(tab->view);
  g_object_unref(tab->page);
  g_free(tab->path);
  if (picker_test_tab == tab)
    picker_test_tab = NULL;
  g_free(tab);
}

static char *text_of(Tab *tab)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
}

/* What the server last said it has: the message of the one diagnostic. */
static const char *server_text(Tab *tab)
{
  GPtrArray *list = tab->view->diagnostics;

  return list && list->len == 1 ? ((Diagnostic *)g_ptr_array_index(list, 0))->message : NULL;
}

/* Runs the main loop until the server has the editor's text (or 5 seconds pass). */
static gboolean server_agrees(Tab *tab)
{
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  gboolean same = FALSE;

  while (!same && g_get_monotonic_time() < deadline) {
    char *text = text_of(tab);
    same = g_strcmp0(server_text(tab), text) == 0;
    g_free(text);
    if (!same)
      g_main_context_iteration(NULL, TRUE);
  }
  return same;
}

static GtkTextIter iter_at(Tab *tab, int line, int offset)
{
  GtkTextIter iter;

  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &iter, line, offset);
  return iter;
}

/* Edits of every kind, checked against the server's copy after each burst. */
static void edit_and_compare(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/sync.c", "int a;\nçağrı X(\"🙂\");\n");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter start, end;
  char *at;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  /* The diagnostic is on the "X", after characters of two bytes each. */
  start = iter_at(tab, 1, 6);
  at = diagnostics_at(tab, &start, FALSE);
  g_assert_nonnull(at);
  g_free(at);

  start = iter_at(tab, 1, 0);
  gtk_text_buffer_insert(buffer, &start, "ünlü ", -1); /* typing */
  start = iter_at(tab, 1, 15);
  gtk_text_buffer_insert(buffer, &start, "🙂🙂", -1); /* after an emoji */
  g_assert_true(server_agrees(tab));

  start = iter_at(tab, 0, 0);
  end = iter_at(tab, 1, 3);
  gtk_text_buffer_delete(buffer, &start, &end); /* across lines */
  start = iter_at(tab, 0, 0);
  gtk_text_buffer_insert(buffer, &start, "a\nb\nc\n", -1); /* new lines */
  g_assert_true(server_agrees(tab));

  gtk_text_buffer_set_text(buffer, "all new X\n", -1); /* everything replaced */
  g_assert_true(server_agrees(tab));
  lsp_close(tab);
  free_tab(tab);
}

static void test_sync_utf8(void)
{
  lsp_stop(&app);
  g_setenv("FAKE_ENCODING", "utf-8", TRUE);
  edit_and_compare();
  g_assert_false(app.lsp->utf16);
}

static void test_sync_utf16(void)
{
  lsp_stop(&app);
  g_setenv("FAKE_ENCODING", "utf-16", TRUE);
  edit_and_compare();
  g_assert_true(app.lsp->utf16);
  lsp_stop(&app);
  g_setenv("FAKE_ENCODING", "utf-8", TRUE);
}

static gboolean lsp_failed(gconstpointer data G_GNUC_UNUSED)
{
  return app.lsp && app.lsp->failure && !app.lsp->ch;
}

/* A server that answers initialize with an error (typescript-language-server without a TypeScript it
 * can use) is not "starting" for ever: it did not start, the status bar says why, the log gets it, and
 * it is not started again until Restart Language Servers, which then works once it is fixed. */
static void test_initialize_error(void)
{
  lsp_stop(&app);
  g_setenv("FAKE_INIT_ERROR", "Could not find a valid TypeScript installation.", TRUE);
  g_test_expect_message(NULL, G_LOG_LEVEL_MESSAGE, "started *");
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*did not start: Could not find a valid TypeScript*");
  Tab *tab = new_tab(TEST_TMP "/t-code-test/fails.c", "int a;\n");
  lsp_open(tab);
  run_until(lsp_failed, NULL);
  g_test_assert_expected_messages();
  g_assert_true(lsp_failed(NULL));
  char *progress = lsp_progress(&app), *failure = lsp_failure(&app);
  g_assert_nonnull(strstr(progress, ": did not start"));
  g_assert_nonnull(strstr(failure, "Could not find a valid TypeScript installation."));
  g_assert_nonnull(strstr(failure, "Restart Language Servers"));
  g_free(failure);
  g_free(progress);
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo",
                  G_FILE_TEST_EXISTS)) { /* in Turkish, the server's words as they are */
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    progress = lsp_progress(&app);
    failure = lsp_failure(&app);
    g_assert_nonnull(strstr(progress, ": başlamadı"));
    g_assert_nonnull(strstr(failure, " başlamadı: "));
    g_assert_nonnull(strstr(failure, "Could not find a valid TypeScript installation."));
    g_assert_nonnull(strstr(failure, "Dil Sunucularını Yeniden Başlat"));
    g_free(failure);
    g_free(progress);
    i18n_load_file(NULL);
  }

  Tab *other = new_tab(TEST_TMP "/t-code-test/fails2.c", "int b;\n"); /* another file does not start it again */
  lsp_open(other);
  run_for(100);
  g_assert_null(app.lsp->ch);

  g_unsetenv("FAKE_INIT_ERROR"); /* fixed: a restart starts it */
  lsp_restart(&app);
  g_assert_null(app.lsp->failure);
  g_assert_null(lsp_failure(&app));
  g_assert_true(server_agrees(tab));
  g_assert_true(app.lsp->ready);
  free_tab(other);
  free_tab(tab);
}

static gboolean lsp_failed_long(void)
{
  gint64 end = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

  while (!lsp_failed(NULL) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, TRUE);
  return lsp_failed(NULL);
}

/* A server that exits as soon as it starts (rust-analyzer's rustup proxy without the component): each
 * run is in the log with what it wrote to stderr, and after the last one the status bar says it did
 * not start and why, instead of nothing. */
static void test_server_crash(void)
{
  lsp_stop(&app);
  g_setenv("FAKE_INIT_CRASH", "error: rust-analyzer is not installed for the toolchain", TRUE);
  for (int i = 0; i < MAX_CRASHES + 1; i++) {
    g_test_expect_message(NULL, G_LOG_LEVEL_MESSAGE, "started *");
    g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
                          "*exited before it started (run *; its last output:*not installed for the toolchain");
  }
  Tab *tab = new_tab(TEST_TMP "/t-code-test/crash.c", "int a;\n");
  lsp_open(tab);
  g_assert_true(lsp_failed_long());
  g_test_assert_expected_messages();
  char *progress = lsp_progress(&app), *failure = lsp_failure(&app);
  g_assert_nonnull(strstr(progress, ": did not start"));
  g_assert_nonnull(strstr(failure, "exited at start 4 times: error: rust-analyzer is not installed for the toolchain"));
  g_free(failure);
  g_free(progress);

  g_unsetenv("FAKE_INIT_CRASH");
  lsp_restart(&app);
  g_assert_true(server_agrees(tab));
  free_tab(tab);
}

/* A server that never answers initialize is not "starting" for ever. */
static void test_initialize_timeout(void)
{
  lsp_stop(&app);
  init_timeout_ms = 300;
  g_setenv("FAKE_INIT_SILENT", "1", TRUE);
  g_test_expect_message(NULL, G_LOG_LEVEL_MESSAGE, "started *");
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*did not start: no answer to initialize in 0 s*");
  Tab *tab = new_tab(TEST_TMP "/t-code-test/silent.c", "int a;\n");
  lsp_open(tab);
  run_until(lsp_failed, NULL);
  g_test_assert_expected_messages();
  char *progress = lsp_progress(&app);
  g_assert_nonnull(strstr(progress, ": did not start"));
  g_free(progress);

  init_timeout_ms = INIT_TIMEOUT_MS;
  g_unsetenv("FAKE_INIT_SILENT");
  lsp_restart(&app);
  g_assert_true(server_agrees(tab));
  free_tab(tab);
}

/* The TypeScript of a package inside the project is the nearest node_modules/typescript up to the
 * project folder; one above the project, or a node_modules without tsserver.js, is not taken. */
static void test_typescript_path(void)
{
  char *root = g_dir_make_tmp("t-code-ts-XXXXXX", NULL);
  char *outer = g_build_filename(root, "node_modules", "typescript", "lib", "tsserver.js", NULL);
  char *project = g_build_filename(root, "project", NULL);
  char *file = g_build_filename(project, "packages", "web", "src", "a.ts", NULL);
  char *inner = g_build_filename(project, "packages", "web", "node_modules", "typescript", "lib", "tsserver.js", NULL);
  char *path;

  g_free(write_at(root, "node_modules/typescript/lib/tsserver.js", "", 0, 0));
  g_free(write_at(project, "packages/web/src/a.ts", "", 0, 0));
  g_free(write_at(project, "packages/web/src/node_modules/typescript/package.json", "{}", -1, 0));
  g_assert_null(server_typescript_path(file, project)); /* the one above the project is not taken */
  g_free(write_at(project, "packages/web/node_modules/typescript/lib/tsserver.js", "", 0, 0));
  path = server_typescript_path(file, project);
  g_assert_cmpstr(path, ==, inner);
  g_free(path);
  path = server_typescript_path(file, root); /* the nearest wins */
  g_assert_cmpstr(path, ==, inner);
  g_free(path);
  g_assert_null(server_typescript_path("/elsewhere/a.ts", project));
  g_assert_null(server_typescript_path(NULL, project));

  char *cmd = g_strdup_printf("rm -rf '%s'", root);
  g_assert_cmpint(system(cmd), ==, 0);
  g_free(cmd);
  g_free(inner);
  g_free(file);
  g_free(project);
  g_free(outer);
  g_free(root);
}

/* A file loaded again (changed on disk) goes whole. */
static void test_reload(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/reload.c", "old\n");

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  tab->view->loading = TRUE; /* what the loader inserts is not sent change by change */
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer), "new text\n", -1);
  tab->view->loading = FALSE;
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  free_tab(tab);
}

typedef struct {
  gboolean called;
  char *value;
} Answer;

static void on_answer(JsonNode *result, gpointer data)
{
  Answer *answer = data;

  answer->called = TRUE;
  answer->value = g_strdup(result ? json_string_at(result, "contents.value") : NULL);
}

static void test_hover(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/hover.c", "int a;\nint bb;\n");
  Answer answer = { 0 };
  GtkTextIter iter;
  char *position, *params;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 1, 5);
  position = lsp_position_params(tab, &iter);
  params = g_strdup_printf("{%s}", position);
  lsp_request(tab, "textDocument/hover", params, NULL, on_answer, &answer);
  while (!answer.called)
    g_main_context_iteration(NULL, TRUE);
  g_assert_cmpstr(answer.value, ==, "hover at 1:5");
  g_free(answer.value);
  g_free(params);
  g_free(position);
  free_tab(tab);
}

typedef struct {
  Tab *tab;
  char *text;              /* the editor's */
  gboolean called, before; /* the answer came; the big message before it was handled already */
} AfterBig;

static void on_answer_after_big(JsonNode *result G_GNUC_UNUSED, gpointer data)
{
  AfterBig *after = data;

  after->called = TRUE;
  after->before = g_strcmp0(server_text(after->tab), after->text) == 0;
}

/* A big message (here the fake server's diagnostic, which holds the whole text) is parsed in a thread:
 * a small answer sent after it still waits for it. A server stopped while one is being parsed drops
 * it, and the next server gets the file. */
static void test_big_message_order(void)
{
  GString *big = g_string_new(NULL);
  for (int i = 0; big->len < 200000; i++)
    g_string_append_printf(big, "int value_%d;\n", i);
  Tab *tab = new_tab(TEST_TMP "/t-code-test/big-message.c", big->str);
  AfterBig after = { tab, NULL, FALSE, FALSE };
  GtkTextIter iter = iter_at(tab, 1, 2), end;
  char *position = lsp_position_params(tab, &iter), *params = g_strdup_printf("{%s}", position);

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(tab->buffer), &end);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &end, "int typed;\n", -1);
  after.text = text_of(tab);
  /* the change goes first: its diagnostic comes, then the hover's answer */
  lsp_request(tab, "textDocument/hover", params, NULL, on_answer_after_big, &after);
  while (!after.called)
    g_main_context_iteration(NULL, TRUE);
  g_assert_true(after.before);

  gtk_text_buffer_insert_at_cursor(GTK_TEXT_BUFFER(tab->buffer), "int more;\n", -1);
  run_for(50); /* the change goes; its big diagnostic may be in the thread now */
  lsp_restart(&app);
  g_assert_true(g_queue_is_empty(&doc_of(tab)->lsp->inbox));
  diagnostics_clear(tab);
  g_assert_true(server_agrees(tab)); /* the new server got the file */

  g_free(after.text);
  g_free(params);
  g_free(position);
  g_string_free(big, TRUE);
  free_tab(tab);
}

/* A message of tens of kilobytes (an inlay hint or completion answer) is parsed in a thread too: it
 * waits in the inbox meanwhile, and is handled once parsed. */
static void test_mid_message_thread(void)
{
  GString *text = g_string_new(NULL);
  for (int i = 0; text->len < 30000; i++)
    g_string_append_printf(text, "int value_%d;\n", i);
  Tab *tab = new_tab(TEST_TMP "/t-code-test/mid-message.c", text->str);
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  gboolean waited = FALSE;

  lsp_open(tab);
  while (!waited && g_get_monotonic_time() < deadline) {
    g_main_context_iteration(NULL, TRUE);
    waited = doc_of(tab)->lsp && !g_queue_is_empty(&doc_of(tab)->lsp->inbox);
  }
  g_assert_true(waited);
  g_assert_true(server_agrees(tab));
  g_assert_true(g_queue_is_empty(&doc_of(tab)->lsp->inbox));

  g_string_free(text, TRUE);
  free_tab(tab);
}

static void on_populated(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data)
{
  *(int *)data = g_task_propagate_boolean(G_TASK(result), NULL) ? 1 : -1;
}

/* The hover's buttons, in order. */
static GPtrArray *hover_buttons(GtkWidget *widget, GPtrArray *found)
{
  if (GTK_IS_BUTTON(widget))
    g_ptr_array_add(found, widget);
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    hover_buttons(child, found);
  return found;
}

/* On a problem the hover offers the server's quick fixes as buttons, the preferred one first;
 * clicking one applies it. */
static void test_hover_fixes(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/fixes.c", "int X;\n");
  GtkSourceHoverDisplay *display = g_object_ref_sink(g_object_new(GTK_SOURCE_TYPE_HOVER_DISPLAY, NULL));
  GtkTextIter iter;
  GPtrArray *buttons;
  int done = 0;
  char *text;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 0, 4);
  populate(NULL, tab, &iter, display, NULL, on_populated, &done);
  while (!done)
    g_main_context_iteration(NULL, TRUE);
  g_assert_cmpint(done, ==, 1);
  buttons = hover_buttons(GTK_WIDGET(display), g_ptr_array_new());
  g_assert_cmpuint(buttons->len, ==, 3); /* "Sort" and "Resolve me" cannot be applied */
  g_assert_cmpstr(gtk_button_get_label(g_ptr_array_index(buttons, 0)), ==, "Quick Fix: Delete X");
  g_assert_cmpstr(gtk_button_get_label(g_ptr_array_index(buttons, 1)), ==, "Quick Fix: Rename X to Y");
  g_assert_cmpstr(gtk_button_get_label(g_ptr_array_index(buttons, 2)), ==, "Quick Fix: Run fake fix");
  g_signal_emit_by_name(g_ptr_array_index(buttons, 0), "clicked");
  text = text_of(tab);
  g_assert_cmpstr(text, ==, "int ;\n");
  g_free(text);
  g_ptr_array_unref(buttons);

  /* jdtls' fixes: a command the client runs itself, its one argument the edit. */
  char *uri = lsp_path_to_uri(tab->path), *quoted = json_quote(uri);
  char *json = g_strdup_printf("{\"title\":\"Add Z\",\"kind\":\"quickfix\",\"command\":{\"title\":\"Add Z\","
                               "\"command\":\"java.apply.workspaceEdit\",\"arguments\":[{\"changes\":{%s:[{"
                               "\"newText\":\"Z\",\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":"
                               "{\"line\":0,\"character\":0}}}]}}]}}",
                               quoted);
  JsonNode *action = json_from_string(json, NULL);
  g_assert_true(navigate_action_runnable(tab, action));
  navigate_apply_action(tab, action, FALSE);
  text = text_of(tab);
  g_assert_cmpstr(text, ==, "Zint ;\n");
  g_free(text);
  json_node_unref(action);
  g_free(json);
  g_free(quoted);
  g_free(uri);

  /* Away from the problem: no fixes asked for, no buttons. */
  g_assert_true(server_agrees(tab));
  g_object_unref(display);
  display = g_object_ref_sink(g_object_new(GTK_SOURCE_TYPE_HOVER_DISPLAY, NULL));
  iter = iter_at(tab, 0, 3);
  done = 0;
  populate(NULL, tab, &iter, display, NULL, on_populated, &done);
  while (!done)
    g_main_context_iteration(NULL, TRUE);
  buttons = hover_buttons(GTK_WIDGET(display), g_ptr_array_new());
  g_assert_cmpuint(buttons->len, ==, 0);
  g_ptr_array_unref(buttons);
  g_object_unref(display);
  free_tab(tab);
}

/* jdtls answers hover with MarkedStrings (the signature, then the Javadoc): both show, one per line. */
/* "Show Hover": the same without the mouse, at the cursor; it goes when the cursor moves. */
static void test_hover_key(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/hover-key.c", "int a;\nint bb;\n");
  GtkWidget *window = gtk_window_new(), *view = GTK_WIDGET(tab->source), *label = NULL;
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  GtkTextIter iter;

  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 1, 5);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  hover_show(tab);
  hover_show(tab); /* again before the answer: one popover */
  while (!(label = find_widget(view, GTK_TYPE_LABEL, NULL, "symbol")) && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, FALSE);
  g_assert_nonnull(label);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==, "hover at 1:5");
  iter = iter_at(tab, 0, 0);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  g_assert_null(find_widget(view, GTK_TYPE_LABEL, NULL, "symbol"));
  hover_show(tab); /* the editor closes before the answer */
  gtk_window_set_child(GTK_WINDOW(window), NULL);
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(tab);
}

static void test_hover_marked(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/Marked.java", "int MARKED;\n");
  GtkSourceHoverDisplay *display = g_object_ref_sink(g_object_new(GTK_SOURCE_TYPE_HOVER_DISPLAY, NULL));
  GtkTextIter iter;
  GtkWidget *label;
  int done = 0;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 0, 6);
  populate(NULL, tab, &iter, display, NULL, on_populated, &done);
  while (!done)
    g_main_context_iteration(NULL, TRUE);
  g_assert_cmpint(done, ==, 1);
  label = find_widget(GTK_WIDGET(display), GTK_TYPE_LABEL, NULL, "symbol");
  g_assert_nonnull(label);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==, "String name()\nReturns the name.");
  g_object_unref(display);
  free_tab(tab);
}

/* rust-analyzer gets the picked Cargo features and target as initializationOptions, pylsp the
 * picked Python as jedi's environment; other servers neither. */
static void test_toolchain_options(void)
{
  char *text;

  g_assert_null(server_options(SERVER_RUST, &app)); /* nothing picked */
  g_assert_null(server_settings(SERVER_PYTHON, &app));
  toolchain_test_features = "json,serde";
  toolchain_test_target = "wasm32-unknown-unknown";
  toolchain_test_python = "/p/.venv/bin/python";
  text = server_options(SERVER_RUST, &app);
  g_assert_cmpstr(text, ==, "{\"cargo\":{\"features\":[\"json\",\"serde\"],\"target\":\"wasm32-unknown-unknown\"}}");
  g_free(text);
  text = server_settings(SERVER_PYTHON, &app);
  g_assert_cmpstr(text, ==, "{\"pylsp\":{\"plugins\":{\"jedi\":{\"environment\":\"/p/.venv/bin/python\"}}}}");
  g_free(text);
  g_assert_null(server_options(SERVER_PYTHON, &app));
  g_assert_null(server_settings(SERVER_RUST, &app));
  g_assert_null(server_options(SERVER_CLANGD, &app));
  toolchain_test_features = toolchain_test_target = toolchain_test_python = NULL;
}

/* In a folder not trusted (project/trust.h) rust-analyzer runs no build script, proc macro or check
 * on save, and the TypeScript server gets the TypeScript it was installed with instead of the project's
 * own (none: it does not start); each is asked about once. */
static void test_untrusted_project(void)
{
  char *old_root = app.project.root, *old_path = g_strdup(g_getenv("PATH"));
  char *root = g_dir_make_tmp("t-code-trust-XXXXXX", NULL), *project = g_build_filename(root, "project", NULL);
  char *local = g_build_filename(project, "node_modules", "typescript", "lib", "tsserver.js", NULL), *text, *path;
#ifdef G_OS_WIN32 /* npm's global folder there: the server's .cmd beside node_modules, no link */
  char *file = g_build_filename(project, "src", "a.ts", NULL), *bin = g_build_filename(root, "npm", NULL);
  char *global = g_build_filename(bin, "node_modules", "typescript", "lib", "tsserver.js", NULL);
#else
  char *file = g_build_filename(project, "src", "a.ts", NULL), *bin = g_build_filename(root, "npm", "bin", NULL);
  char *global = g_build_filename(root, "npm", "lib", "node_modules", "typescript", "lib", "tsserver.js", NULL);
  char *link = g_build_filename(bin, "typescript-language-server", NULL);
#endif
  Tab tab = { .path = file };
  Lsp l = { .app = &app, .workspace = project, .docs = g_hash_table_new(NULL, NULL) };
  gboolean refused;

  g_free(write_at(project, "src/a.ts", "", 0, 0));
  g_free(write_at(project, "node_modules/typescript/lib/tsserver.js", "", 0, 0));
#ifdef G_OS_WIN32
  g_free(write_at(bin, "typescript-language-server.cmd", "@node cli.mjs %*\r\n", -1, 0));
  g_free(write_at(bin, "node_modules/typescript/lib/tsserver.js", "", 0, 0));
#else
  g_free(write_at(root, "npm/lib/node_modules/typescript-language-server/lib/cli.mjs", "", 0, 0755));
  g_free(write_at(root, "npm/lib/node_modules/typescript/lib/tsserver.js", "", 0, 0));
  g_assert_cmpint(g_mkdir_with_parents(bin, 0755), ==, 0);
  GFile *link_file = g_file_new_for_path(link);
  g_assert_true(
      g_file_make_symbolic_link(link_file, "../lib/node_modules/typescript-language-server/lib/cli.mjs", NULL, NULL));
  g_object_unref(link_file);
  g_free(link);
#endif
  g_hash_table_add(l.docs, &tab);
  app.project.root = project;
  g_setenv("PATH", bin, TRUE);

  path = typescript_for(&l, &refused); /* trusted: the project's own */
  g_assert_cmpstr(path, ==, local);
  g_assert_false(refused);
  g_free(path);

  trust_test_refused = TRUE;
  text = server_options(SERVER_RUST, &app);
  g_assert_cmpstr(
      text, ==,
      "{\"procMacro\":{\"enable\":false},\"checkOnSave\":false,\"cargo\":{\"buildScripts\":{\"enable\":false}}}");
  g_free(text);
  path = typescript_for(&l, &refused); /* npm's global one, found from the server's link */
  g_assert_cmpstr(path, ==, global);
  g_assert_false(refused);
  g_free(path);
  g_assert_cmpint(g_unlink(global), ==, 0);
  path = typescript_for(&l, &refused);
  g_assert_null(path);
  g_assert_true(refused);
  g_assert_cmpstr(trust_test_asked->str, ==, "Rust build scripts and proc macros|its TypeScript|its TypeScript|");

  trust_test_refused = FALSE;
  g_string_truncate(trust_test_asked, 0);
  g_setenv("PATH", old_path, TRUE);
  app.project.root = old_root;
  g_hash_table_unref(l.docs);
  char *cmd = g_strdup_printf("rm -rf '%s'", root);
  g_assert_cmpint(system(cmd), ==, 0);
  g_free(cmd);
  g_free(global);
  g_free(local);
  g_free(bin);
  g_free(file);
  g_free(project);
  g_free(root);
  g_free(old_path);
}

/* The JSON server validates only (no formatting, no schema downloads) and is not given generated or
 * big JSON files; YAML gets its settings; a server asking for a section of them
 * (workspace/configuration) gets it, null for one there is not. */
static void test_data_language_settings(void)
{
  char *text = server_options(SERVER_JSON, &app);
  JsonNode *node = json_from_string(text, NULL);

  g_assert_false(json_node_get_boolean(json_at(node, "provideFormatter")));
  g_assert_cmpstr(json_string_at(node, "handledSchemaProtocols.0"), ==, "file"); /* nothing downloaded */
  g_assert_null(json_at(node, "handledSchemaProtocols.1"));
  json_node_unref(node);
  g_free(text);
  text = server_settings(SERVER_JSON, &app);
  node = json_from_string(text, NULL);
  g_assert_true(json_node_get_boolean(json_at(node, "json.validate.enable")));
  g_assert_false(json_node_get_boolean(json_at(node, "json.format.enable")));
  g_assert_false(json_node_get_boolean(json_at(node, "json.schemaDownload.enable")));
  json_node_unref(node);
  g_free(text);
  text = server_settings(SERVER_YAML, &app);
  node = json_from_string(text, NULL);
  g_assert_true(json_node_get_boolean(json_at(node, "yaml.schemaStore.enable")));
  json_node_unref(node);
  g_free(text);

  char *dir = g_dir_make_tmp("t-code-json-XXXXXX", NULL), *big = g_build_filename(dir, "data.json", NULL);
  char *data = g_strnfill(MAX_JSON_BYTES + 1, ' ');
  g_assert_true(json_worth_serving("/p/settings.json"));
  g_assert_false(json_worth_serving("/p/build/compile_commands.json"));
  g_assert_false(json_worth_serving("/p/package-lock.json"));
  g_assert_false(json_worth_serving("/p/dist/app.min.json"));
  g_assert_true(g_file_set_contents(big, data, -1, NULL));
  g_assert_false(json_worth_serving(big));
  g_unlink(big);
  g_rmdir(dir);
  g_free(data);
  g_free(big);
  g_free(dir);

  Tab *tab = new_tab(TEST_TMP "/t-code-test/config.yaml", "a: 1\n");
  gtk_source_buffer_set_language(tab->buffer, NULL); /* new_tab's C would go to clangd */
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  lsp_open(tab);
  while (g_strcmp0(server_text(tab), "[{\"enable\":true},null]") != 0 && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, TRUE);
  g_assert_cmpstr(server_text(tab), ==, "[{\"enable\":true},null]");
  free_tab(tab);
}

static gboolean workspace_answered(void)
{
  return picker_test_label || (picker_test_message && strcmp(picker_test_message, "Searching workspace symbols…"));
}

static void wait_workspace_answer(void)
{
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;

  while (!workspace_answered() && g_get_monotonic_time() < deadline) {
    g_main_context_iteration(NULL, FALSE);
    g_usleep(1000);
  }
  g_assert_true(workspace_answered());
}

static void test_workspace_symbols(void)
{
  const char *path = TEST_TMP "/t-code-test/target.c";
  Tab *tab;

  g_mkdir_with_parents(TEST_TMP "/t-code-test", 0700);
  g_assert_true(g_file_set_contents(path, "\n    needleSymbol\n", -1, NULL));
  tab = new_tab(TEST_TMP "/t-code-test/workspace.c", "int main(void) {}\n");
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  go_to_workspace_symbol(tab);
  g_assert_nonnull(picker_test_query);
  g_assert_nonnull(picker_test_choose);

  picker_test_query(&app, "needle", 1);
  wait_workspace_answer();
  g_assert_cmpstr(picker_test_label, ==, "needleSymbol");
  g_assert_cmpstr(picker_test_detail, ==, "function in Box — target.c:2");
  picker_test_choose(&app, picker_test_payload);
  g_assert_cmpstr(opened_path, ==, path);
  g_assert_cmpint(opened_line, ==, 2);
  g_assert_cmpint(opened_column, ==, 5);

  picker_test_clear_results();
  picker_test_query(&app, "other", 2);
  wait_workspace_answer();
  g_assert_cmpstr(picker_test_message, ==, "No workspace symbols found");

  picker_test_clear_results();
  picker_test_query(&app, "fail", 3);
  wait_workspace_answer();
  g_assert_cmpstr(picker_test_message, ==, "Workspace symbol search failed");
  lsp_close(tab);
  free_tab(tab);
  g_remove(path);
}

/* The cursor resting on a name, with no selection, highlights the server's uses of it. */
static void test_document_highlight(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/highlight.c", "x = 1;\ny = 2;\nx = 3;\n");
  GArray *lines = g_array_new(FALSE, FALSE, sizeof(int));
  GtkTextIter iter;
  gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 2, 0);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  while (lines->len == 0 && g_get_monotonic_time() < end) {
    g_main_context_iteration(NULL, FALSE);
    occurrences_lines(tab, lines);
  }
  g_assert_cmpint(lines->len, ==, 2);
  g_assert_cmpint(g_array_index(lines, int, 0), ==, 0);
  g_assert_cmpint(g_array_index(lines, int, 1), ==, 2);
  g_array_free(lines, TRUE);
  free_tab(tab);
}

/* clangd's inactive regions dim their lines, over the semantic colors; a new list replaces the old. */
static void test_inactive_regions(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/inactive.c", "#if 0\nint a;\n#endif\nint b;\n");
  GtkTextTag *tag;
  GtkTextIter iter;
  JsonNode *regions =
      json_from_string("[{\"start\":{\"line\":1,\"character\":0},\"end\":{\"line\":1,\"character\":6}}]", NULL);
  JsonNode *none = json_from_string("[]", NULL);

  semantic_inactive(tab, regions);
  tag = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(GTK_TEXT_BUFFER(tab->buffer)), "tcode-inactive");
  g_assert_nonnull(tag);
  iter = iter_at(tab, 1, 2);
  g_assert_true(gtk_text_iter_has_tag(&iter, tag));
  iter = iter_at(tab, 3, 2);
  g_assert_false(gtk_text_iter_has_tag(&iter, tag));
  semantic_inactive(tab, none);
  iter = iter_at(tab, 1, 2);
  g_assert_false(gtk_text_iter_has_tag(&iter, tag));
  json_node_unref(none);
  json_node_unref(regions);
  free_tab(tab);
}

/* The requests still waiting for an answer, but the memory check's: the fake server answers it only
 * in the tests that ask it to, and it comes every second once the server's memory can be read. */
static guint pending_requests(void)
{
  GHashTableIter iter;
  gpointer value;
  guint n = 0;

  g_hash_table_iter_init(&iter, app.lsp->pending);
  while (g_hash_table_iter_next(&iter, NULL, &value))
    n += g_strcmp0(((Pending *)value)->method, "$/memoryUsage") != 0;
  return n;
}

static gboolean nothing_pending(gconstpointer data G_GNUC_UNUSED)
{
  return pending_requests() == 0;
}

/* A cancelled request gets NULL, and its late answer goes nowhere. */
static void test_cancel(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/cancel.c", "x\n");
  GCancellable *cancel = g_cancellable_new();
  Answer answer = { 0 };
  char *position;
  GtkTextIter iter;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 0, 0);
  position = lsp_position_params(tab, &iter);
  char *params = g_strdup_printf("{%s}", position);
  lsp_request(tab, "textDocument/hover", params, cancel, on_answer, &answer);
  g_cancellable_cancel(cancel);
  while (!answer.called)
    g_main_context_iteration(NULL, TRUE);
  g_assert_null(answer.value);
  run_until(nothing_pending, NULL); /* the server's answer comes, and is dropped */
  g_assert_cmpuint(pending_requests(), ==, 0);
  g_object_unref(cancel);
  g_free(params);
  g_free(position);
  free_tab(tab);
}

/* A queued cancellation must not retain a freed LSP across shutdown. */
static void test_cancel_shutdown(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/cancel-shutdown.c", "x\n");
  GCancellable *cancel = g_cancellable_new();
  Answer answer = { 0 };
  GtkTextIter iter;
  char *position, *params;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 0, 0);
  position = lsp_position_params(tab, &iter);
  params = g_strdup_printf("{%s}", position);
  lsp_request(tab, "textDocument/hover", params, cancel, on_answer, &answer);
  g_cancellable_cancel(cancel); /* cancel_now is queued, but has not run */
  lsp_stop(&app);
  g_assert_true(answer.called);
  g_assert_null(answer.value);
  g_assert_null(app.lsps);
  while (g_main_context_iteration(NULL, FALSE)) {
  }

  g_object_unref(cancel);
  g_free(params);
  g_free(position);
  free_tab(tab);
}

/* A request nobody waits for (a code action's command) on a file the server does not have: nothing to call. */
static void test_request_no_reply(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/no-reply.c", "x\n");

  lsp_request(tab, "workspace/executeCommand", "{\"command\":\"x\",\"arguments\":[]}", NULL, NULL, NULL);
  free_tab(tab);
}

typedef struct {
  Lsp *lsp;
  int calls;
} Reentrant;

/* The first failed request's reply fails the others itself, as closing an editor from a reply would. */
static void on_fail_others(JsonNode *result G_GNUC_UNUSED, gpointer data)
{
  Reentrant *r = data;

  if (r->calls++ == 0)
    lsp_fail_pending(r->lsp, NULL);
}

/* Failing the waiting requests while a reply fails them too: each reply comes once. */
static void test_fail_pending_reentrant(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/reentrant.c", "x\n");
  Reentrant r = { 0 };
  GtkTextIter iter;
  char *position, *params;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  r.lsp = doc_of(tab)->lsp;
  iter = iter_at(tab, 0, 0);
  position = lsp_position_params(tab, &iter);
  params = g_strdup_printf("{%s}", position);
  for (int i = 0; i < 4; i++)
    lsp_request(tab, "textDocument/hover", params, NULL, on_fail_others, &r);
  lsp_fail_pending(r.lsp, NULL);
  g_assert_cmpint(r.calls, ==, 4);
  g_assert_cmpuint(g_hash_table_size(r.lsp->pending), ==, 0);
  run_for(200);
  g_assert_cmpint(r.calls, ==, 4); /* the server's answers find nobody waiting */
  g_free(params);
  g_free(position);
  free_tab(tab);
}

/* An editor that goes takes its waiting requests with it: they get NULL at once. */
static void test_close_waiting(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/close.c", "x\n");
  Answer answer = { 0 };
  GtkTextIter iter;
  char *position, *params;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  iter = iter_at(tab, 0, 0);
  position = lsp_position_params(tab, &iter);
  params = g_strdup_printf("{%s}", position);
  lsp_request(tab, "textDocument/hover", params, NULL, on_answer, &answer);
  free_tab(tab);
  g_assert_true(answer.called);
  g_assert_null(answer.value);
  run_for(200);
  g_free(params);
  g_free(position);
}

static gboolean server_gone(GSubprocess *process)
{
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;

  while (g_subprocess_get_identifier(process) && g_get_monotonic_time() < deadline)
    run_for(20);
  return !g_subprocess_get_identifier(process);
}

/* A stopped server's program ends, whether it was quiet or had just been sent something. */
static void test_stop_ends_server(void)
{
  for (int i = 0; i < 6; i++) {
    Tab *tab = new_tab(TEST_TMP "/t-code-test/stop.c", "x\n");
    GtkTextIter start;

    lsp_open(tab);
    g_assert_true(server_agrees(tab));
    GSubprocess *process = g_object_ref(app.lsp->process);
    if (i % 2) {
      start = iter_at(tab, 0, 0);
      gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &start, "a", -1);
    }
    lsp_stop(&app);
    g_assert_true(server_gone(process));
    g_object_unref(process);
    free_tab(tab);
  }
}

/* Without editors the server stops (after settings.server_idle, 1 s here); the next one starts it again. */
static void test_idle_stop(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/idle.c", "x\n");

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  free_tab(tab);
  g_assert_nonnull(app.lsp->ch);
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC; app.lsp->ch && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  g_assert_null(app.lsp->ch);

  tab = new_tab(TEST_TMP "/t-code-test/idle.c", "y\n");
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  free_tab(tab);
}

static const char *server_pid(void)
{
  return app.lsp->process ? g_subprocess_get_identifier(app.lsp->process) : NULL;
}

/* Runs the loop for up to ms, or until the server's process is no longer pid. */
static void wait_for_other_pid(const char *pid, int ms)
{
  for (gint64 until = g_get_monotonic_time() + ms * 1000;
       g_strcmp0(server_pid(), pid) == 0 && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
}

/* A quiet server far above where it settled is started again once a file was closed (not before),
 * and gets the open files again. */
static void test_memory_restart(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/stay.c", "x\n");
  Tab *grow;
  char *pid;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  for (gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !app.lsp->rss_base && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpuint(app.lsp->rss_base, >, 0);
  pid = g_strdup(server_pid());

  /* Grown, with nothing closed since the base was taken: kept. */
  app.lsp->closed = FALSE;
  grow = new_tab(TEST_TMP "/t-code-test/grow.c", "GROW\n");
  lsp_open(grow);
  g_assert_true(server_agrees(grow));
  wait_for_other_pid(pid, 2500);
  g_assert_cmpstr(server_pid(), ==, pid);

  /* The file closed: started again, the open one sent to the new server. */
  free_tab(grow);
  wait_for_other_pid(pid, 3000);
  g_assert_nonnull(server_pid());
  g_assert_cmpstr(server_pid(), !=, pid);
  g_assert_true(server_agrees(tab));
  free_tab(tab);
  g_free(pid);
}

static gboolean gap_measured(gconstpointer data G_GNUC_UNUSED)
{
  return app.lsp && app.lsp->gap_base && app.lsp->rss_base;
}

/* clangd says what it uses itself: grown with its own data it stays; grown with memory beyond that (what
 * it freed but keeps resident) it starts again once quiet, though no file was closed, and gets the open
 * files again. */
static void test_memory_own(void)
{
  lsp_stop(&app);
  g_setenv("FAKE_MEMORY_USAGE", "1", TRUE);
  Tab *tab = new_tab(TEST_TMP "/t-code-test/stay.c", "x\n"), *own, *grow;
  char *pid;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  run_until(gap_measured, NULL);
  g_assert_true(gap_measured(NULL));
  pid = g_strdup(server_pid());

  own = new_tab(TEST_TMP "/t-code-test/own.c", "OWN\n");
  lsp_open(own);
  g_assert_true(server_agrees(own));
  wait_for_other_pid(pid, 3500);
  g_assert_cmpstr(server_pid(), ==, pid);
  g_assert_cmpuint(app.lsp->own_kb, >=, 128 * 1024);

  grow = new_tab(TEST_TMP "/t-code-test/grow.c", "GROW\n");
  lsp_open(grow);
  g_assert_true(server_agrees(grow));
  wait_for_other_pid(pid, 5000);
  g_assert_nonnull(server_pid());
  g_assert_cmpstr(server_pid(), !=, pid);
  g_assert_true(server_agrees(tab));
  free_tab(grow);
  free_tab(own);
  free_tab(tab);
  g_free(pid);
  lsp_stop(&app);
  g_unsetenv("FAKE_MEMORY_USAGE");
}

/* A server whose files stay open but none is shown stops after settings.server_hidden (1 s here), not
 * while one is shown, and showing one starts it again with the file. */
static gboolean tab_mapped(gconstpointer tab)
{
  return gtk_widget_get_mapped(GTK_WIDGET(((const Tab *)tab)->source));
}

static void test_hidden_stop(void)
{
  GtkWidget *window = gtk_window_new();
  Tab *tab = new_tab(TEST_TMP "/t-code-test/hidden.c", "x\n");
  char *pid;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  app.settings.server_hidden = 1;
  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  run_until(tab_mapped, tab);
  pid = g_strdup(server_pid());
  run_for(2500);
  g_assert_cmpstr(server_pid(), ==, pid); /* shown: it keeps running */

  gtk_window_set_child(GTK_WINDOW(window), NULL); /* the tab is hidden, still open */
  for (gint64 until = g_get_monotonic_time() + 4 * G_USEC_PER_SEC; app.lsp->ch && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  g_assert_null(app.lsp->ch);
  g_assert_false(lsp_has(tab));
  g_assert_nonnull(doc_of(tab)); /* it knows the tab still */

  lsp_touch(tab); /* shown again (on_view_mapped) */
  g_assert_true(server_agrees(tab));
  g_assert_cmpstr(server_pid(), !=, pid);
  app.settings.server_hidden = -1;
  free_tab(tab);
  gtk_window_destroy(GTK_WINDOW(window));
  g_free(pid);
}

/* server_idle -1: the server keeps running without files; set to 0 meanwhile, it stops. */
static void test_idle_never(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/never.c", "x\n");

  app.settings.server_idle = -1;
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  free_tab(tab);
  run_for(1500);
  g_assert_nonnull(app.lsp->ch);

  app.settings.server_idle = 0;
  lsp_idle_changed(&app);
  for (gint64 until = g_get_monotonic_time() + 2 * G_USEC_PER_SEC; app.lsp->ch && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  g_assert_null(app.lsp->ch);
  app.settings.server_idle = 1;
}

/* CMake files go to their server (neocmakelsp), which sends no diagnostics by itself: it is asked
 * for them (textDocument/diagnostic) once a change stops; the others are not asked. */
static void test_pull_diagnostics(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/CMakeLists.txt", "project(X)\n");
  Tab *module = new_tab(TEST_TMP "/t-code-test/cmake/Find.cmake", "x\n");
  Tab *text = new_tab(TEST_TMP "/t-code-test/NotCMakeLists.txt", "x\n");
  GtkSourceLanguageManager *languages = gtk_source_language_manager_get_default();
  GtkTextIter end;
  char *options = server_options(SERVER_CMAKE, &app);

  /* As t-code opens them (new_tab makes C files). */
  gtk_source_buffer_set_language(tab->buffer, gtk_source_language_manager_get_language(languages, "cmake"));
  gtk_source_buffer_set_language(module->buffer, gtk_source_language_manager_get_language(languages, "cmake"));
  gtk_source_buffer_set_language(text->buffer, NULL);
  g_assert_cmpint(server_kind_for_tab(tab), ==, SERVER_CMAKE);
  g_assert_cmpint(server_kind_for_tab(module), ==, SERVER_CMAKE);
  g_assert_cmpint(server_kind_for_tab(text), ==, SERVER_NONE);
  g_assert_nonnull(strstr(options, "\"scan_cmake_in_package\":false"));
  g_assert_nonnull(strstr(options, "\"lint\":{\"enable\":false}")); /* "line too long" past 80 columns */
  g_free(options);
  char *old_root = app.project.root, *root = g_dir_make_tmp("t-code-cmake-XXXXXX", NULL);
  char *config = g_build_filename(root, ".neocmake.toml", NULL);
  app.project.root = root;
  g_assert_true(g_file_set_contents(config, "line_max_words = 120\n", -1, NULL));
  options = server_options(SERVER_CMAKE, &app);
  g_assert_nonnull(strstr(options, "\"lint\":{\"enable\":true}")); /* the project chose its limit */
  g_free(options);
  app.project.root = old_root;
  g_unlink(config);
  g_rmdir(root);
  g_free(config);
  g_free(root);

  lsp_open(tab);
  g_assert_true(server_agrees(tab)); /* the first pull, after didOpen */
  g_assert_nonnull(json_at(doc_of(tab)->lsp->capabilities, "diagnosticProvider"));
  gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(tab->buffer), &end);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &end, "add_executable(a main.c)\n", -1);
  g_assert_true(server_agrees(tab)); /* pulled again after the change */
  free_tab(text);
  free_tab(module);
  free_tab(tab);
}

/* window/showDocument: a file opens at the selection's start; a file to show "externally" and other
 * schemes are refused (web pages go to the browser, which a test does not start). */
static void test_show_document(void)
{
  JsonNode *file = json_from_string("{\"uri\":\"" TEST_TMP_URI "/t-code-test/shown.go\",\"selection\":{\"start\":"
                                    "{\"line\":4,\"character\":2},\"end\":{\"line\":4,\"character\":2}}}",
                                    NULL);
  JsonNode *outside = json_from_string("{\"uri\":\"" TEST_TMP_URI "/x.pdf\",\"external\":true}", NULL);
  JsonNode *other = json_from_string("{\"uri\":\"ftp://example.invalid/x\"}", NULL);

  g_assert_true(navigate_show_document(&app, file));
  g_assert_cmpstr(opened_path, ==, TEST_TMP "/t-code-test/shown.go");
  g_assert_cmpint(opened_line, ==, 5);
  g_assert_cmpint(opened_column, ==, 3);
  g_assert_false(navigate_show_document(&app, outside));
  g_assert_false(navigate_show_document(&app, other));
  json_node_unref(other);
  json_node_unref(outside);
  json_node_unref(file);
}

/* The letter-spacing tag on the character at line:column, or 0. */
static int spacing_at(Tab *tab, int line, int column)
{
  GtkTextIter iter;
  GSList *tags;
  int spacing = 0;

  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &iter, line, column);
  tags = gtk_text_iter_get_tags(&iter);
  for (GSList *t = tags; t; t = t->next) {
    gboolean set;
    int value;
    g_object_get(t->data, "letter-spacing-set", &set, "letter-spacing", &value, NULL);
    if (set)
      spacing = value / PANGO_SCALE;
  }
  g_slist_free(tags);
  return spacing;
}

/* Whether tab's hints come within 5 seconds. */
static gboolean inlay_hints_come(Tab *tab)
{
  gboolean come = FALSE;

  for (gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC; !come && g_get_monotonic_time() < until;) {
    char *text = inlay_text(tab);
    come = *text != '\0';
    g_free(text);
    g_main_context_iteration(NULL, FALSE);
  }
  return come;
}

/* Inlay hints come for the text and sit in gaps: on the space before or after them, or on the
 * character before (hidden, drawn again); an edit asks again; the setting takes them away. */
static void count_tag(GtkTextBuffer *buffer G_GNUC_UNUSED, GtkTextTag *tag G_GNUC_UNUSED,
                      const GtkTextIter *start G_GNUC_UNUSED, const GtkTextIter *end G_GNUC_UNUSED, int *count)
{
  (*count)++;
}

static void test_inlay_hints(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/inlay.c", "int x = f(a, b);\n");
  gint64 until;
  char *text = NULL;

  app.settings.inlay_hints = TRUE;
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  while (g_get_monotonic_time() < until && (!text || !*text)) {
    g_free(text);
    g_main_context_iteration(NULL, FALSE);
    text = inlay_text(tab);
  }
  g_assert_cmpstr(text, ==, "0:5 : int\n0:10 p:\n");
  g_free(text);
  /* An answer about older text (an edit since it was asked) is dropped: the hints stay. */
  InlayAsking *late = g_new0(InlayAsking, 1);
  JsonNode *none = json_from_string("[]", NULL);
  late->inlay = tab->view->inlay;
  late->cancel = g_cancellable_new();
  late->changes = tab->view->changes - 1;
  inlay_on_hints(none, late);
  json_node_unref(none);
  text = inlay_text(tab);
  g_assert_cmpstr(text, ==, "0:5 : int\n0:10 p:\n");
  g_free(text);
  /* paddingRight adds no space after the box: "p:" sits right before "a", like in its text. */
  InlayHint *type = &g_array_index(tab->view->inlay->hints, InlayHint, 0),
            *name = &g_array_index(tab->view->inlay->hints, InlayHint, 1);
  g_assert_cmpint(type->left, ==, 0);
  g_assert_cmpint(name->left, ==, 0);
  g_assert_cmpint(name->width, ==, inlay_text_width(tab->view->inlay, "p:") + 2 * INLAY_PAD);
  g_assert_cmpint(spacing_at(tab, 0, 5), >, 0); /* " =": the space after ": int" */
  g_assert_cmpint(spacing_at(tab, 0, 9), >, 0); /* "(a": no space, the "(" holds it */
  g_assert_cmpint(spacing_at(tab, 0, 10), ==, 0);

  /* A gap copied with its text (pasted from the same buffer) does not come along. */
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter from, to, end_of_line;
  gtk_text_buffer_get_iter_at_line_offset(buffer, &from, 0, 9);
  gtk_text_buffer_get_iter_at_line_offset(buffer, &to, 0, 10);
  gtk_text_buffer_get_iter_at_line_offset(buffer, &end_of_line, 0, 16);
  gtk_text_buffer_insert_range(buffer, &end_of_line, &from, &to);
  g_assert_cmpint(spacing_at(tab, 0, 16), ==, 0);
  /* Text typed right before a gap's character leaves the gap on it, and clearing takes it from there. */
  gtk_text_buffer_get_iter_at_line_offset(buffer, &from, 0, 9);
  gtk_text_buffer_insert(buffer, &from, "X", -1);
  g_assert_cmpint(spacing_at(tab, 0, 10), >, 0);
  inlay_clear(tab->view->inlay);
  g_assert_cmpint(spacing_at(tab, 0, 5), ==, 0);
  g_assert_cmpint(spacing_at(tab, 0, 10), ==, 0);
  gtk_text_buffer_get_iter_at_line_offset(buffer, &from, 0, 9);
  gtk_text_buffer_get_iter_at_line_offset(buffer, &to, 0, 10);
  gtk_text_buffer_delete(buffer, &from, &to);
  gtk_text_buffer_get_iter_at_line_offset(buffer, &from, 0, 16);
  gtk_text_buffer_get_iter_at_line_offset(buffer, &to, 0, 17);
  gtk_text_buffer_delete(buffer, &from, &to);

  GtkTextIter end;
  gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(tab->buffer), &end);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &end, "g(c);\n", -1);
  until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  text = NULL;
  while (g_get_monotonic_time() < until && (!text || !strstr(text, "1:2"))) {
    g_free(text);
    g_main_context_iteration(NULL, FALSE);
    text = inlay_text(tab);
  }
  g_assert_cmpstr(text, ==, "0:5 : int\n0:10 p:\n1:2 p:\n");
  g_free(text);
  /* The next answer: hints at the same character with the same gap stay (their marks, no gap taken
   * away and put back: that lays the line out again), the others change or go. */
  Inlay *in = tab->view->inlay;
  /* A frame draws only the hints on the lines shown, found by halving; each text is laid out once. */
  g_assert_cmpuint(inlay_first_at(in, 0), ==, 0);
  g_assert_cmpuint(inlay_first_at(in, 1), ==, 2);
  g_assert_cmpuint(inlay_first_at(in, 2), ==, 3);
  g_assert_true(inlay_layout(in, "p:") == inlay_layout(in, "p:"));
  GtkTextMark *kept = g_array_index(in->hints, InlayHint, 1).cell;
  const char *answers[] = {
    "[{\"position\":{\"line\":0,\"character\":5},\"label\":\": int\"},"
    "{\"position\":{\"line\":0,\"character\":10},\"label\":\"p:\"},"
    "{\"position\":{\"line\":1,\"character\":2},\"label\":\"longer:\"}]",
    "[{\"position\":{\"line\":0,\"character\":10},\"label\":\"p:\"}]",
  };
  int applied = 0, removed = 0;
  gulong on_apply = g_signal_connect(tab->buffer, "apply-tag", G_CALLBACK(count_tag), &applied);
  gulong on_remove = g_signal_connect(tab->buffer, "remove-tag", G_CALLBACK(count_tag), &removed);
  for (int k = 0; k < 2; k++) {
    InlayAsking *next = g_new0(InlayAsking, 1);
    applied = removed = 0;
    JsonNode *answer = json_from_string(answers[k], NULL);
    next->inlay = in;
    next->cancel = g_cancellable_new();
    next->changes = tab->view->changes;
    next->from = 0;
    next->to = 1;
    inlay_on_hints(answer, next);
    json_node_unref(answer);
    if (k == 0) { /* "longer:" has a wider gap: put anew */
      g_assert_true(g_array_index(in->hints, InlayHint, 1).cell == kept);
      g_assert_cmpstr(g_array_index(in->hints, InlayHint, 2).text, ==, "longer:");
      g_assert_cmpint(applied, ==, 1); /* only the changed one */
      g_assert_cmpint(removed, ==, 1);
      g_assert_cmpint(spacing_at(tab, 1, 1), ==, inlay_text_width(in, "longer:") + 2 * INLAY_PAD);
    }
  }
  g_signal_handler_disconnect(tab->buffer, on_apply);
  g_signal_handler_disconnect(tab->buffer, on_remove);
  g_assert_cmpint(applied, ==, 0); /* the last answer: "p:" stays, the other two go */
  g_assert_cmpint(removed, ==, 2);
  text = inlay_text(tab);
  g_assert_cmpstr(text, ==, "0:10 p:\n");
  g_free(text);
  g_assert_true(g_array_index(in->hints, InlayHint, 0).cell == kept);
  g_assert_cmpint(spacing_at(tab, 0, 5), ==, 0); /* gone */
  g_assert_cmpint(spacing_at(tab, 0, 9), >, 0);
  g_assert_cmpint(spacing_at(tab, 1, 1), ==, 0);

  char *options = server_options(SERVER_GO, &app); /* gopls and TypeScript give hints only when asked to */
  g_assert_nonnull(strstr(options, "\"parameterNames\":true"));
  g_free(options);
  options = server_options(SERVER_TYPESCRIPT, &app);
  g_assert_nonnull(strstr(options, "includeInlayParameterNameHints"));
  g_free(options);

  app.settings.inlay_hints = FALSE;
  inlay_apply_setting(tab);
  text = inlay_text(tab);
  g_assert_cmpstr(text, ==, "");
  g_free(text);
  g_assert_cmpint(spacing_at(tab, 0, 9), ==, 0);

  /* Ctrl+Alt held alone: they show while it is held, and go when it is let go. */
  page_test_tabs[0] = tab;
  page_test_tab_count = 1;
  on_peek_key(NULL, GDK_KEY_Control_L, 0, 0, &app);
  on_peek_key(NULL, GDK_KEY_Alt_L, 0, GDK_CONTROL_MASK, &app);
  g_assert_true(inlay_hints_come(tab));
  on_peek_release(NULL, GDK_KEY_Alt_L, 0, GDK_CONTROL_MASK | GDK_ALT_MASK, &app);
  g_assert_false(app.editors.inlay_peek);
  text = inlay_text(tab);
  g_assert_cmpstr(text, ==, "");
  g_free(text);
  /* Ctrl+Alt+D (a shortcut) does not flash them. */
  on_peek_key(NULL, GDK_KEY_Alt_L, 0, GDK_CONTROL_MASK, &app);
  on_peek_key(NULL, GDK_KEY_d, 0, GDK_CONTROL_MASK | GDK_ALT_MASK, &app);
  run_for(INLAY_PEEK_MS + 200);
  g_assert_false(app.editors.inlay_peek);
  /* With the setting on, holding hides them. */
  app.settings.inlay_hints = TRUE;
  inlay_apply_setting(tab);
  g_assert_true(inlay_hints_come(tab));
  on_peek_key(NULL, GDK_KEY_Control_R, 0, GDK_ALT_MASK, &app);
  run_for(INLAY_PEEK_MS + 100);
  text = inlay_text(tab);
  g_assert_cmpstr(text, ==, "");
  g_free(text);
  on_peek_release(NULL, GDK_KEY_Control_R, 0, GDK_CONTROL_MASK | GDK_ALT_MASK, &app);
  g_assert_true(inlay_hints_come(tab));
  app.settings.inlay_hints = FALSE;
  page_test_tab_count = 0;
  free_tab(tab);
}

/* The symbols come as a tree; the breadcrumbs show the file and the symbols around the cursor; a
 * flat list (SymbolInformation) is nested by the ranges. */
static void test_symbols(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/shapes.go", "class Shape\n  fn area\n  fn draw\nend\nfn main\n");
  GtkTextIter iter;
  GPtrArray *roots;
  char *text;

  gtk_source_buffer_set_language(
      tab->buffer, gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), "go"));
  app.settings.breadcrumbs = TRUE;
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  for (gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
       !symbols_roots(tab) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  roots = symbols_roots(tab);
  g_assert_nonnull(roots);
  g_assert_cmpuint(roots->len, ==, 2);
  g_assert_cmpstr(((Sym *)roots->pdata[0])->name, ==, "Shape");
  g_assert_cmpuint(((Sym *)roots->pdata[0])->children->len, ==, 2);
  g_assert_cmpstr(((Sym *)roots->pdata[1])->name, ==, "main");

  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &iter, 2, 5);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  breadcrumbs_update(tab);
  text = breadcrumbs_text(tab);
  g_assert_true(g_str_has_suffix(text, "shapes.go › Shape › draw"));
  g_free(text);

  JsonNode *flat = json_from_string(
      "[{\"name\":\"inner\",\"kind\":12,\"location\":{\"uri\":\"file:///x\",\"range\":{\"start\":{\"line\":1,"
      "\"character\":2},\"end\":{\"line\":1,\"character\":9}}}},{\"name\":\"Outer\",\"kind\":5,\"location\":{"
      "\"uri\":\"file:///x\",\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":3,"
      "\"character\":3}}}}]",
      NULL);
  Where where = { tab, FALSE, -1, FALSE, 0 };
  GPtrArray *nested = symbols_from_information(&where, json_node_get_array(flat));
  g_assert_cmpuint(nested->len, ==, 1);
  g_assert_cmpstr(((Sym *)nested->pdata[0])->name, ==, "Outer");
  g_assert_cmpstr(((Sym *)((Sym *)nested->pdata[0])->children->pdata[0])->name, ==, "inner");
  g_ptr_array_unref(nested);
  json_node_unref(flat);
  free_tab(tab);
}

/* An answer's position on the editor's line and character: on an ASCII line as it is (past its end:
 * the end), on another one counted in the server's units, past the last line the end of the text. */
static void test_symbol_positions(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/positions.c", "a \xc4\x9f\xf0\x9f\x98\x80 b\nxy\n");
  Where utf16 = { tab, TRUE, -1, FALSE, 0 }, utf8 = { tab, FALSE, -1, FALSE, 0 };
  int line, column;
  JsonNode *at;

  at = json_from_string("{\"line\":0,\"character\":5}", NULL); /* after the emoji: 2 UTF-16 units */
  symbols_position(&utf16, at, &line, &column);
  g_assert_cmpint(line, ==, 0);
  g_assert_cmpint(column, ==, 4);
  json_node_unref(at);
  at = json_from_string("{\"line\":0,\"character\":3}", NULL); /* inside the 2 bytes of the ğ */
  symbols_position(&utf8, at, &line, &column);
  g_assert_cmpint(column, ==, 2);
  json_node_unref(at);
  at = json_from_string("{\"line\":1,\"character\":99}", NULL);
  symbols_position(&utf16, at, &line, &column);
  g_assert_cmpint(line, ==, 1);
  g_assert_cmpint(column, ==, 2);
  json_node_unref(at);
  at = json_from_string("{\"line\":1,\"character\":1}", NULL); /* the same line again */
  symbols_position(&utf16, at, &line, &column);
  g_assert_cmpint(column, ==, 1);
  json_node_unref(at);
  at = json_from_string("{\"line\":9,\"character\":0}", NULL);
  symbols_position(&utf16, at, &line, &column);
  g_assert_cmpint(line, ==, 2);
  g_assert_cmpint(column, ==, 0);
  json_node_unref(at);
  free_tab(tab);
}

/* A big documentSymbol answer (>= SYMBOLS_IN_THREAD) is built off the main thread without blocking
 * and still populates symbols_roots(); freeing the tab cancels an in-flight build safely. */
static void test_symbols_in_thread(void)
{
  GString *text = g_string_new(NULL), *json = g_string_new("[");

  /* Line 1 has a character outside the BMP before its name: two UTF-16 units, one character. */
  for (int i = 0; i < SYMBOLS_IN_THREAD + 100; i++)
    g_string_append_printf(text, i == 1 ? "/* \U0001F600 */ int f%d(void) {}\n" : "int f%d(void) {}\n", i);
  Tab *tab = new_tab(TEST_TMP "/t-code-test/many.c", text->str);
  for (int i = 0; i < SYMBOLS_IN_THREAD + 100; i++)
    g_string_append_printf(json,
                           "%s{\"name\":\"f%d\",\"kind\":12,\"range\":{\"start\":{\"line\":%d,\"character\":0},"
                           "\"end\":{\"line\":%d,\"character\":10}},\"selectionRange\":{\"start\":{\"line\":%d,"
                           "\"character\":%d},\"end\":{\"line\":%d,\"character\":6}}}",
                           i ? "," : "", i, i, i, i, i == 1 ? 13 : 4, i);
  g_string_append_c(json, ']');
  g_string_free(text, TRUE);

  JsonNode *result = json_from_string(json->str, NULL);
  Symbols *s = symbols_of(tab);
  SymbolsAsking *a = g_new0(SymbolsAsking, 1);
  s->asking = g_cancellable_new();
  a->symbols = s;
  a->cancel = g_object_ref(s->asking);
  a->changes = tab->view->changes;
  a->utf16 = TRUE;

  symbols_on_answer(result, a);
  json_node_unref(result); /* worker holds its own ref */
  for (gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
       !symbols_roots(tab) && g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  GPtrArray *roots = symbols_roots(tab);
  g_assert_nonnull(roots);
  g_assert_cmpuint(roots->len, ==, SYMBOLS_IN_THREAD + 100);
  g_assert_cmpstr(((Sym *)roots->pdata[0])->name, ==, "f0");
  g_assert_cmpint(((Sym *)roots->pdata[0])->name_column, ==, 4);
  g_assert_cmpint(((Sym *)roots->pdata[1])->name_column, ==, 12); /* UTF-16 unit 13 is character 12 */
  g_assert_cmpint(((Sym *)roots->pdata[2])->end_column, ==, 10);
  g_assert_cmpstr(((Sym *)roots->pdata[roots->len - 1])->name, ==, "f599");

  /* Closing the tab while another big build is in flight must not touch freed state. */
  result = json_from_string(json->str, NULL);
  a = g_new0(SymbolsAsking, 1);
  s->asking = g_cancellable_new();
  a->symbols = s;
  a->cancel = g_object_ref(s->asking);
  a->changes = tab->view->changes;
  a->utf16 = TRUE;
  symbols_on_answer(result, a);
  json_node_unref(result);
  free_tab(tab);
  run_for(50);
  g_string_free(json, TRUE);
}

/* Waits until the hierarchy's text holds part (or 5 seconds pass); returns it. */
static char *hierarchy_waiting_for(const char *part)
{
  char *text = NULL;

  for (gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC; g_get_monotonic_time() < until;) {
    g_free(text);
    text = hierarchy_text();
    if (strstr(text, part))
      break;
    g_main_context_iteration(NULL, FALSE);
  }
  return text;
}

/* Callers of the function at the cursor, their callers as their rows show; callees; a type's
 * supertypes; a server without a hierarchy says so. */
static void test_hierarchy(void)
{
  GtkWidget *panel = g_object_ref_sink(hierarchy_panel(&app));
  Tab *tab = new_tab(TEST_TMP "/t-code-test/hier.go", "main: run parse\nrun: parse\nparse:\n");
  Tab *c = new_tab(TEST_TMP "/t-code-test/hier.c", "int x;\n");
  GtkTextIter iter;
  char *text;

  gtk_source_buffer_set_language(
      tab->buffer, gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), "go"));
  picker_test_tab = tab; /* find_tab finds it */
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, 2);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);

  hierarchy_show(tab, FALSE);
  text = hierarchy_waiting_for("run hier.go:2");
  g_assert_true(g_str_has_prefix(text, "[Callers of parse]\nparse hier.go:3\n  main hier.go:1\n  run hier.go:2\n"));
  g_free(text);

  hierarchy_set_up(FALSE);
  text = hierarchy_waiting_for("[Calls from parse]");
  g_assert_cmpstr(text, ==, "[Calls from parse]\nparse hier.go:3\n"); /* it calls nothing */
  g_free(text);

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, 1);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  hierarchy_set_up(TRUE);
  hierarchy_show(tab, TRUE);
  text = hierarchy_waiting_for("  parse hier.go:3");
  g_assert_true(g_str_has_prefix(text, "[Supertypes of run]\nrun hier.go:2\n  parse hier.go:3\n"));
  g_free(text);

  /* Follow: the cursor resting on a function shows its callers; nowhere, a row's own symbol, a
   * hidden panel or Follow off leave the tree. */
  page_test_tabs[0] = tab;
  page_test_tab_count = 1;
  panel_test_shown = TRUE;
  hierarchy_show(tab, FALSE);
  g_free(hierarchy_waiting_for("[Callers of run]"));
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, 2);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  hierarchy_cursor_moved(tab);
  text = hierarchy_waiting_for("  run hier.go:2");
  g_assert_true(g_str_has_prefix(text, "[Callers of parse]\nparse hier.go:3\n  main hier.go:1\n  run hier.go:2\n"));
  g_free(text);

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, 3); /* an empty line */
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  hierarchy_cursor_moved(tab);
  for (gint64 until = g_get_monotonic_time() + G_USEC_PER_SEC / 4; g_get_monotonic_time() < until;)
    g_main_context_iteration(NULL, FALSE);
  text = hierarchy_text();
  g_assert_true(g_str_has_prefix(text, "[Callers of parse]\n"));
  g_free(text);

  hier_on_activate(NULL, 1, NULL); /* the row of main opens it */
  g_assert_cmpstr(opened_path, ==, TEST_TMP "/t-code-test/hier.go");
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &iter, 0);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &iter);
  guint asked = hier.following;
  hierarchy_cursor_moved(tab); /* resting where the row went: not followed */
  g_assert_cmpuint(hier.following, ==, asked);
  hierarchy_cursor_moved(tab); /* resting there again: followed */
  text = hierarchy_waiting_for("[Callers of main]");
  g_assert_true(g_str_has_prefix(text, "[Callers of main]\nmain hier.go:1\n"));
  g_free(text);

  asked = hier.following;
  panel_test_shown = FALSE;
  hierarchy_cursor_moved(tab);
  panel_test_shown = TRUE;
  gtk_toggle_button_set_active(hier.follow, FALSE);
  hierarchy_cursor_moved(tab);
  g_assert_cmpuint(hier.following, ==, asked);
  gtk_toggle_button_set_active(hier.follow, TRUE);
  panel_test_shown = FALSE;
  page_test_tab_count = 0;

  lsp_open(c); /* the C server here offers no hierarchy */
  g_assert_true(server_agrees(c));
  hierarchy_show(c, FALSE);
  text = hierarchy_text();
  g_assert_cmpstr(text, ==, "[]\n(The language server has no call hierarchy for this file.)\n");
  g_free(text);
  picker_test_tab = NULL;
  free_tab(c);
  free_tab(tab);
  g_object_unref(panel);
}

/* Feeds the server's $/progress for token (JSON: "a" or 7) to tab's server. */
static void send_progress(Tab *tab, const char *token, const char *value)
{
  char *body = g_strdup_printf("{\"method\":\"$/progress\",\"params\":{\"token\":%s,\"value\":%s}}", token, value);
  JsonNode *message = json_from_string(body, NULL);

  progress(doc_of(tab)->lsp, message);
  json_node_unref(message);
  g_free(body);
}

/* The status bar's progress follows each token's begin, reports and end, the one that spoke last
 * first; the server's name comes before it. */
static void test_progress(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/progress.c", "x\n");
  char *text;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  g_assert_null(lsp_progress(&app)); /* ready and idle */
  send_progress(tab, "\"a\"", "{\"kind\":\"begin\",\"title\":\"Indexing\",\"percentage\":0}");
  send_progress(tab, "\"a\"", "{\"kind\":\"report\",\"message\":\"3/10\",\"percentage\":30}");
  text = lsp_progress(&app);
  g_assert_cmpstr(text, ==, SELF_NAME ": Indexing 30% (3/10)");
  g_free(text);
  send_progress(tab, "7", "{\"kind\":\"begin\",\"title\":\"Loading\"}");
  text = lsp_progress(&app);
  g_assert_cmpstr(text, ==, SELF_NAME ": Loading");
  g_free(text);
  send_progress(tab, "7", "{\"kind\":\"end\"}");
  text = lsp_progress(&app);
  g_assert_cmpstr(text, ==, SELF_NAME ": Indexing 30% (3/10)"); /* the other one still runs */
  g_free(text);
  send_progress(tab, "\"a\"", "{\"kind\":\"end\"}");
  g_assert_null(lsp_progress(&app));
  send_progress(tab, "\"b\"", "{\"kind\":\"begin\",\"title\":\"Fetching\"}");
  lsp_server_stop(doc_of(tab)->lsp); /* its work ends with it, without an "end" */
  g_assert_null(lsp_progress(&app));
  free_tab(tab);
}

/* settings.server_open_files limits the open files as MAX_OPEN_DOCS does when it is not set. */
static void test_open_files_setting(void)
{
  Tab *tabs[3];

  app.settings.server_open_files = 2;
  for (int i = 0; i < 3; i++) {
    char *path = g_strdup_printf(TEST_TMP "/t-code-test/limit%d.c", i);
    tabs[i] = new_tab(path, "int y;\n");
    lsp_open(tabs[i]);
    g_assert_true(server_agrees(tabs[i]));
    g_free(path);
  }
  g_assert_false(lsp_has(tabs[0]));
  g_assert_true(lsp_has(tabs[1]));
  g_assert_true(lsp_has(tabs[2]));
  for (int i = 0; i < 3; i++)
    free_tab(tabs[i]);
  app.settings.server_open_files = 0;
}

/* clangd's --malloc-trim, given only where it is glibc's */
#ifdef __GLIBC__
#define TRIM(flag) flag
#else
#define TRIM(flag) ""
#endif

/* clangd's flags follow settings.clangd: t-code's defaults, clangd's own (nothing passed but what
 * cannot be left out), and the extra flags last; flags that do not parse are left out. */
static void test_clangd_flags(void)
{
  App t = { 0 };
  char **flags, *joined;

  t.settings.clangd.background_index = TRUE;
  t.settings.clangd.threads = 2;
  t.settings.clangd.pch_on_disk = TRUE;
  t.settings.clangd.limit_results = 50;
  t.settings.clangd.malloc_trim = TRUE;
  t.settings.clangd.extra = g_strdup("--header-insertion=never --log='verbose'");
  flags = server_clangd_flags(&t);
  joined = g_strjoinv(" ", flags);
  g_assert_cmpstr(joined, ==,
                  "--background-index --pch-storage=disk -j=2 --limit-results=50 " TRIM(
                      "--malloc-trim ") "--clang-tidy=false"
                                        " --header-insertion=never --log=verbose");
  g_free(joined);
  g_strfreev(flags);

  App plain = { 0 };
  plain.settings.clangd.background_index = TRUE;
  plain.settings.clangd.malloc_trim = TRUE;
  plain.settings.clang_tidy = TRUE;
  flags = server_clangd_flags(&plain);
  joined = g_strjoinv(" ", flags);
  g_assert_cmpstr(joined, ==, "--background-index " TRIM("--malloc-trim ") "--clang-tidy");
  g_free(joined);
  g_strfreev(flags);

  g_free(t.settings.clangd.extra);
  t.settings.clangd.extra = g_strdup("--log='unclosed");
  t.settings.clangd.background_index = FALSE;
  t.settings.clangd.malloc_trim = FALSE;
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "clangd's extra flags are left out*");
  flags = server_clangd_flags(&t);
  g_test_assert_expected_messages();
  joined = g_strjoinv(" ", flags);
  g_assert_cmpstr(joined, ==,
                  "--background-index=false --pch-storage=disk -j=2 --limit-results=50 " TRIM(
                      "--malloc-trim=false ") "--clang-tidy=false");
  g_free(joined);
  g_strfreev(flags);
  g_free(t.settings.clangd.extra);
}

/* GLIBC_TUNABLES for clangd: the settings' arenas and mmap threshold, after what is inherited, which
 * wins; nothing when neither is asked for. */
static void test_clangd_tunables(void)
{
  App t = { 0 };
  char *tunables;

  g_assert_null(server_clangd_tunables(&t, NULL));
  g_assert_null(server_clangd_tunables(&t, "glibc.malloc.tcache_count=0"));
  t.settings.clangd.arenas = 1;
  t.settings.clangd.mmap_threshold_kb = 64;
  tunables = server_clangd_tunables(&t, NULL);
  g_assert_cmpstr(tunables, ==, "glibc.malloc.arena_max=1:glibc.malloc.mmap_threshold=65536");
  g_free(tunables);
  tunables = server_clangd_tunables(&t, "glibc.malloc.arena_max=4");
  g_assert_cmpstr(tunables, ==, "glibc.malloc.arena_max=4:glibc.malloc.mmap_threshold=65536");
  g_free(tunables);
  g_assert_null(server_clangd_tunables(&t, "glibc.malloc.arena_max=4:glibc.malloc.mmap_threshold=1"));
}

/* The preamble folder is t-code's own (by pid); folders of processes that are gone go with their
 * files, other folders stay. */
static void test_preamble_dir(void)
{
  char *cache = g_dir_make_tmp("t-code-cache-XXXXXX", NULL);
  char *top = g_build_filename(cache, "t-code", "preambles", NULL);
  char *gone = g_build_filename(top, "999999999", NULL), *kept = g_build_filename(top, "keep", NULL);
  char *file = g_build_filename(gone, "preamble-1.pch", NULL), *dir;
  char *own = g_strdup_printf("%s/%d", top, (int)getpid());

  g_mkdir_with_parents(gone, 0700);
  g_mkdir_with_parents(kept, 0700);
  g_file_set_contents(file, "pch", -1, NULL);
  dir = server_preamble_dir(cache);
  g_assert_cmpstr(dir, ==, own);
  g_assert_true(g_file_test(own, G_FILE_TEST_IS_DIR));
  g_assert_false(g_file_test(gone, G_FILE_TEST_EXISTS));
  g_assert_true(g_file_test(kept, G_FILE_TEST_IS_DIR));
  g_rmdir(own);
  g_rmdir(kept);
  g_rmdir(top);
  char *tcode = g_path_get_dirname(top);
  g_rmdir(tcode);
  g_rmdir(cache);
  g_free(tcode);
  g_free(dir);
  g_free(own);
  g_free(file);
  g_free(kept);
  g_free(gone);
  g_free(top);
  g_free(cache);
}

/* At most MAX_OPEN_DOCS files stay open in clangd at once; touching an evicted tab re-opens it. */
static void test_lru_pool(void)
{
  Tab *tabs[MAX_OPEN_DOCS + 2];

  for (int i = 0; i < MAX_OPEN_DOCS + 2; i++) {
    char *path = g_strdup_printf(TEST_TMP "/t-code-test/lru%d.c", i);
    char *text = g_strdup_printf("int x%d;\n", i);
    tabs[i] = new_tab(path, text);
    lsp_open(tabs[i]);
    g_assert_true(server_agrees(tabs[i]));
    g_free(text);
    g_free(path);
  }
  /* The oldest two were evicted with didClose; the newest MAX_OPEN_DOCS stay open. */
  g_assert_false(lsp_has(tabs[0]));
  g_assert_false(lsp_has(tabs[1]));
  for (int i = 2; i < MAX_OPEN_DOCS + 2; i++)
    g_assert_true(lsp_has(tabs[i]));

  /* Touching tabs[2] makes it newest; touching evicted tabs[0] re-opens it and evicts tabs[3]. */
  lsp_touch(tabs[2]);
  lsp_touch(tabs[0]);
  g_assert_true(lsp_has(tabs[0]));
  g_assert_true(server_agrees(tabs[0]));
  g_assert_true(lsp_has(tabs[2]));
  g_assert_false(lsp_has(tabs[3]));

  for (int i = 0; i < MAX_OPEN_DOCS + 2; i++)
    free_tab(tabs[i]);
}

static gboolean has_crashed(gconstpointer lsp)
{
  return ((const Lsp *)lsp)->crashes > 0;
}

/* A server that crashes starts again, and gets the files again. */
static void test_crash(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/crash.c", "x\n");
  GtkTextIter start;

  lsp_stop(&app);
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*stopped by itself (run 1 of 4)*"); /* in the log */
  start = iter_at(tab, 0, 0);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &start, "CRASH ", -1);
  assert_soon(has_crashed, app.lsp);
  start = iter_at(tab, 0, 0);
  GtkTextIter end = iter_at(tab, 0, 6);
  gtk_text_buffer_delete(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  g_assert_true(server_agrees(tab)); /* the restarted server has "x" */
  run_for(700);                      /* the report waits up to 500 ms for the end of stderr */
  g_test_assert_expected_messages();
  g_assert_cmpint(app.lsp->crashes, ==, 1);
  free_tab(tab);
}

/* A file with text in a folder. */
static void put(const char *folder, const char *name, const char *text)
{
  char *path = g_build_filename(folder, name, NULL), *parent = g_path_get_dirname(path);

  g_mkdir_with_parents(parent, 0700);
  g_assert_true(g_file_set_contents(path, text, -1, NULL));
  g_free(parent);
  g_free(path);
}

/* The compilation database is looked for like clangd does, upwards from the file; a misspelled one
 * is found between the file and the project folder; the system headers under a sysroot. */
static void test_compile_db(void)
{
  char *root = g_dir_make_tmp("t-code-db-XXXXXX", NULL), *file = g_build_filename(root, "src", "main.c", NULL);
  char *found;

  put(root, "src/main.c", "int main(void) {}\n");
  g_assert_null(compile_db_find(file));
  g_assert_null(compile_db_misnamed(file, root));

  put(root, "compile-flags.txt", "-I/usr/include/glib-2.0\n");
  g_assert_null(compile_db_find(file));
  found = compile_db_misnamed(file, root);
  g_assert_true(g_str_has_suffix(found, "/compile-flags.txt"));
  g_free(found);

  put(root, "build/compile_commands.json", "[]\n");
  found = compile_db_find(file);
  g_assert_true(g_str_has_suffix(found, "/build/compile_commands.json"));
  g_free(found);
  put(root, "src/compile_flags.txt", "-Wall\n"); /* nearer to the file */
  found = compile_db_find(file);
  g_assert_true(g_str_has_suffix(found, "/src/compile_flags.txt"));
  g_free(found);

  g_assert_false(compile_db_system_headers(root, FALSE)); /* no C library there */
  put(root, "usr/include/stdio.h", "");
  g_assert_true(compile_db_system_headers(root, FALSE));
  g_assert_false(compile_db_system_headers(root, TRUE)); /* nor a C++ one */
  put(root, "usr/include/c++/14/vector", "");
  g_assert_true(compile_db_system_headers(root, TRUE));
#ifdef G_OS_WIN32 /* no /usr/include there: the headers of the gcc that built this */
  g_assert_true(compile_db_system_headers("/", FALSE));
  g_assert_true(compile_db_system_headers("/", TRUE));
#endif

  g_free(file);
  g_free(root); /* left in the temporary folder */
}

/* A header not found shows a hint: the C library's headers when they are not installed, else no
 * compile flags (naming the misspelled file); a compile_flags.txt hides it; a restart gives the
 * server the open files again. */
static void test_flags_hint(void)
{
  char *root = g_dir_make_tmp("t-code-hint-XXXXXX", NULL), *file = g_build_filename(root, "main.c", NULL);
  char *old_root = app.project.root, *hint;
  Tab *tab;

  const char *problem = NULL;

  put(root, "main.c", "");
  put(root, "compile-flags.txt", "-Iinclude\n");
  app.project.root = root;
  sysroot = root; /* no C library headers there */
  tab = new_tab(file, "#include <missing.h>\n");
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  hint = lsp_flags_hint(&app, &problem);
  g_assert_cmpstr(problem, ==, "No C headers");
#ifdef G_OS_WIN32
  g_assert_nonnull(strstr(hint, "pacman -S mingw-w64-ucrt-x86_64-gcc"));
#else
  g_assert_nonnull(strstr(hint, "sudo apt install build-essential"));
#endif
  g_free(hint);

  put(root, "usr/include/stdio.h", "");
  hint = lsp_flags_hint(&app, &problem);
  g_assert_cmpstr(problem, ==, "No compile flags");
  g_assert_nonnull(strstr(hint, "\"compile-flags.txt\": rename it to compile_flags.txt"));
  g_free(hint);
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) {
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    hint = lsp_flags_hint(&app, &problem);
    g_assert_cmpstr(problem, ==, "No compile flags"); /* a key: the status bar translates it */
    g_assert_nonnull(strstr(hint, "\"compile-flags.txt\" dosyasını okumaz: adını compile_flags.txt yapın"));
    g_free(hint);
    i18n_load_file(NULL);
  }

  put(root, "compile_flags.txt", "-Iinclude\n");
  g_assert_null(lsp_flags_hint(&app, &problem));
  sysroot = "/";

  lsp_restart(&app);
  g_assert_false(lsp_has(tab));
  diagnostics_clear(tab);
  g_assert_true(server_agrees(tab)); /* the new server got the file */
  g_assert_true(lsp_has(tab));

  lsp_close(tab);
  free_tab(tab);
  app.project.root = old_root;
  g_free(file);
  g_free(root);
}

/* Opening and closing a file many times leaves nothing behind. A leak grows the heap in every round;
 * a buffer that once reaches a bigger size (the channel's, when the server's answers pile up for a
 * moment, as Windows' pipe threads can make them) grows it in one round only: after a round to warm
 * up, two rounds are measured and the smaller growth must be small. */
static void test_churn(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/churn.c", "int x;\n");
  size_t mark[3] = { 0 };

  /* The buffer's undo history grows with every edit: that is not the client's. */
  gtk_text_buffer_set_enable_undo(GTK_TEXT_BUFFER(tab->buffer), FALSE);
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  for (int round = 0; round < 3; round++) {
    if (round > 0)
      mark[round - 1] = heap_used();
    for (int i = 0; i < 200; i++) {
      GtkTextIter start, end;
      lsp_close(tab);
      /* The last answer is not the one to wait for: each round waits for the server, or
             * the messages not yet read would pile up and look like a leak. */
      diagnostics_clear(tab);
      lsp_open(tab);
      g_assert_true(server_agrees(tab));
      start = iter_at(tab, 0, 0);
      gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &start, "a", -1);
      g_assert_true(server_agrees(tab));
      start = iter_at(tab, 0, 0);
      end = iter_at(tab, 0, 1);
      gtk_text_buffer_delete(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
      g_assert_true(server_agrees(tab));
    }
  }
  mark[2] = heap_used();
  gssize first = (gssize)(mark[1] - mark[0]), second = (gssize)(mark[2] - mark[1]);
  g_test_message("heap grew by %zd and %zd bytes", (ssize_t)first, (ssize_t)second);
  g_assert_cmpint(MIN(first, second), <, 8 * 1024); /* a leak of 130 bytes a round is 26 KB in each */
  free_tab(tab);
}

/* Typing "(" (which closes itself) asks for the parameter hint from between the two brackets. */
static void test_signature_position(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/signature.c", "f");
  GtkTextIter end;
  gint64 deadline;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(tab->buffer), &end);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &end);
  g_assert_true(on_typing_key(NULL, GDK_KEY_parenleft, 0, 0, tab));
  for (deadline = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
       !g_str_has_prefix(server_text(tab) ? server_text(tab) : "", "signature") && g_get_monotonic_time() < deadline;)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpstr(server_text(tab), ==, "signature at 0:2"); /* f(|), not f()| */
  free_tab(tab);
}

/* Completion, hints and edits --------------------------------------------------------------- */

static JsonNode *json_of(const char *json)
{
  JsonParser *parser = json_parser_new();
  JsonNode *node;

  g_assert_true(json_parser_load_from_data(parser, json, -1, NULL));
  node = json_node_copy(json_parser_get_root(parser));
  g_object_unref(parser);
  return node;
}

/* clangd's items: the name without its "•", the parameters apart, the snippet; typing filters
 * them, best match first. */
static void test_completion_items(void)
{
  TcodeCompletion *provider = g_object_new(TCODE_TYPE_COMPLETION, NULL);
  JsonNode *answer = json_of(
      "{\"isIncomplete\":true,\"items\":["
      "{\"label\":\" print_all(int n)\",\"labelDetails\":{\"detail\":\"(int n)\"},\"detail\":\"void\","
      "\"kind\":3,\"sortText\":\"2\",\"filterText\":\"print_all\",\"insertTextFormat\":2,"
      "\"textEdit\":{\"newText\":\"print_all(${1:int n})\",\"range\":{\"start\":{\"line\":0,\"character\":0},"
      "\"end\":{\"line\":0,\"character\":2}}}},"
      "{\"label\":\"•printf\",\"kind\":3,\"sortText\":\"1\",\"filterText\":\"printf\",\"insertText\":\"printf\","
      "\"additionalTextEdits\":[{\"newText\":\"#include <stdio.h>\\n\",\"range\":{\"start\":{\"line\":0,"
      "\"character\":0},\"end\":{\"line\":0,\"character\":0}}}]},"
      "{\"label\":\"value\",\"kind\":6,\"sortText\":\"3\"}]}");
  TcodeProposal *first;

  take_answer(provider, answer, "pr");
  g_assert_true(provider->incomplete);
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(provider->shown)), ==, 2); /* not "value" */
  first = g_list_model_get_item(G_LIST_MODEL(provider->shown), 0);
  g_assert_cmpstr(first->label, ==, "printf"); /* the "•" (an #include comes with it) is gone */
  g_assert_nonnull(first->more);
  g_object_unref(first);

  refill(provider, "pra"); /* "print_all": p, r, then a */
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(provider->shown)), ==, 1);
  first = g_list_model_get_item(G_LIST_MODEL(provider->shown), 0);
  g_assert_cmpstr(first->label, ==, "print_all");
  g_assert_cmpstr(first->params, ==, "(int n)");
  g_assert_cmpstr(first->detail, ==, "void");
  g_assert_true(first->snippet);
  g_assert_cmpstr(first->text, ==, "print_all(${1:int n})");
  g_assert_nonnull(first->edit_start);
  g_object_unref(first);

  refill(provider, "");
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(provider->shown)), ==, 3);
  json_node_unref(answer);
  g_object_unref(provider);
}

/* A member after "." on a pointer: clangd's edit starts at the "." and the proposal makes it "->". */
static void test_completion_arrow(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/arrow.c", "void f(struct P *p) { p.y }\n");
  JsonNode *item =
      json_of("{\"label\":\" yy\",\"kind\":5,\"filterText\":\"yy\",\"textEdit\":{\"newText\":\"->yy\","
              "\"range\":{\"start\":{\"line\":0,\"character\":23},\"end\":{\"line\":0,\"character\":25}}}}");
  TcodeProposal *p = proposal_new(item);
  GtkTextIter begin, end;
  char *text;

  g_assert_cmpstr(p->filter, ==, "yy");                                                 /* typing "y" still finds it */
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &begin, 0, 24); /* the word "y" */
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &end, 0, 25);
  insert_proposal(tab, p, &begin, &end);
  text = text_of(tab);
  g_assert_cmpstr(text, ==, "void f(struct P *p) { p->yy }\n");
  g_free(text);
  g_object_unref(p);
  json_node_unref(item);
  free_tab(tab);
}

/* Tab takes a proposal (also inside a function's parameters, where the snippet would take it);
 * Shift+Tab and Ctrl+Tab do not. Before the list is built the view has no rows to hand it to. */
static void test_completion_tab(void)
{
  TcodeCompletion *provider = g_object_new(TCODE_TYPE_COMPLETION, NULL);
  GtkWidget *view = gtk_source_view_new();

  g_object_ref_sink(view);
  g_assert_true(key_activates(GTK_SOURCE_COMPLETION_PROVIDER(provider), NULL, NULL, GDK_KEY_Tab, 0));
  g_assert_true(key_activates(GTK_SOURCE_COMPLETION_PROVIDER(provider), NULL, NULL, GDK_KEY_Tab, GDK_LOCK_MASK));
  g_assert_false(key_activates(GTK_SOURCE_COMPLETION_PROVIDER(provider), NULL, NULL, GDK_KEY_Tab, GDK_SHIFT_MASK));
  g_assert_false(key_activates(GTK_SOURCE_COMPLETION_PROVIDER(provider), NULL, NULL, GDK_KEY_Tab, GDK_CONTROL_MASK));
  g_assert_false(key_activates(GTK_SOURCE_COMPLETION_PROVIDER(provider), NULL, NULL, GDK_KEY_Return, 0));
  g_assert_false(key_activates(GTK_SOURCE_COMPLETION_PROVIDER(provider), NULL, NULL, GDK_KEY_a, 0));
  g_assert_null(list_box(view));
  g_object_unref(view);
  g_object_unref(provider);
}

/* Insane Minimal mode: typing opens no list, Ctrl+Space lets it open until the word ends; the corner is the
 * bottom right, and the top right while the cursor is there. */
static void test_completion_minimal(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/minimal.c", "x\n");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GObject *completion = G_OBJECT(gtk_source_view_get_completion(tab->source));
  GtkWidget *window = gtk_window_new();
  GdkRectangle place;
  GtkTextIter at;

  g_assert_null(g_object_get_data(completion, "t-code-blocked"));
  app.settings.minimal = TRUE;
  editor_view_apply_settings(tab);
  editor_view_apply_settings(tab); /* applied again: blocked once */
  g_assert_nonnull(g_object_get_data(completion, "t-code-blocked"));
  completion_show(tab);
  g_assert_null(g_object_get_data(completion, "t-code-blocked"));
  gtk_text_buffer_insert_at_cursor(buffer, "y", -1); /* the word goes on */
  g_assert_null(g_object_get_data(completion, "t-code-blocked"));
  gtk_text_buffer_insert_at_cursor(buffer, ".", -1);
  g_assert_nonnull(g_object_get_data(completion, "t-code-blocked"));
  completion_show(tab);
  gtk_text_buffer_get_start_iter(buffer, &at); /* the cursor went elsewhere */
  gtk_text_buffer_place_cursor(buffer, &at);
  g_assert_nonnull(g_object_get_data(completion, "t-code-blocked"));

  gtk_window_set_default_size(GTK_WINDOW(window), 800, 600);
  gtk_window_set_child(GTK_WINDOW(window), tab->page);
  gtk_window_present(GTK_WINDOW(window));
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  while (gtk_widget_get_height(GTK_WIDGET(tab->source)) < 300 && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, FALSE);
  int width = gtk_widget_get_width(GTK_WIDGET(tab->source)), height = gtk_widget_get_height(GTK_WIDGET(tab->source));
  g_assert_cmpint(height, >=, 300);
  corner_place(tab, 200, 100, &place);
  g_assert_cmpint(place.x + place.width, ==, width - MARGIN_X);
  g_assert_cmpint(place.y + place.height, ==, height - MARGIN_Y);
  corner_place(tab, width, height, &place); /* as big as the view: over the cursor either way */
  g_assert_cmpint(place.x, ==, 0);
  g_assert_cmpint(place.y, ==, MARGIN_Y);

  app.settings.minimal = FALSE;
  editor_view_apply_settings(tab);
  g_assert_null(g_object_get_data(completion, "t-code-blocked"));
  gtk_window_set_child(GTK_WINDOW(window), NULL);
  gtk_window_destroy(GTK_WINDOW(window));
  free_tab(tab);
}

/* Long signatures and types are cut, by characters, so the list stays narrow. */
static void test_completion_shorten(void)
{
  char *text = shorten("g_application_add_main_option(GApplication *application)", 32);

  g_assert_cmpstr(text, ==, "g_application_add_main_option(G…");
  g_assert_cmpint(g_utf8_strlen(text, -1), ==, 32);
  g_free(text);
  text = shorten("const GActionEntry[1]", 30);
  g_assert_cmpstr(text, ==, "const GActionEntry[1]");
  g_free(text);
  text = shorten("çöğüşı", 4);
  g_assert_cmpstr(text, ==, "çöğ…");
  g_free(text);
  g_assert_null(shorten(NULL, 4));
}

/* The argument being typed is bold; overloads are counted. */
static void test_signature_markup(void)
{
  JsonNode *offsets =
      json_of("{\"activeSignature\":1,\"activeParameter\":1,\"signatures\":["
              "{\"label\":\"f(int a)\",\"parameters\":[{\"label\":[2,7]}]},"
              "{\"label\":\"f(int a, char *b) -> int\",\"parameters\":[{\"label\":[2,7]},"
              "{\"label\":[9,16]}],\"documentation\":{\"kind\":\"plaintext\",\"value\":\"Does f.\"}}]}");
  JsonNode *names = json_of("{\"signatures\":[{\"label\":\"g(x, y)\",\"activeParameter\":0,"
                            "\"parameters\":[{\"label\":\"x\"},{\"label\":\"y\"}]}]}");
  JsonNode *none = json_of("{\"signatures\":[]}");
  char *markup = hint_markup(offsets);

  g_assert_nonnull(strstr(markup, "2/2"));
  char *want = g_strdup_printf("f(int a, <b><span foreground=\"%s\">char *b</span></b>) -&gt; int",
                               palette_hex(PAL_INFO)); /* the theme's */
  g_assert_nonnull(strstr(markup, want));
  g_free(want);
  g_assert_nonnull(strstr(markup, "Does f."));
  g_free(markup);
  markup = hint_markup(names);
  want = g_strdup_printf("g(<b><span foreground=\"%s\">x</span></b>, y)", palette_hex(PAL_INFO));
  g_assert_nonnull(strstr(markup, want));
  g_free(want);
  g_free(markup);
  g_assert_null(hint_markup(none));
  json_node_unref(none);
  json_node_unref(names);
  json_node_unref(offsets);
}

/* Edits land where the server meant them, whatever the earlier ones did; two at one place keep
 * their order. */
static void test_edits(void)
{
  const char *edits_json = "[{\"range\":{\"start\":{\"line\":0,\"character\":4},\"end\":{\"line\":0,\"character\":5}},"
                           "\"newText\":\"value\"},"
                           "{\"range\":{\"start\":{\"line\":1,\"character\":0},\"end\":{\"line\":1,\"character\":0}},"
                           "\"newText\":\"A\"},"
                           "{\"range\":{\"start\":{\"line\":1,\"character\":0},\"end\":{\"line\":1,\"character\":0}},"
                           "\"newText\":\"B\"},"
                           "{\"range\":{\"start\":{\"line\":1,\"character\":7},\"end\":{\"line\":1,\"character\":8}},"
                           "\"newText\":\"value\"}]";
  JsonNode *edits = json_of(edits_json);
  Tab *tab = new_tab(TEST_TMP "/t-code-test/edits.c", "int x;\nreturn x;\n");
  char *text = edits_apply_text("int x;\nreturn x;\n", edits, FALSE), *buffer_text;

  g_assert_cmpstr(text, ==, "int value;\nABreturn value;\n");
  edits_apply(tab, edits, lsp_utf16(tab));
  buffer_text = text_of(tab);
  g_assert_cmpstr(buffer_text, ==, text);
  g_free(buffer_text);
  g_free(text);
  free_tab(tab);
  json_node_unref(edits);
}

/* Touching edits in reverse order (as some servers send them) each replace their own text; a position
 * past a CRLF line's end stays before the "\r"; bytes that are not UTF-8 count one each. */
static void test_edits_reverse(void)
{
  JsonNode *edits =
      json_of("[{\"range\":{\"start\":{\"line\":0,\"character\":5},\"end\":{\"line\":0,\"character\":10}},"
              "\"newText\":\"WORLD\"},"
              "{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":5}},"
              "\"newText\":\"HELLO\"}]");
  JsonNode *past_end = json_of("[{\"range\":{\"start\":{\"line\":0,\"character\":99},\"end\":{\"line\":0,"
                               "\"character\":99}},\"newText\":\";\"}]");
  Tab *tab = new_tab(TEST_TMP "/t-code-test/edits-reverse.c", "helloworld\n");
  char *text = edits_apply_text("helloworld\n", edits, FALSE);

  g_assert_cmpstr(text, ==, "HELLOWORLD\n");
  g_free(text);
  edits_apply(tab, edits, FALSE);
  text = text_of(tab);
  g_assert_cmpstr(text, ==, "HELLOWORLD\n");
  g_free(text);
  text = edits_apply_text("int a\r\nint b\r\n", past_end, FALSE);
  g_assert_cmpstr(text, ==, "int a;\r\nint b\r\n");
  g_free(text);
  text = edits_apply_text("ab\xe2", past_end, FALSE); /* a cut UTF-8 sequence at the very end */
  g_assert_cmpstr(text, ==, "ab\xe2;");
  g_free(text);
  free_tab(tab);
  json_node_unref(past_end);
  json_node_unref(edits);
}

/* Positions after a non-ASCII character: bytes in UTF-8, units in UTF-16. */
static void test_edits_encodings(void)
{
  JsonNode *utf8 = json_of("[{\"range\":{\"start\":{\"line\":0,\"character\":4},\"end\":{\"line\":0,"
                           "\"character\":5}},\"newText\":\"Z\"}]");
  JsonNode *utf16 = json_of("[{\"range\":{\"start\":{\"line\":0,\"character\":3},\"end\":{\"line\":0,"
                            "\"character\":4}},\"newText\":\"Z\"}]");
  char *a = edits_apply_text("ğüx y", utf8, FALSE), *b = edits_apply_text("🙂x y", utf16, TRUE);
  Tab *tab = new_tab(TEST_TMP "/t-code-test/edits-utf8.py", "ğüx y");
  char *buffer_text;

  g_assert_cmpstr(a, ==, "ğüZ y");
  g_assert_cmpstr(b, ==, "🙂xZy");
  edits_apply(tab, utf8, FALSE); /* Workspace edits use the requesting server's encoding. */
  buffer_text = text_of(tab);
  g_assert_cmpstr(buffer_text, ==, "ğüZ y");
  g_free(buffer_text);
  free_tab(tab);
  g_free(b);
  g_free(a);
  json_node_unref(utf16);
  json_node_unref(utf8);
}

/* A server's column in a line with Turkish letters (two bytes each) and an emoji (two UTF-16
 * units): the editor's column counts characters. */
static void test_column_in(void)
{
  g_assert_cmpint(column_in("çağ x", 6, FALSE), ==, 5); /* "x": after 3 letters of 2 + 2 + 1 bytes and a space */
  g_assert_cmpint(column_in("çağ x", 4, TRUE), ==, 5);
  g_assert_cmpint(column_in("🙂y", 2, TRUE), ==, 2);
  g_assert_cmpint(column_in("ab\xe2", 99, FALSE), ==, 4); /* a cut UTF-8 sequence at the end: one byte, then the end */
  g_assert_cmpint(column_in("🙂y", 4, FALSE), ==, 2);
  g_assert_cmpint(column_in("ab", 99, FALSE), ==, 3); /* past the end: the line's end */
}

/* Text typed right after a problem is not underlined with it (until the server says so). */
static void test_problem_end(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/end.c", "abc\n");
  JsonNode *list = json_of("[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,"
                           "\"character\":3}},\"severity\":1,\"message\":\"m\"}]");
  GtkTextIter at;
  char *message;

  diagnostics_show(tab, list);
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 0, 3);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &at, "def", -1);
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 0, 5);
  message = diagnostics_at(tab, &at, FALSE);
  g_assert_null(message);
  gtk_text_buffer_get_iter_at_line_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 0, 1);
  message = diagnostics_at(tab, &at, FALSE);
  g_assert_cmpstr(message, ==, "error: m");
  g_free(message);
  json_node_unref(list);
  free_tab(tab);
}

/* Runs the Problems panel's waiting rebuild. */
static void flush_problems(void)
{
  while (pv.update_id)
    g_main_context_iteration(NULL, TRUE);
}

/* The Problems panel's row at index says message (a heading: its title). */
static void assert_problem(guint index, const char *message)
{
  GObject *row = g_list_model_get_item(G_LIST_MODEL(pv.model), index);

  g_assert_nonnull(row);
  g_assert_cmpstr(((TcodeProblem *)row)->message, ==, message);
  g_object_unref(row);
}

static gboolean widget_mapped(gconstpointer widget)
{
  return gtk_widget_get_mapped((GtkWidget *)widget);
}

/* The Problems panel lists every editor's diagnostics with their counts, the files on screen first
 * under their own heading, a row opens its place (a heading nothing), the same list again keeps its rows, a hidden panel is rebuilt only when it shows, and rebuilding the list
 * again and again leaves nothing behind. A leak grows the heap in every round of rebuilds;
 * memory GTK or GLib keeps once (a cache, a bigger buffer: Fedora rawhide measured 71 KB in one run) in
 * one round only: after a round to warm up, two rounds are measured and the smaller growth must be small. */
static void test_problems_panel(void)
{
  GtkWidget *panel, *window = gtk_window_new();
  Tab *tab = new_tab(TEST_TMP "/t-code-test/problems.c", "int a\nint b;\n");
  JsonNode *list = json_of("[{\"range\":{\"start\":{\"line\":0,\"character\":4},\"end\":{\"line\":0,"
                           "\"character\":5}},\"severity\":1,\"message\":\"expected ';'\"},"
                           "{\"range\":{\"start\":{\"line\":1,\"character\":4},\"end\":{\"line\":1,"
                           "\"character\":5}},\"severity\":2,\"message\":\"unused b\"}]");
  GObject *row;
  size_t mark[3] = { 0 };

  panel = g_object_ref_sink(problems_panel(&app));
  gtk_window_set_child(GTK_WINDOW(window), panel);
  gtk_window_present(GTK_WINDOW(window));
  run_until(widget_mapped, panel);
  page_test_tabs[0] = tab;
  page_test_tab_count = 1;
  diagnostics_show(tab, list);
  g_assert_cmpuint(pv.update_id, !=, 0); /* not yet: a burst of files makes one rebuild */
  problems_update(&app);
  problems_update(&app);
  flush_problems();
  g_assert_cmpstr(gtk_label_get_text(pv.err_label), ==, "1 Error");
  g_assert_cmpstr(gtk_label_get_text(pv.warn_label), ==, "1 Warning");
  g_assert_cmpstr(gtk_label_get_text(pv.info_label), ==, "0 Notes");
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pv.model)), ==, 3); /* the heading, then the two */
  g_assert_false(gtk_widget_get_visible(pv.empty_label));
  assert_problem(0, "On Screen");

  picker_test_reset();
  g_signal_emit_by_name(pv.list, "activate", 0);
  g_assert_null(opened_path);
  g_signal_emit_by_name(pv.list, "activate", 2);
  g_assert_cmpstr(opened_path, ==, TEST_TMP "/t-code-test/problems.c");
  g_assert_cmpint(opened_line, ==, 2);
  g_assert_cmpint(opened_column, ==, 5);

  /* a second editor behind another tab: under its own heading, after the files on screen */
  Tab *other = new_tab(TEST_TMP "/t-code-test/other.c", "int c\n");
  JsonNode *one = json_of("[{\"range\":{\"start\":{\"line\":0,\"character\":4},\"end\":{\"line\":0,"
                          "\"character\":5}},\"severity\":1,\"message\":\"other error\"}]");
  page_test_tabs[1] = other;
  page_test_tab_count = 2;
  page_test_hidden = other;
  diagnostics_show(other, one);
  flush_problems();
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pv.model)), ==, 5);
  assert_problem(0, "On Screen");
  assert_problem(3, "Other Open Files");
  assert_problem(4, "other error");
  g_assert_cmpstr(gtk_label_get_text(pv.err_label), ==, "2 Errors");
  page_test_hidden = tab; /* the user switched to it */
  problems_update(&app);
  flush_problems();
  assert_problem(1, "other error");
  assert_problem(2, "Other Open Files");
  page_test_hidden = NULL;
  page_test_tab_count = 1;
  json_node_unref(one);
  free_tab(other);
  problems_update(&app);
  flush_problems();
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pv.model)), ==, 3);

  /* the same list again (the server sends it after each change): the rows stay */
  row = g_list_model_get_item(G_LIST_MODEL(pv.model), 0);
  diagnostics_show(tab, list);
  flush_problems();
  GObject *again = g_list_model_get_item(G_LIST_MODEL(pv.model), 0);
  g_assert_true(again == row);
  g_object_unref(again);
  g_object_unref(row);

  /* hidden, it waits: the rows change when it shows again */
  gtk_widget_set_visible(window, FALSE);
  diagnostics_clear(tab);
  flush_problems();
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pv.model)), ==, 3);
  gtk_window_present(GTK_WINDOW(window));
  run_until(widget_mapped, panel);
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pv.model)), ==, 0);
  g_assert_false(pv.stale);
  diagnostics_show(tab, list);
  flush_problems();
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pv.model)), ==, 3);

  for (int round = 0; round < 3; round++) {
    if (round > 0)
      mark[round - 1] = heap_used();
    for (int i = 0; i < 500; i++) {
      g_clear_pointer(&pv.shown, g_free); /* built again each time */
      problems_update(&app);
      flush_problems();
      /* laid out as at the next frame: GtkListView lets go of the rows removed then */
      gtk_widget_measure(panel, GTK_ORIENTATION_VERTICAL, 300, NULL, NULL, NULL, NULL);
      gtk_widget_allocate(panel, 300, 200, -1, NULL);
    }
  }
  mark[2] = heap_used();
  gssize first = (gssize)(mark[1] - mark[0]), second = (gssize)(mark[2] - mark[1]);
  g_test_message("heap grew by %zd and %zd bytes", first, second);
  g_assert_cmpint(MIN(first, second), <, 8 * 1024); /* 500 leaked names are 16 KB a round */

  diagnostics_clear(tab);
  flush_problems();
  g_assert_cmpstr(gtk_label_get_text(pv.err_label), ==, "0 Errors");
  g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pv.model)), ==, 0);
  g_assert_true(gtk_widget_get_visible(pv.empty_label));

  /* The window goes with a rebuild still waiting: it must not run on the freed widgets. */
  problems_update(&app);
  g_assert_cmpuint(pv.update_id, !=, 0);
  gtk_window_set_child(GTK_WINDOW(window), NULL);
  gtk_window_destroy(GTK_WINDOW(window));
  g_object_unref(panel);
  g_assert_cmpuint(pv.update_id, ==, 0);
  g_assert_null(pv.list);
  problems_update(&app); /* no panel: nothing waits */
  g_assert_cmpuint(pv.update_id, ==, 0);
  while (g_main_context_iteration(NULL, FALSE))
    ;
  page_test_tab_count = 0;
  json_node_unref(list);
  free_tab(tab);
}

/* A snippet GtkSourceView cannot take goes in as plain text: the defaults, no tab stops. */
static void test_snippet_text(void)
{
  char *text = snippet_text("f(${1:int x}, $2)$0");

  g_assert_cmpstr(text, ==, "f(int x, )");
  g_free(text);
  text = snippet_text("a\\$b ${10:c}");
  g_assert_cmpstr(text, ==, "a$b c");
  g_free(text);
  text = snippet_text("foo() {$0}"); /* a "}" of the text stays, a placeholder's goes */
  g_assert_cmpstr(text, ==, "foo() {}");
  g_free(text);
  text = snippet_text("if (${1:x}) {\n\t${2}\n}");
  g_assert_cmpstr(text, ==, "if (x) {\n\t\n}");
  g_free(text);
}

/* Semantic tokens get their colors through the server's legend; a readonly variable is a
 * constant, a type without a color (comment) gets none; positions count the server's units (UTF-8
 * bytes here) past wide characters. */
static void test_semantic_colors(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/semantic.c", "int f; int v; int c; // x\n/* ğ😀 */ int w;\n");
  JsonNode *tokens = json_of("{\"data\":[0,4,1,0,0, 0,7,1,1,0, 0,7,1,1,2, 0,4,4,2,0, 1,17,1,1,0]}");
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(GTK_TEXT_BUFFER(tab->buffer));
  GtkTextIter at;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  apply(tab, tokens);
  gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 4); /* f */
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, "semantic-function")));
  gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 11); /* v */
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, "semantic-variable")));
  gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 18); /* c, readonly */
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, "semantic-constant")));
  gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 22); /* the comment */
  GSList *tags = gtk_text_iter_get_tags(&at);
  for (GSList *each = tags; each; each = each->next) {
    char *name = NULL;
    g_object_get(each->data, "name", &name, NULL);
    g_assert_false(name && g_str_has_prefix(name, "semantic-"));
    g_free(name);
  }
  g_slist_free(tags);
  gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(tab->buffer), &at, 39); /* w, at byte 17 of its line */
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, "semantic-variable")));
  gtk_text_iter_backward_char(&at); /* the space before it */
  g_assert_false(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, "semantic-variable")));
  json_node_unref(tokens);
  free_tab(tab);
}

/* Ctrl held: the colored token under the pointer is underlined, a keyword or a comment is not, and
 * letting go takes it off; a server that colors nothing underlines the name there. */
static void test_ctrl_link(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/link.c", "int f; int v = 7; // x\n");
  JsonNode *tokens = json_of("{\"data\":[0,4,1,0,0, 0,7,1,1,0]}");
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(GTK_TEXT_BUFFER(tab->buffer));
  Link *l = g_object_get_data(G_OBJECT(tab->source), "tcode-link");
  GtkTextIter at = iter_at(tab, 0, 4), start, end;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  apply(tab, tokens);
  link_at(l, &at); /* f */
  g_assert_nonnull(l->from);
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &start, l->from);
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &end, l->to);
  g_assert_cmpint(gtk_text_iter_get_offset(&start), ==, 4);
  g_assert_cmpint(gtk_text_iter_get_offset(&end), ==, 5);
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, LINK_TAG)));
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(tab->source))), ==, "pointer");

  at = iter_at(tab, 0, 1); /* int: no token */
  link_at(l, &at);
  g_assert_null(l->from);
  at = iter_at(tab, 0, 4);
  g_assert_false(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, LINK_TAG)));
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(tab->source))), !=, "pointer");

  at = iter_at(tab, 0, 11); /* v, then Ctrl let go */
  link_at(l, &at);
  g_assert_nonnull(l->from);
  link_at(l, NULL);
  g_assert_null(l->from);

  /* Typing hid the pointer (GtkTextView's "none"), Ctrl over a name, Ctrl let go: the pointer shows again. */
  gtk_widget_set_cursor_from_name(GTK_WIDGET(tab->source), "none");
  link_at(l, &at);
  link_at(l, NULL);
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(tab->source))), ==, "text");

  /* Without colors: the name around the pointer, not a comment or a number. */
  at = iter_at(tab, 0, 2);
  g_assert_true(link_range(tab, &at, FALSE, &start, &end));
  g_assert_cmpint(gtk_text_iter_get_offset(&start), ==, 0);
  g_assert_cmpint(gtk_text_iter_get_offset(&end), ==, 3);
  g_assert_false(link_range(tab, &at, TRUE, &start, &end));
  at = iter_at(tab, 0, 15); /* 7 */
  g_assert_false(link_range(tab, &at, FALSE, &start, &end));
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  gtk_source_buffer_ensure_highlight(tab->buffer, &start, &end);
  at = iter_at(tab, 0, 21); /* x, in the comment */
  g_assert_false(link_range(tab, &at, FALSE, &start, &end));
  json_node_unref(tokens);
  free_tab(tab);
}

/* Ctrl held over a web link underlines all of it, with a language server or without one; Ctrl+click
 * opens it (a www. link as https). */
static void test_ctrl_url(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/url.c", "// docs: www.gnu.org/software. or https://x.org/a?b=1\nint y;\n");
  Link *l = g_object_get_data(G_OBJECT(tab->source), "tcode-link");
  GtkTextIter at = iter_at(tab, 0, 12), start, end;
  char *url;

  link_at(l, &at); /* no server */
  g_assert_nonnull(l->from);
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &start, l->from);
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &end, l->to);
  g_assert_cmpint(gtk_text_iter_get_offset(&start), ==, 9);
  g_assert_cmpint(gtk_text_iter_get_offset(&end), ==, 29);
  g_assert_cmpstr(gdk_cursor_get_name(gtk_widget_get_cursor(GTK_WIDGET(tab->source))), ==, "pointer");
  url = url_range(&at, &start, &end);
  g_assert_cmpstr(url, ==, "https://www.gnu.org/software");
  g_free(url);
  at = iter_at(tab, 0, 40);
  url = url_range(&at, &start, &end);
  g_assert_cmpstr(url, ==, "https://x.org/a?b=1");
  g_free(url);

  at = iter_at(tab, 1, 4); /* y, without a server: nothing */
  link_at(l, &at);
  g_assert_null(l->from);
  g_assert_null(url_range(&at, &start, &end));
  free_tab(tab);
}

static void test_semantic_timeout_close(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/semantic-timeout.c", "");

  semantic_update(tab);
  g_assert_nonnull(tab->view->semantic);
  g_assert_cmpuint(tab->view->semantic->update_id, !=, 0);
  free_tab(tab);
  run_for(UPDATE_MS + 50);
}

/* The color named "semantic-<color>" at offset, or NULL for none. */
static const char *semantic_color_at(Tab *tab, int offset)
{
  static char color[32];
  GtkTextIter at;
  GSList *tags;

  gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(tab->buffer), &at, offset);
  tags = gtk_text_iter_get_tags(&at);
  color[0] = '\0';
  for (GSList *each = tags; each; each = each->next) {
    char *name = NULL;
    g_object_get(each->data, "name", &name, NULL);
    if (name && g_str_has_prefix(name, "semantic-"))
      g_strlcpy(color, name + strlen("semantic-"), sizeof color);
    g_free(name);
  }
  g_slist_free(tags);
  return color[0] ? color : NULL;
}

/* full/delta: the edits go into the kept tokens and only their lines are colored again; an answer
 * for an older text is kept too, its lines colored with the next answer. */
static void test_semantic_delta(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/delta.c", "int f;\nint v;\nint w;\n");
  Semantic *s;
  JsonNode *full = json_of("{\"resultId\":\"1\",\"data\":[0,4,1,0,0, 1,4,1,1,0, 1,4,1,1,0]}");
  JsonNode *delta, *nothing;
  GtkTextIter at;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  s = tab->view->semantic;
  g_assert_nonnull(s);
  apply(tab, full);
  g_assert_cmpstr(s->result_id, ==, "1");
  g_assert_cmpuint(s->data->len, ==, 15);
  g_assert_cmpstr(semantic_color_at(tab, 11), ==, "variable"); /* v, a variable */

  /* v becomes a function: the server sends the second token's type only. */
  delta = json_of("{\"resultId\":\"2\",\"edits\":[{\"start\":8,\"deleteCount\":1,\"data\":[0]}]}");
  apply_delta(s, delta, TRUE);
  g_assert_cmpstr(s->result_id, ==, "2");
  g_assert_cmpstr(semantic_color_at(tab, 11), ==, "function");
  g_assert_cmpstr(semantic_color_at(tab, 4), ==, "function");  /* f: unchanged */
  g_assert_cmpstr(semantic_color_at(tab, 18), ==, "variable"); /* w: unchanged */
  json_node_unref(delta);

  /* A line typed above: the colors move with the text. The answer for it comes after more typing:
   * kept, and its lines colored with the next answer. */
  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(tab->buffer), &at);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &at, "int g;\n", -1);
  g_assert_cmpstr(semantic_color_at(tab, 7 + 4), ==, "function"); /* f, moved down a line */
  delta = json_of("{\"resultId\":\"3\",\"edits\":[{\"start\":0,\"deleteCount\":0,\"data\":[0,4,1,1,0]},"
                  "{\"start\":0,\"deleteCount\":1,\"data\":[1]}]}");
  apply_delta(s, delta, FALSE);
  g_assert_cmpuint(s->data->len, ==, 20);
  g_assert_null(semantic_color_at(tab, 4)); /* g: not colored yet */
  g_assert_nonnull(s->dirty_from);
  nothing = json_of("{\"resultId\":\"4\",\"edits\":[]}");
  apply_delta(s, nothing, TRUE);
  g_assert_cmpstr(semantic_color_at(tab, 4), ==, "variable");  /* g */
  g_assert_cmpstr(semantic_color_at(tab, 11), ==, "function"); /* f */
  g_assert_null(s->dirty_from);

  json_node_unref(nothing);
  json_node_unref(delta);
  json_node_unref(full);
  free_tab(tab); /* frees s */
}

/* Edits out of order, the later one reaching past the old tokens: the new token at the end is colored
 * (the unchanged tail was once taken as huge, and nothing colored). */
static void test_semantic_delta_unordered(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/delta-unordered.c", "int f;\nint v;\nint w;\nint z;\n");
  JsonNode *full = json_of("{\"resultId\":\"1\",\"data\":[0,4,1,0,0, 1,4,1,1,0, 1,4,1,1,0]}");
  JsonNode *delta = json_of("{\"resultId\":\"2\",\"edits\":[{\"start\":20,\"deleteCount\":2,\"data\":[]},"
                            "{\"start\":15,\"deleteCount\":0,\"data\":[1,4,1,1,0,7,7]}]}");
  Semantic *s;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  s = tab->view->semantic;
  apply(tab, full);
  g_assert_null(semantic_color_at(tab, 25)); /* z */
  apply_delta(s, delta, TRUE);
  g_assert_cmpuint(s->data->len, ==, 20);
  g_assert_cmpstr(semantic_color_at(tab, 25), ==, "variable");
  g_assert_cmpstr(semantic_color_at(tab, 4), ==, "function"); /* f: unchanged */
  json_node_unref(delta);
  json_node_unref(full);
  free_tab(tab);
}

/* A big full answer is colored a part at a time while the main loop is idle, from the top; a change
 * meanwhile stops it, and the next answer brings all the tokens again. */
static void test_semantic_chunks(void)
{
  Tab *tab = new_tab(TEST_TMP "/t-code-test/chunks.c", "int a;\nint b;\nint c;\nint d;\nint e;\n");
  JsonNode *tokens = json_of("{\"resultId\":\"1\",\"data\":[0,4,1,1,0, 1,4,1,1,0, 1,4,1,1,0, 1,4,1,1,0, 1,4,1,1,0]}");
  guint saved = chunk_tokens;
  Semantic *s;
  GtkTextIter at;

  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  s = tab->view->semantic;
  g_assert_nonnull(s);
  chunk_tokens = 2;
  apply(tab, tokens);
  g_assert_cmpstr(semantic_color_at(tab, 4), ==, "variable");  /* a: the first part, at once */
  g_assert_cmpstr(semantic_color_at(tab, 11), ==, "variable"); /* b */
  g_assert_null(semantic_color_at(tab, 18));                   /* c: later */
  g_assert_cmpuint(s->color_id, !=, 0);
  while (s->color_id)
    g_main_context_iteration(NULL, TRUE);
  g_assert_cmpstr(semantic_color_at(tab, 32), ==, "variable"); /* e */

  apply(tab, tokens); /* again, and the text changes before it is done */
  g_assert_cmpuint(s->color_id, !=, 0);
  gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(tab->buffer), &at);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &at, "int f;\n", -1);
  while (s->color_id)
    g_main_context_iteration(NULL, TRUE);
  g_assert_null(s->data); /* the next request asks for all */
  g_assert_null(s->result_id);

  chunk_tokens = saved;
  json_node_unref(tokens);
  free_tab(tab);
}

/* Each file goes to its language's server (one per language), which hears its languageId; the
 * servers stop once their files close. */
static void test_language_routing(void)
{
  static const struct {
    const char *path, *source, *id; /* source: GtkSourceView's language */
    ServerKind kind;
  } files[] = {
    { "routing.cpp", "cpp", "cpp", SERVER_CLANGD },
    { "routing.py", "python", "python", SERVER_PYTHON },
    { "routing.go", "go", "go", SERVER_GO },
    { "routing.rs", "rust", "rust", SERVER_RUST },
    { "routing.ts", "typescript", "typescript", SERVER_TYPESCRIPT },
    { "routing.tsx", "typescript-jsx", "typescriptreact", SERVER_TYPESCRIPT },
    { "routing.mjs", "js", "javascript", SERVER_TYPESCRIPT },
    { "routing.jsx", "js", "javascriptreact", SERVER_TYPESCRIPT },
    { "routing.json", "json", "json", SERVER_JSON },
    { "routing.jsonc", "json", "jsonc", SERVER_JSON },
    { "routing.yml", "yaml", "yaml", SERVER_YAML },
    { "routing.md", "markdown", "markdown", SERVER_MARKDOWN },
    { "routing.m", "objc", "objective-c", SERVER_CLANGD },
    { "routing.mm", "objc", "objective-cpp", SERVER_CLANGD },
  };
  GtkSourceLanguageManager *languages = gtk_source_language_manager_get_default();
  Tab *tabs[G_N_ELEMENTS(files)];
  Lsp *servers[G_N_ELEMENTS(files)];

  lsp_stop(&app); /* Earlier integration tests can leave idle servers in the shared App. */
  for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
    char *path = g_build_filename(TEST_TMP "/t-code-test", files[i].path, NULL);
    tabs[i] = new_tab(path, "x\n");
    gtk_source_buffer_set_language(tabs[i]->buffer,
                                   gtk_source_language_manager_get_language(languages, files[i].source));
    g_assert_true(lsp_wants(tabs[i]));
    lsp_open(tabs[i]);
    g_free(path);
  }
  for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
    g_assert_true(server_agrees(tabs[i]));
    servers[i] = doc_of(tabs[i])->lsp;
    g_assert_cmpint(servers[i]->kind, ==, files[i].kind);
    g_assert_cmpstr(server_language_id(servers[i]->kind, tabs[i]), ==, files[i].id);
  }
  g_assert_true(servers[4] == servers[7]);                               /* TypeScript's serves JavaScript too */
  g_assert_true(servers[8] == servers[9]);                               /* .json and .jsonc */
  g_assert_true(servers[0] == servers[12] && servers[0] == servers[13]); /* clangd: Objective-C too */
  g_assert_true(servers[1] != servers[2] && servers[2] != servers[3] && servers[3] != servers[4]);
  g_assert_true(servers[4] != servers[8] && servers[8] != servers[10] && servers[10] != servers[11]);
  for (guint i = 0; i < G_N_ELEMENTS(files); i++)
    lsp_close(tabs[i]);
  run_for(2600);
  for (guint i = 0; i < G_N_ELEMENTS(files); i++)
    g_assert_null(servers[i]->ch);
  lsp_stop(&app);
  g_assert_null(app.lsps);
  g_assert_null(app.lsp);
  for (guint i = 0; i < G_N_ELEMENTS(files); i++)
    free_tab(tabs[i]);
}

/* The folder a server process runs in, from /proc. */
static char *server_cwd(Lsp *l)
{
#ifdef G_OS_WIN32 /* the fake server wrote it (fake_server.h) */
  char *name = g_strdup_printf("cwd-%s", g_subprocess_get_identifier(l->process));
  char *at = g_build_filename(TEST_TMP, "t-code-test", name, NULL), *cwd = NULL;
  for (int i = 0; i < 200 && !g_file_get_contents(at, &cwd, NULL, NULL); i++)
    g_usleep(10000);
  g_free(at);
  g_free(name);
  return cwd ? win32_slashes(cwd) : NULL;
#else
  char *link = g_strdup_printf("/proc/%s/cwd", g_subprocess_get_identifier(l->process));
  char *cwd = g_file_read_link(link, NULL);

  g_free(link);
  return cwd;
#endif
}

/* A project switch stops every server (lsp_stop); the next file starts one in the new folder. */
static void test_project_switch(void)
{
  char *first = g_dir_make_tmp("t-code-first-XXXXXX", NULL), *second = g_dir_make_tmp("t-code-second-XXXXXX", NULL);
  char *old_root = app.project.root, *cwd;
  Tab *tab;
  Lsp *l;

  lsp_stop(&app);
  app.project.root = first;
  tab = new_tab(TEST_TMP "/t-code-test/switch.c", "int a;\n");
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  l = doc_of(tab)->lsp;
  g_assert_cmpstr(l->workspace, ==, first);
  cwd = server_cwd(l);
  g_assert_cmpstr(cwd, ==, first);
  g_free(cwd);

  lsp_stop(&app); /* what switch_project does before loading the new folder */
  g_assert_false(lsp_has(tab));
  app.project.root = second;
  diagnostics_clear(tab);
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  l = doc_of(tab)->lsp;
  g_assert_cmpuint(app.lsps->len, ==, 1);
  g_assert_cmpstr(l->workspace, ==, second);
  cwd = server_cwd(l);
  g_assert_cmpstr(cwd, ==, second);
  g_free(cwd);

  lsp_close(tab);
  free_tab(tab);
  lsp_stop(&app);
  app.project.root = old_root;
  g_rmdir(first);
  g_rmdir(second);
  g_free(first);
  g_free(second);
}

/* A plugin's server ("lsp" in plugin.json; here the fake one again): with clangd turned off in
 * Settings, a C file goes to it and it serves like the built-in one; turned on again, lsp_reattach
 * moves the editor back to clangd. */
static void test_plugin_server(void)
{
  char *argv[] = { SELF_EXE, "--fake-server", NULL }, *extensions[] = { ".c", NULL }, *none[] = { NULL };
  PluginServer server = {
    .name = "fake-c", .argv = argv, .extensions = extensions, .languages = none, .language_ids = none
  };
  GPtrArray *servers = g_ptr_array_new();
  Plugin plugin = { .id = "fake", .dir = TEST_TMP, .servers = servers, .enabled = TRUE };
  Tab *tab;
  Lsp *l;
  char *name;

  lsp_stop(&app);
  g_ptr_array_add(servers, &server);
  app.plugins = g_ptr_array_new();
  g_ptr_array_add(app.plugins, &plugin);
  tab = new_tab(TEST_TMP "/t-code-test/plugin.c", "int a;\n");
  page_test_tabs[0] = tab;
  page_test_tab_count = 1;

  g_assert_cmpint(server_kind_for_tab(tab), ==, SERVER_CLANGD); /* on, the built-in one wins */
  app.settings.servers_off = 1u << SERVER_CLANGD;
  g_assert_true(lsp_wants(tab));
  g_assert_null(lsp_missing_server(tab));
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  l = doc_of(tab)->lsp;
  g_assert_cmpint(l->kind, >=, SERVER_PLUGIN);
  g_assert_null(app.lsp); /* clangd's own things (compile databases) stay out of it */
  g_assert_cmpstr(server_language_id(l->kind, tab), ==, "c");
  name = progress_text(l); /* "fake-c: starting" or NULL once it is ready */
  g_assert_true(!name || g_str_has_prefix(name, "fake-c: "));
  g_free(name);

  app.settings.servers_off = 0;
  lsp_reattach(&app);
  g_assert_true(server_agrees(tab));
  g_assert_cmpint(doc_of(tab)->lsp->kind, ==, SERVER_CLANGD);
  g_assert_true(app.lsp == doc_of(tab)->lsp);

  app.settings.servers_off = 1u << SERVER_CLANGD;
  g_ptr_array_set_size(servers, 0); /* the plugin is gone (reloaded without it): no server at all */
  lsp_reattach(&app);
  g_assert_false(lsp_has(tab));
  g_assert_null(tab->view->diagnostics && tab->view->diagnostics->len ? tab->view->diagnostics : NULL);

  app.settings.servers_off = 0;
  page_test_tab_count = 0;
  free_tab(tab);
  lsp_stop(&app);
  g_clear_pointer(&app.plugins, g_ptr_array_unref);
  g_ptr_array_unref(servers);
}

/* A definition in a library's class (jdtls' jdt://): its text comes from the plugin's "uri-contents"
 * request, is saved under ~/.cache/t-code/sources with the asking file's extension and opened there; the
 * file means the jdt:// document to the server from then on. */
static void test_uri_contents(void)
{
  char *argv[] = { SELF_EXE, "--fake-server", NULL }, *extensions[] = { ".java", NULL }, *none[] = { NULL };
  char *contents[] = { "jdt", "fake/contents", NULL };
  PluginServer server = { .name = "fake-java",
                          .argv = argv,
                          .extensions = extensions,
                          .languages = none,
                          .language_ids = none,
                          .contents = contents };
  GPtrArray *servers = g_ptr_array_new();
  Plugin plugin = { .id = "fake", .dir = TEST_TMP, .servers = servers, .enabled = TRUE };
  const char *uri = "jdt://contents/lib.jar/com.example/Lib.class?=fake%2Flib.jar";
  GtkTextIter cursor;

  lsp_stop(&app);
  g_ptr_array_add(servers, &server);
  app.plugins = g_ptr_array_new();
  g_ptr_array_add(app.plugins, &plugin);
  app.settings.servers_off = 1u << SERVER_CLANGD; /* new_tab colors it as C */
  Tab *tab = new_tab(TEST_TMP "/t-code-test/Use.java", "class Use { Lib lib; }\n");
  page_test_tabs[0] = tab;
  page_test_tab_count = 1;
  lsp_open(tab);
  g_assert_true(server_agrees(tab));
  g_assert_cmpstr(server_contents_request(doc_of(tab)->lsp->kind, "jdt"), ==, "fake/contents");
  g_assert_null(server_contents_request(doc_of(tab)->lsp->kind, "file"));

  g_clear_pointer(&opened_path, g_free);
  cursor = iter_at(tab, 0, 13);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &cursor);
  go_to_definition(tab);
  gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  while (!opened_path && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, TRUE);
  g_assert_nonnull(opened_path);
  char *dir = g_build_filename(g_get_user_cache_dir(), "t-code", "sources", NULL), *text = NULL;
  g_assert_true(g_str_has_prefix(opened_path, dir));
  g_assert_true(g_str_has_suffix(opened_path, "/Lib.java"));
  g_assert_cmpint(opened_line, ==, 2);
  g_assert_cmpint(opened_column, ==, 7);
  g_assert_true(g_file_get_contents(opened_path, &text, NULL, NULL));
  g_assert_cmpstr(text, ==, "package com.example;\nclass Lib {}\n");
  g_assert_true(lsp_is_alias(opened_path));
  char *back = lsp_path_to_uri(opened_path), *path = lsp_uri_to_path(uri);
  g_assert_cmpstr(back, ==, uri);
  g_assert_cmpstr(path, ==, opened_path);
  g_assert_false(lsp_is_alias(tab->path));

  /* a class without source, placed at 0:0: its declaration is shown instead */
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &end, "// DECOMPILED\n", -1);
  g_assert_true(server_agrees(tab));
  char *first = g_strdup(opened_path);
  g_clear_pointer(&opened_path, g_free);
  go_to_definition(tab);
  deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  while (!opened_path && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, TRUE);
  g_assert_true(g_str_has_suffix(opened_path, "/Other.java"));
  g_assert_cmpint(opened_line, ==, 4);
  g_assert_cmpint(opened_column, ==, 14);
  g_unlink(opened_path);
  char *other_dir = g_path_get_dirname(opened_path);
  g_rmdir(other_dir);
  g_free(other_dir);
  g_free(opened_path);
  opened_path = first;

  /* its read-only editor gets the server, which hears of it as the jdt:// document */
  Tab *lib = new_tab(opened_path, text);
  editor_view_free(lib->view);
  g_object_unref(lib->page);
  lib->page = g_object_ref_sink(editor_page());
  editor_view_init(lib, TRUE);
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(lib->buffer), text, -1);
  g_assert_true(lsp_wants(lib));
  char *document = lsp_document_params(lib);
  g_assert_nonnull(strstr(document, "jdt://contents/lib.jar"));
  g_free(document);

  free_tab(lib);
  picker_test_tab = tab;
  g_unlink(opened_path);
  char *hashed = g_path_get_dirname(opened_path);
  g_rmdir(hashed);
  g_rmdir(dir); /* when nothing else is in it */
  g_free(hashed);
  g_free(path);
  g_free(back);
  g_free(text);
  g_free(dir);
  page_test_tab_count = 0;
  free_tab(tab);
  lsp_stop(&app);
  app.settings.servers_off = 0;
  g_clear_pointer(&app.plugins, g_ptr_array_unref);
  g_ptr_array_unref(servers);
}

int main(int argc, char **argv)
{
  if (argc > 1 && strcmp(argv[1], "--fake-server") == 0)
    return fake_server();
  g_test_init(&argc, &argv, NULL);
  ignore_gtk_noise();
#ifdef G_OS_WIN32
  char *self = g_file_read_link("/proc/self/exe", NULL), *folder = g_path_get_dirname(self);
  char *path = g_strconcat(folder, G_SEARCHPATH_SEPARATOR_S, g_getenv("PATH"), NULL);
  g_setenv("PATH", path, TRUE); /* before GTK starts its threads */
  g_free(path);
  g_free(folder);
  g_free(self);
#endif
  if (!gtk_init_check()) {
    g_test_skip("no display");
    return g_test_run();
  }
  gtk_source_init();
  app.project.root = g_strdup(TEST_TMP);
  app.settings.tab_size = 4;
  app.settings.server_idle = 1;
  app.settings.server_hidden = -1; /* the tabs here are never shown */
  app.settings.server_restart_mb = 32;
  app.settings.font_scale = 1.0;
  app.paths.styles = g_canonicalize_filename("styles", NULL);
  g_test_add_func("/lsp/sync-utf8", test_sync_utf8);
  g_test_add_func("/lsp/sync-utf16", test_sync_utf16);
  g_test_add_func("/lsp/reload", test_reload);
  g_test_add_func("/lsp/hover", test_hover);
  g_test_add_func("/lsp/big-message-order", test_big_message_order);
  g_test_add_func("/lsp/mid-message-thread", test_mid_message_thread);
  g_test_add_func("/lsp/request-no-reply", test_request_no_reply);
  g_test_add_func("/lsp/edits-reverse", test_edits_reverse);
  g_test_add_func("/lsp/fail-pending-reentrant", test_fail_pending_reentrant);
  g_test_add_func("/lsp/plugin-server", test_plugin_server);
  g_test_add_func("/lsp/uri-contents", test_uri_contents);
  g_test_add_func("/lsp/hover-fixes", test_hover_fixes);
  g_test_add_func("/lsp/hover-key", test_hover_key);
  g_test_add_func("/lsp/hover-marked", test_hover_marked);
  g_test_add_func("/lsp/toolchain-options", test_toolchain_options);
  g_test_add_func("/lsp/untrusted-project", test_untrusted_project);
  g_test_add_func("/lsp/data-language-settings", test_data_language_settings);
  g_test_add_func("/lsp/document-highlight", test_document_highlight);
  g_test_add_func("/lsp/inactive-regions", test_inactive_regions);
  g_test_add_func("/lsp/cancel", test_cancel);
  g_test_add_func("/lsp/close-waiting", test_close_waiting);
  g_test_add_func("/lsp/stop-ends-server", test_stop_ends_server);
  g_test_add_func("/lsp/idle-stop", test_idle_stop);
  g_test_add_func("/lsp/idle-never", test_idle_never);
  g_test_add_func("/lsp/hidden-stop", test_hidden_stop);
  g_test_add_func("/lsp/memory-restart", test_memory_restart);
  g_test_add_func("/lsp/memory-own", test_memory_own);
  g_test_add_func("/lsp/progress", test_progress);
  g_test_add_func("/lsp/pull-diagnostics", test_pull_diagnostics);
  g_test_add_func("/lsp/show-document", test_show_document);
  g_test_add_func("/lsp/inlay-hints", test_inlay_hints);
  g_test_add_func("/lsp/symbols", test_symbols);
  g_test_add_func("/lsp/symbol-positions", test_symbol_positions);
  g_test_add_func("/lsp/symbols-in-thread", test_symbols_in_thread);
  g_test_add_func("/lsp/hierarchy", test_hierarchy);
  g_test_add_func("/lsp/lru-pool", test_lru_pool);
  g_test_add_func("/lsp/open-files-setting", test_open_files_setting);
  g_test_add_func("/lsp/clangd-flags", test_clangd_flags);
  g_test_add_func("/lsp/clangd-tunables", test_clangd_tunables);
  g_test_add_func("/lsp/preamble-dir", test_preamble_dir);
  g_test_add_func("/lsp/crash", test_crash);
  g_test_add_func("/lsp/churn", test_churn);
  g_test_add_func("/lsp/compile-db", test_compile_db);
  g_test_add_func("/lsp/flags-hint", test_flags_hint);
  g_test_add_func("/lsp/signature-position", test_signature_position);
  g_test_add_func("/lsp/column-in", test_column_in);
  g_test_add_func("/lsp/snippet-text", test_snippet_text);
  g_test_add_func("/lsp/semantic-colors", test_semantic_colors);
  g_test_add_func("/lsp/ctrl-link", test_ctrl_link);
  g_test_add_func("/lsp/ctrl-url", test_ctrl_url);
  g_test_add_func("/lsp/semantic-timeout-close", test_semantic_timeout_close);
  g_test_add_func("/lsp/semantic-delta", test_semantic_delta);
  g_test_add_func("/lsp/semantic-delta-unordered", test_semantic_delta_unordered);
  g_test_add_func("/lsp/semantic-chunks", test_semantic_chunks);
  g_test_add_func("/lsp/problem-end", test_problem_end);
  g_test_add_func("/lsp/problems-panel", test_problems_panel);
  g_test_add_func("/lsp/completion-items", test_completion_items);
  g_test_add_func("/lsp/completion-arrow", test_completion_arrow);
  g_test_add_func("/lsp/completion-shorten", test_completion_shorten);
  g_test_add_func("/lsp/completion-tab", test_completion_tab);
  g_test_add_func("/lsp/completion-minimal", test_completion_minimal);
  g_test_add_func("/lsp/signature-markup", test_signature_markup);
  g_test_add_func("/lsp/edits", test_edits);
  g_test_add_func("/lsp/edits-encodings", test_edits_encodings);
  g_test_add_func("/lsp/workspace-symbols", test_workspace_symbols);
  g_test_add_func("/lsp/language-routing", test_language_routing);
  g_test_add_func("/lsp/cancel-shutdown", test_cancel_shutdown);
  g_test_add_func("/lsp/project-switch", test_project_switch);
  g_test_add_func("/lsp/initialize-error", test_initialize_error);
  g_test_add_func("/lsp/server-crash", test_server_crash);
  g_test_add_func("/lsp/initialize-timeout", test_initialize_timeout);
  g_test_add_func("/lsp/typescript-path", test_typescript_path);
  return g_test_run();
}
