#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: the control socket: its requests and events, the tapi commands but the views' (test_window_plugins.c)
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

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

static gboolean build_label_is_target(gconstpointer data G_GNUC_UNUSED)
{
  char *target = project_summary(&app);
  gboolean same = g_strcmp0(gtk_label_get_text(app.status.build), target) == 0;

  g_free(target);
  return same;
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

static void add_tests(void)
{
  g_test_add_func("/window/socket-and-links-private", test_socket_and_links_private);
  g_test_add_func("/window/socket-requests", test_socket_requests);
  g_test_add_func("/window/socket-while-closing", test_socket_while_closing);
  g_test_add_func("/window/socket-tapi", test_socket_tapi);
  g_test_add_func("/window/socket-tapi-editing", test_socket_tapi_editing);
  g_test_add_func("/window/socket-tapi-loading", test_socket_tapi_loading);
  g_test_add_func("/window/socket-tapi-pick", test_socket_tapi_pick);
  g_test_add_func("/window/socket-tapi-diagnostics", test_socket_tapi_diagnostics);
  g_test_add_func("/window/socket-tapi-terminals", test_socket_tapi_terminals);
  g_test_add_func("/window/end-programs", test_end_programs);
  g_test_add_func("/window/socket-events", test_socket_events);
  g_test_add_func("/window/socket-stalled-subscriber", test_socket_stalled_subscriber);
  g_test_add_func("/window/status-say", test_status_say);
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
