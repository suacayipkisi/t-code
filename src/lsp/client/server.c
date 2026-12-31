/*
 * A language server's life (see state.h): started on first use in the project folder, initialized,
 * its messages answered (requests, progress, diagnostics), its compile database watched (clangd),
 * restarted after a crash, stopped when idle.
 */
#include "lsp/client/state.h"

#include "application/i18n.h"
#include "application/processes.h"
#include "editor/editorview.h"
#include "lsp/inline/diagnostics.h"
#include "lsp/inline/inlay.h"
#include "lsp/inline/semantic.h"
#include "lsp/symbols/navigate.h"
#include "project/trust.h"
#include "window/statusbar.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void progress_free(Progress *p)
{
  g_free(p->title);
  g_free(p->text);
  g_free(p);
}

/* The server ------------------------------------------------------------------------------- */

/* Gets or creates the language server for this tab's language and project. */
Lsp *lsp_of(Tab *tab)
{
  App *t = tab->app;
  ServerKind kind = server_kind_for_tab(tab);
  Lsp *l;

  if (kind == SERVER_NONE)
    return NULL;
  if (!t->lsps)
    t->lsps = g_ptr_array_new();
  for (guint i = 0; i < t->lsps->len; i++) {
    l = g_ptr_array_index(t->lsps, i);
    if (l->kind == kind && g_strcmp0(l->workspace, t->project.root) == 0) {
      if (kind == SERVER_CLANGD)
        t->lsp = l;
      return l;
    }
  }
  l = g_new0(Lsp, 1);
  g_atomic_ref_count_init(&l->refs);
  l->app = t;
  l->kind = kind;
  l->workspace = g_strdup(t->project.root);
  l->pending = g_hash_table_new(g_int64_hash, g_int64_equal);
  l->docs = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)doc_free);
  l->progress = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)progress_free);
  g_ptr_array_add(t->lsps, l);
  if (kind == SERVER_CLANGD)
    t->lsp = l;
  return l;
}

/* The compile database changed: the server hears of it, and the open files go again, so that it
 * reads their flags anew (a "No compile flags" hint goes once make wrote the database). */
static gboolean database_written(gpointer data)
{
  Lsp *l = data;
  GHashTableIter iter;
  gpointer doc;

  l->written_id = 0;
  if (!l->ready || !l->written->len)
    return G_SOURCE_REMOVE;
  char *params = g_strdup_printf("{\"changes\":[%s]}", l->written->str);
  lsp_notify(l, "workspace/didChangeWatchedFiles", params);
  g_free(params);
  g_string_truncate(l->written, 0);
  g_hash_table_iter_init(&iter, l->docs);
  while (g_hash_table_iter_next(&iter, NULL, &doc))
    if (((Doc *)doc)->opened) {
      doc_close_on_server(doc);
      doc_send(doc);
    }
  return G_SOURCE_REMOVE;
}

static void on_folder_changed(GFileMonitor *monitor G_GNUC_UNUSED, GFile *file, GFile *other, GFileMonitorEvent event,
                              Lsp *l)
{
  if (event == G_FILE_MONITOR_EVENT_RENAMED || event == G_FILE_MONITOR_EVENT_MOVED_IN)
    file = other ? other : file; /* an atomic save: written to a temporary name, then renamed */
  if (!file || (event != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && event != G_FILE_MONITOR_EVENT_CREATED &&
                event != G_FILE_MONITOR_EVENT_DELETED && event != G_FILE_MONITOR_EVENT_RENAMED &&
                event != G_FILE_MONITOR_EVENT_MOVED_IN))
    return;
  char *name = g_file_get_basename(file);
  gboolean database =
      !g_strcmp0(name, "compile_commands.json") || !g_strcmp0(name, "compile_flags.txt") || !g_strcmp0(name, ".clangd");
  g_free(name);
  if (!database)
    return;
  char *uri = g_file_get_uri(file), *quoted = json_quote(uri);
  int type = event == G_FILE_MONITOR_EVENT_CREATED ? 1 : event == G_FILE_MONITOR_EVENT_DELETED ? 3 : 2;
  g_string_append_printf(l->written, "%s{\"uri\":%s,\"type\":%d}", l->written->len ? "," : "", quoted, type);
  g_free(quoted);
  g_free(uri);
  g_clear_handle_id(&l->written_id, g_source_remove);
  l->written_id = g_timeout_add(DATABASE_MS, database_written, l);
}

static void watch_databases(Lsp *l)
{
  for (int i = 0; i < 2; i++) {
    char *path = i ? g_build_filename(l->workspace, "build", NULL) : g_strdup(l->workspace);
    GFile *folder = g_file_new_for_path(path);
    l->watch[i] = g_file_monitor_directory(folder, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    if (l->watch[i])
      g_signal_connect(l->watch[i], "changed", G_CALLBACK(on_folder_changed), l);
    g_object_unref(folder);
    g_free(path);
  }
}

static void inbox_clear(Lsp *l);

/* Stops the server: stdin closes, and it exits. Requests get NULL; the files are sent again to the
 * next one. */
void lsp_server_stop(Lsp *l)
{
  GHashTableIter iter;
  gpointer doc;

  for (int i = 0; i < 2; i++)
    if (l->watch[i]) {
      g_file_monitor_cancel(l->watch[i]);
      g_signal_handlers_disconnect_by_data(l->watch[i], l);
      g_clear_object(&l->watch[i]);
    }
  g_clear_handle_id(&l->written_id, g_source_remove);
  if (l->written)
    g_string_truncate(l->written, 0);

  if (l->ch) {
    channel_close(l->ch);
    l->ch = NULL;
  }
  inbox_clear(l);
  g_clear_object(&l->process);
  g_clear_pointer(&l->err, err_tail_free); /* stopped on purpose: nothing to report */
  g_clear_handle_id(&l->init_timeout_id, g_source_remove);
  g_clear_handle_id(&l->trim_id, g_source_remove);
  g_clear_handle_id(&l->hidden_id, g_source_remove);
  l->ready = FALSE;
  g_hash_table_remove_all(l->progress); /* its work ends with it */
  g_clear_pointer(&l->progress_last, g_free);
  status_progress_changed(l->app);
  g_clear_pointer(&l->capabilities, json_node_unref);
  lsp_fail_pending(l, NULL);
  g_hash_table_iter_init(&iter, l->docs);
  while (g_hash_table_iter_next(&iter, NULL, &doc)) {
    ((Doc *)doc)->opened = FALSE;
    g_string_truncate(((Doc *)doc)->changes, 0);
  }
}

static gboolean restart(gpointer data)
{
  Lsp *l = data;

  l->restart_id = 0;
  if (!l->ch && g_hash_table_size(l->docs) > 0)
    lsp_server_start(l);
  return G_SOURCE_REMOVE;
}

/* A server that went by itself, reported once its stderr has ended. */
typedef struct {
  Lsp *lsp;
  int run; /* 1 for the first start */
  gboolean was_ready, last;
} Crash;

static void on_crash_report(const char *text, gpointer data)
{
  Crash *c = data;
  Lsp *l = c->lsp;
  const char *name = server_name(l->kind);

  g_warning("%s %s (run %d of %d)%s%s", name, c->was_ready ? "stopped by itself" : "exited before it started", c->run,
            MAX_CRASHES + 1, *text ? "; its last output:\n" : ", with nothing on stderr", text);
  if (c->last && !l->stopping) { /* not started again: the status bar says so until a restart */
    char *line = err_tail_last_line(text);
    g_free(l->failure);
    l->failure = g_strdup_printf(c->was_ready ? _("stopped by itself %d times%s%s") : _("exited at start %d times%s%s"),
                                 c->run, *line ? ": " : "", line);
    l->failed_running = c->was_ready;
    g_free(line);
    status_progress_changed(l->app);
  }
  lsp_unref(l);
  g_free(c);
}

/* The server went by itself (it crashed): started again for the open files, a few times. */
static void on_server_closed(gpointer owner)
{
  Lsp *l = owner;
  ErrTail *err = g_steal_pointer(&l->err);
  Crash *c = g_new0(Crash, 1);

  c->was_ready = l->ready;
  lsp_server_stop(l);
  if (++l->crashes <= MAX_CRASHES && !l->restart_id)
    l->restart_id = g_timeout_add_seconds(1, restart, l);
  c->lsp = l;
  c->run = l->crashes;
  c->last = l->crashes > MAX_CRASHES;
  lsp_ref(l);
  if (err)
    err_tail_finish(err, 500, on_crash_report, c); /* what it said last comes after its stdout closed */
  else
    on_crash_report("", c);
}

/* initialize answered: the encoding it chose, then the most recently used open files. */
static void on_initialized(JsonNode *result, gpointer data)
{
  Lsp *l = data;
  const char *encoding;
  GHashTableIter iter;
  gpointer doc;

  g_clear_handle_id(&l->init_timeout_id, g_source_remove);
  if (!result && l->ch && l->failure) { /* it said why: starting it again would only say it again */
    char *err = l->err ? err_tail_text(l->err) : g_strdup("");
    g_warning("%s did not start: %s%s%s", server_name(l->kind), l->failure, *err ? "; its last output:\n" : "", err);
    g_free(err);
    lsp_server_stop(l);
    return;
  }
  if (!result || !l->ch)
    return;
  if (json_at(result, "capabilities"))
    l->capabilities = json_node_copy(json_at(result, "capabilities"));
  encoding = json_string_at(result, "capabilities.positionEncoding");
  if (!encoding)
    encoding = json_string_at(result, "offsetEncoding"); /* clangd's own name for it */
  l->utf16 = g_strcmp0(encoding, "utf-8") != 0;
  l->ready = TRUE;
  status_progress_changed(l->app); /* no longer "starting" */
  lsp_notify(l, "initialized", "{}");
  char *settings = server_settings(l->kind, l->app);
  if (settings) {
    char *params = g_strdup_printf("{\"settings\":%s}", settings);
    lsp_notify(l, "workspace/didChangeConfiguration", params);
    g_free(params);
    g_free(settings);
  }
  g_hash_table_iter_init(&iter, l->docs);
  while (g_hash_table_iter_next(&iter, NULL, &doc)) {
    GHashTableIter other_iter;
    gpointer other;
    int newer = 0;
    g_hash_table_iter_init(&other_iter, l->docs);
    while (g_hash_table_iter_next(&other_iter, NULL, &other))
      if (((Doc *)other)->use > ((Doc *)doc)->use)
        newer++;
    if (newer < lsp_open_limit(l))
      doc_send(doc);
  }
}

/* The answer the server gets to one of its own requests. */
static void answer_server(Lsp *l, JsonNode *message)
{
  JsonNode *id = json_at(message, "id"), *items = json_at(message, "params.items");
  const char *method = json_string_at(message, "method");
  char *id_text = json_to_string(id, FALSE);
  GString *result = g_string_new("null");

  if (g_strcmp0(method, "workspace/applyEdit") == 0) { /* a quick fix run as a command */
    navigate_apply_edit(l->app, json_at(message, "params.edit"), FALSE, l->utf16);
    g_string_assign(result, "{\"applied\":true}");
  } else if (g_strcmp0(method, "workspace/inlayHint/refresh") == 0) { /* its hints changed (a build ended) */
    GHashTableIter iter;
    gpointer tab;
    g_hash_table_iter_init(&iter, l->docs);
    while (g_hash_table_iter_next(&iter, &tab, NULL))
      inlay_update(tab);
  } else if (g_strcmp0(method, "window/showDocument") == 0) { /* gopls' "Browse documentation" */
    g_string_printf(result, "{\"success\":%s}",
                    navigate_show_document(l->app, json_at(message, "params")) ? "true" : "false");
  } else if (g_strcmp0(method, "workspace/configuration") == 0 && items && JSON_NODE_HOLDS_ARRAY(items)) {
    char *text = server_settings(l->kind, l->app);
    JsonNode *settings = text ? json_from_string(text, NULL) : NULL;
    g_string_assign(result, "[");
    for (guint i = 0; i < json_array_get_length(json_node_get_array(items)); i++) {
      const char *section = json_string_at(json_array_get_element(json_node_get_array(items), i), "section");
      JsonNode *value = !settings ? NULL : section ? json_at(settings, section) : settings; /* "yaml", "json.format" */
      char *answer = value ? json_to_string(value, FALSE) : g_strdup("null");
      g_string_append_printf(result, "%s%s", i ? "," : "", answer);
      g_free(answer);
    }
    g_string_append(result, "]");
    if (settings)
      json_node_unref(settings);
    g_free(text);
  }
  char *body = g_strdup_printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}", id_text, result->str);
  channel_send(l->ch, body);
  g_free(body);
  g_string_free(result, TRUE);
  g_free(id_text);
}

/* $/progress: work the server reports ("begin" with a title, "report"s, "end"), like loading the
 * project or indexing; kept by token for the status bar. */
static void progress(Lsp *l, JsonNode *message)
{
  JsonNode *token = json_at(message, "params.token");
  const char *kind = json_string_at(message, "params.value.kind");
  char *key = token ? json_to_string(token, FALSE) : NULL;

  if (!key || !kind) {
    g_free(key);
    return;
  }
  if (strcmp(kind, "end") == 0) {
    g_hash_table_remove(l->progress, key);
    if (g_strcmp0(key, l->progress_last) == 0)
      g_clear_pointer(&l->progress_last, g_free);
    g_free(key);
  } else {
    const char *detail = json_string_at(message, "params.value.message");
    JsonNode *percentage = json_at(message, "params.value.percentage");
    Progress *p = g_hash_table_lookup(l->progress, key);
    if (!p) {
      p = g_new0(Progress, 1);
      p->title = g_strdup(json_string_at(message, "params.value.title"));
      g_hash_table_insert(l->progress, g_strdup(key), p);
    }
    GString *text = g_string_new(p->title ? p->title : _("Working"));
    if (percentage && JSON_NODE_HOLDS_VALUE(percentage))
      g_string_append_printf(text, " %d%%", (int)json_node_get_int(percentage));
    if (detail && *detail)
      g_string_append_printf(text, " (%s)", detail);
    g_free(p->text);
    p->text = g_string_free(text, FALSE);
    g_free(l->progress_last);
    l->progress_last = key;
  }
  status_progress_changed(l->app);
}

/* The editor whose file uri is, or NULL. */
static Tab *tab_of_uri(Lsp *l, const char *uri)
{
  char *path = uri ? lsp_uri_to_path(uri) : NULL;
  GHashTableIter iter;
  gpointer tab;
  Tab *found = NULL;

  g_hash_table_iter_init(&iter, l->docs);
  while (path && !found && g_hash_table_iter_next(&iter, &tab, NULL))
    if (g_strcmp0(((Tab *)tab)->path, path) == 0)
      found = tab;
  g_free(path);
  return found;
}

/* Whether diagnostics has an #include not found (clangd's code "pp_file_not_found"). */
static gboolean include_not_found(JsonNode *diagnostics)
{
  JsonArray *array = diagnostics && JSON_NODE_HOLDS_ARRAY(diagnostics) ? json_node_get_array(diagnostics) : NULL;

  for (guint i = 0; array && i < json_array_get_length(array); i++)
    if (g_strcmp0(json_string_at(json_array_get_element(array, i), "code"), "pp_file_not_found") == 0)
      return TRUE;
  return FALSE;
}

/* A message from the server: an answer, one of its own requests, or a notification. */
static void dispatch(Lsp *l, JsonNode *message)
{
  const char *method = json_string_at(message, "method");
  JsonNode *id = json_at(message, "id");

  if (method && id) {
    answer_server(l, message);
  } else if (g_strcmp0(method, "textDocument/publishDiagnostics") == 0) {
    Tab *tab = tab_of_uri(l, json_string_at(message, "params.uri"));
    if (tab) {
      doc_of(tab)->include_missing = include_not_found(json_at(message, "params.diagnostics"));
      diagnostics_show(tab, json_at(message, "params.diagnostics")); /* updates the status bar */
    }
  } else if (g_strcmp0(method, "$/progress") == 0) {
    progress(l, message);
  } else if (g_strcmp0(method, "window/showMessage") == 0) {
    gint64 type = json_int_at(message, "params.type", 3);
    const char *text = json_string_at(message, "params.message");
    if (text && *text) {
      if (type <= 2)
        g_warning("%s: %s", server_name(l->kind), text);
      else
        g_message("%s: %s", server_name(l->kind), text);
    }
  } else if (g_strcmp0(method, "window/logMessage") == 0) {
    const char *text = json_string_at(message, "params.message");
    if (text && *text)
      g_debug("%s: %s", server_name(l->kind), text);
  } else if (g_strcmp0(method, "textDocument/inactiveRegions") == 0) { /* clangd's: #if branches left out */
    Tab *tab = tab_of_uri(l, json_string_at(message, "params.textDocument.uri"));
    if (tab)
      semantic_inactive(tab, json_at(message, "params.regions"));
  } else if (!method && id && JSON_NODE_HOLDS_VALUE(id)) {
    gint64 number = json_node_get_int(id);
    Pending *p = g_hash_table_lookup(l->pending, &number);
    if (p && json_at(message, "error")) {
      const char *why = json_string_at(message, "error.message");
      gint64 code = json_int_at(message, "error.code", 0);
      g_debug("%s %s error (%" G_GINT64_FORMAT "): %s", server_name(l->kind), p->method ? p->method : "?", code,
              why && *why ? why : "unknown");
      if (!l->ready) { /* initialize failed: on_initialized stops it */
        g_free(l->failure);
        l->failure = g_strdup(why && *why ? why : N_("initialize failed"));
      }
    }
    if (p)
      lsp_finish(p, p->cancelled ? NULL : json_at(message, "result"));
  }
}

/* Parsing a message takes about 80 ms per megabyte, and a big file's symbols or semantic tokens are
 * megabytes: a message this big is parsed in a thread. The ones after it wait in l->inbox for it,
 * so they are still handled in the order they came. Inlay hints for a screen of a hint-heavy file
 * (55 KB) and a completion list (30 KB) took up to 4 ms each on the main thread while typing; the
 * many small ones (diagnostics, highlights, a few KB at most) take microseconds and stay there. */
#define PARSE_IN_THREAD 16384

typedef struct {
  Lsp *lsp; /* NULL once the server stopped: the thread's result is thrown away */
  char *body;
  gboolean big;       /* parsed in a thread */
  gboolean ready;     /* parsed, or small (parsed when its turn comes) */
  JsonParser *parser; /* a big one's, NULL when it was not JSON */
} Incoming;

/* Freeing a big message's JsonParser (tens of thousands of hash tables) takes ~100 ms: do it off
 * the main thread, matching parse_in_thread(). */
typedef struct {
  JsonParser *parser;
  char *body;
} FreeIncoming;

static void free_in_thread(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data,
                           GCancellable *cancel G_GNUC_UNUSED)
{
  FreeIncoming *f = data;

  g_clear_object(&f->parser);
  g_free(f->body);
  g_free(f);
  g_task_return_boolean(task, TRUE);
}

static void incoming_free(Incoming *in)
{
  if (in->big && in->parser) {
    FreeIncoming *f = g_new0(FreeIncoming, 1);
    GTask *task = g_task_new(NULL, NULL, NULL, NULL);
    f->parser = in->parser;
    f->body = in->body;
    in->parser = NULL;
    in->body = NULL;
    g_task_set_task_data(task, f, NULL);
    g_task_run_in_thread(task, free_in_thread);
    g_object_unref(task);
  } else {
    g_clear_object(&in->parser);
    g_free(in->body);
  }
  g_free(in);
}

/* A message's turn: a big one was parsed already, a small one is parsed now. */
static void handle(Lsp *l, const char *body, JsonParser *parsed)
{
  JsonParser *parser = parsed ? g_object_ref(parsed) : json_parser_new_immutable();
  JsonNode *message;

  l->active = g_get_monotonic_time();
  if ((parsed || json_parser_load_from_data(parser, body, -1, NULL)) && (message = json_parser_get_root(parser)))
    dispatch(l, message);
  g_object_unref(parser);
}

/* Handles the messages at the head of the inbox that are ready. */
static void drain(Lsp *l)
{
  Incoming *in;

  while ((in = g_queue_peek_head(&l->inbox)) && in->ready) {
    g_queue_pop_head(&l->inbox);
    if (!in->big)
      handle(l, in->body, NULL);
    else if (in->parser) /* else not JSON: dropped */
      handle(l, NULL, in->parser);
    incoming_free(in);
  }
}

static void parse_in_thread(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data,
                            GCancellable *cancel G_GNUC_UNUSED)
{
  Incoming *in = data;
  JsonParser *parser = json_parser_new_immutable();

  if (json_parser_load_from_data(parser, in->body, -1, NULL))
    in->parser = parser;
  else
    g_object_unref(parser);
  g_task_return_boolean(task, TRUE);
}

static void on_parsed(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data G_GNUC_UNUSED)
{
  Incoming *in = g_task_get_task_data(G_TASK(result));

  if (!in->lsp) { /* the server stopped meanwhile */
    incoming_free(in);
    return;
  }
  in->ready = TRUE;
  drain(in->lsp);
}

/* The server stopped: the messages waiting go; one still being parsed is dropped when it is done. */
static void inbox_clear(Lsp *l)
{
  Incoming *in;

  while ((in = g_queue_pop_head(&l->inbox))) {
    if (in->ready)
      incoming_free(in);
    else
      in->lsp = NULL; /* on_parsed frees it */
  }
}

static void on_message(gpointer owner, const char *body)
{
  Lsp *l = owner;
  size_t length = strlen(body);
  Incoming *in;

  if (g_queue_is_empty(&l->inbox) && length < PARSE_IN_THREAD) {
    handle(l, body, NULL);
    return;
  }
  in = g_new0(Incoming, 1);
  in->lsp = l;
  in->body = g_strdup(body);
  g_queue_push_tail(&l->inbox, in);
  if (length < PARSE_IN_THREAD) {
    in->ready = TRUE; /* parsed when its turn comes */
    return;
  }
  in->big = TRUE;
  GTask *task = g_task_new(NULL, NULL, on_parsed, NULL);
  g_task_set_task_data(task, in, NULL);
  g_task_run_in_thread(task, parse_in_thread);
  g_object_unref(task);
}

/* clangd's environment as settings.clangd says (lsp/servers.c). glibc's allocator is what makes
 * clangd big, not its own data: each thread grows an arena of its own (with 25 files it held 1.5 GB
 * for 130 MB of data), and freeing a big block moves the mmap threshold up to 32 MB, after which big
 * blocks come from the heap and stay taken once freed. One arena and a 64 KB threshold took clangd
 * from 1000-1190 MB to 550 MB on a C++ project (Eigen), as fast; its index stays the same. Its
 * preamble files go to t-code's cache folder: /tmp is often RAM (tmpfs), and a killed clangd leaves
 * them there. */
static void set_clangd_env(GSubprocessLauncher *launcher, App *t)
{
  char *tunables = server_clangd_tunables(t, g_getenv("GLIBC_TUNABLES"));

  if (tunables)
    g_subprocess_launcher_setenv(launcher, "GLIBC_TUNABLES", tunables, TRUE);
  g_free(tunables);
  if (t->settings.clangd.pch_on_disk && t->settings.clangd.preamble_dir) {
    char *dir = server_preamble_dir(NULL);
    if (dir)
      g_subprocess_launcher_setenv(launcher, "TMPDIR", dir, TRUE);
    g_free(dir);
  }
}

static guint init_timeout_ms = INIT_TIMEOUT_MS; /* tests wait less */

/* No answer to initialize: it hangs (or waits for something it never gets). */
static gboolean on_init_timeout(gpointer data)
{
  Lsp *l = data;
  char *err = l->err ? err_tail_text(l->err) : g_strdup("");

  l->init_timeout_id = 0;
  g_free(l->failure);
  l->failure = g_strdup_printf(_("no answer to initialize in %u s"), init_timeout_ms / 1000);
  l->failed_running = FALSE;
  g_warning("%s did not start: no answer to initialize in %u s%s%s", server_name(l->kind), init_timeout_ms / 1000,
            *err ? "; its last output:\n" : "", err);
  g_free(err);
  lsp_server_stop(l); /* the status bar shows the failure */
  return G_SOURCE_REMOVE;
}

/* The tsserver.js the TypeScript server is given (initializationOptions' tsserver.path), or NULL to
 * let it look in the project and next to itself. In a trusted folder (project/trust.h) the TypeScript
 * of the package an open file is in when it is not the project's own (see server_typescript_path);
 * elsewhere the one the server was installed with, as it would load the project's own otherwise.
 * *refused when that is not there either. */
static char *typescript_for(Lsp *l, gboolean *refused)
{
  GHashTableIter iter;
  gpointer tab;
  char *local = NULL, *global;

  *refused = FALSE;
  g_hash_table_iter_init(&iter, l->docs);
  while (!local && g_hash_table_iter_next(&iter, &tab, NULL))
    local = server_typescript_path(((Tab *)tab)->path, l->workspace);
  if (local ? trust_project(l->app, N_("its TypeScript")) : trust_folder(l->app))
    return local;
  g_free(local);
  if (!(global = server_global_typescript()))
    *refused = TRUE;
  return global;
}

/* options with "tsserver":{"path":path} added. */
static char *with_tsserver(char *options, char *path)
{
  if (!path || !options || !g_str_has_suffix(options, "}"))
    return g_free(path), options;
  char *quoted = json_quote(path);
  options[strlen(options) - 1] = '\0';
  char *with = g_strdup_printf("%s,\"tsserver\":{\"path\":%s}}", options, quoted);
  g_free(quoted);
  g_free(path);
  g_free(options);
  return with;
}

/* Starts the server in the project folder and sends initialize; the files follow its answer. */
/* The server's resident memory in KB (VmRSS; Windows' working set), 0 when it cannot be read. */
static guint64 resident_kb(Lsp *l)
{
  const char *id = l->process ? g_subprocess_get_identifier(l->process) : NULL;
  char *path, *text = NULL, *line;
  guint64 kb = 0;

  if (!id)
    return 0;
#ifdef G_OS_WIN32 /* no /proc: the working set, as the Process Monitor shows it */
  Win32Proc proc;
  if (win32_proc_read(atoi(id), &proc)) {
    kb = proc.rss / 1024;
    g_free(proc.name);
  }
  (void)path;
  (void)text;
  (void)line;
  return kb;
#endif
  path = g_strdup_printf("/proc/%s/status", id);
  if (g_file_get_contents(path, &text, NULL, NULL) && (line = strstr(text, "\nVmRSS:")))
    kb = g_ascii_strtoull(line + strlen("\nVmRSS:"), NULL, 10);
  g_free(text);
  g_free(path);
  return kb;
}

static void restart_for_memory(Lsp *l, guint64 rss_kb, guint64 base_kb, const char *what)
{
  g_message("restarting %s to give back memory: %" G_GUINT64_FORMAT " MB resident, %" G_GUINT64_FORMAT " MB %s",
            server_name(l->kind), rss_kb / 1024, base_kb / 1024, what);
  lsp_server_stop(l);
  lsp_server_start(l); /* the open files go again once it has answered initialize */
}

static gboolean restart_later(gpointer data)
{
  Lsp *l = data;

  if (l->process && !l->stopping)
    restart_for_memory(l, resident_kb(l), l->own_kb + l->gap_base, "for its own data and where it settled");
  return G_SOURCE_REMOVE;
}

/* clangd's answer to $/memoryUsage: what it uses itself. What it holds beyond that (code, caches, memory
 * it freed but keeps resident) is noted once it settled; grown far above that, it starts again. Only the
 * quiet check's question decides (l->own_check): the Process Monitor's only reads the number. */
static void on_memory_usage(JsonNode *result, gpointer data)
{
  Lsp *l = data;
  JsonObject *usage = result && JSON_NODE_HOLDS_OBJECT(result) ? json_node_get_object(result) : NULL;
  gboolean check = l->own_check, restart = FALSE;
  guint64 rss, gap, growth_kb;

  l->own_check = FALSE;
  if (usage && json_object_has_member(usage, "_total") && l->process && !l->stopping && (rss = resident_kb(l))) {
    l->own_kb = (guint64)json_object_get_int_member(usage, "_total") / 1024;
    gap = rss > l->own_kb ? rss - l->own_kb : 0;
    growth_kb = (guint64)l->app->settings.server_restart_mb * 1024;
    if (check && (!l->gap_base || gap < l->gap_base))
      l->gap_base = MAX(gap, 1);
    else if (check)
      restart = growth_kb && l->trim_id && gap > l->gap_base + MAX(growth_kb, l->rss_base / 4);
  }
  if (restart)
    g_idle_add_full(G_PRIORITY_DEFAULT, restart_later, l, (GDestroyNotify)lsp_unref); /* takes the reference */
  else
    lsp_unref(l);
}

/* Asks clangd what it uses itself: for the quiet check (check), whose answer may restart it, or for the
 * Process Monitor, not more often than every few seconds. */
static void ask_memory_usage(Lsp *l, gboolean check)
{
  if (l->kind != SERVER_CLANGD || !l->ready || !l->ch ||
      (!check && g_get_monotonic_time() - l->own_asked < 3 * G_USEC_PER_SEC))
    return;
  l->own_asked = g_get_monotonic_time();
  l->own_check = check;
  lsp_ref(l);
  lsp_send(l, NULL, "$/memoryUsage", "{}", NULL, on_memory_usage, l);
}

/* Every TRIM_CHECK_SECONDS: once the server is quiet, where it settled after its start is noted;
 * later, if files were closed and it is far above that, it starts again with the open files (what
 * it freed stays resident, fragmented, until it exits). */
static gboolean trim_check(gpointer data)
{
  Lsp *l = data;
  guint64 rss, growth_kb;

  /* A request still waiting after the quiet time is not counted: a server may never answer some. */
  if (!l->ready || g_hash_table_size(l->progress) > 0 || g_hash_table_size(l->docs) == 0 ||
      g_get_monotonic_time() - l->active < TRIM_QUIET_SECONDS * G_USEC_PER_SEC || !(rss = resident_kb(l)))
    return G_SOURCE_CONTINUE; /* busy, or without files: the idle stop comes */
  ask_memory_usage(l, TRUE);  /* clangd: what it holds beyond its own data decides too */
  if (!l->rss_base || rss < l->rss_base) {
    l->rss_base = rss;
    return G_SOURCE_CONTINUE;
  }
  growth_kb = (guint64)l->app->settings.server_restart_mb * 1024;
  if (!l->closed || !growth_kb || rss < l->rss_base + MAX(growth_kb, l->rss_base / 4))
    return G_SOURCE_CONTINUE;
  l->trim_id = 0; /* this source ends here */
  restart_for_memory(l, rss, l->rss_base, "after its start");
  return G_SOURCE_REMOVE;
}

/* Whether a tab of one of l's files is on screen. */
static gboolean any_shown(Lsp *l)
{
  GHashTableIter iter;
  gpointer value;

  g_hash_table_iter_init(&iter, l->docs);
  while (g_hash_table_iter_next(&iter, NULL, &value)) {
    Tab *tab = ((Doc *)value)->tab;
    if (tab->source && gtk_widget_get_mapped(GTK_WIDGET(tab->source)))
      return TRUE;
  }
  return FALSE;
}

/* None of its files shown for server_hidden_seconds: the server stops, giving its memory back; showing one
 * of them starts it again (on_view_mapped → lsp_touch). Not while it reports work ($/progress: indexing). */
static gboolean hidden_check(gpointer data)
{
  Lsp *l = data;
  int seconds = server_hidden_seconds(l->app, l->kind);
  gint64 now = g_get_monotonic_time();
  guint files = g_hash_table_size(l->docs);

  if (seconds < 0 || !l->ready || files == 0 || g_hash_table_size(l->progress) > 0 || any_shown(l)) {
    l->shown = now; /* without files the idle stop comes */
    return G_SOURCE_CONTINUE;
  }
  if (now - l->shown < (gint64)seconds * G_USEC_PER_SEC)
    return G_SOURCE_CONTINUE;
  g_message("stopping %s: none of its %u files shown for %d s; it starts again when one is", server_name(l->kind),
            files, seconds);
  l->hidden_id = 0; /* this source ends here */
  lsp_server_stop(l);
  return G_SOURCE_REMOVE;
}

void lsp_server_start(Lsp *l)
{
  gboolean refused = FALSE;
  char *tsserver = l->kind == SERVER_TYPESCRIPT ? typescript_for(l, &refused) : NULL;
  char **argv;
  GSubprocessLauncher *launcher;
  GError *error = NULL;
  char *uri, *quoted, *params, *options;

  if (refused) { /* nothing but the project's own TypeScript */
    g_set_str(&l->failure, N_("no TypeScript of its own (npm install -g typescript), and the folder is not trusted"));
    g_warning("%s did not start: %s", server_name(l->kind), l->failure);
    return;
  }
  argv = server_argv(l->app, l->kind);
  launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                       G_SUBPROCESS_FLAGS_STDERR_PIPE);
  g_subprocess_launcher_set_cwd(launcher, l->workspace);
  if (l->kind == SERVER_CLANGD)
    set_clangd_env(launcher, l->app);
  if (l->kind >= SERVER_PLUGIN) { /* the user's setting, whatever its manifest chose */
    char *hidden = g_strdup_printf("%d", l->app->settings.server_hidden);
    g_subprocess_launcher_setenv(launcher, "TCODE_SERVER_HIDDEN_SECONDS", hidden, TRUE);
    g_free(hidden);
  }
  l->process = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv, &error);
  g_object_unref(launcher);
  if (l->process)
    g_message("started %s (%s) in %s", server_name(l->kind), argv[0], l->workspace);
  g_strfreev(argv);
  if (!l->process) {
    g_warning("cannot start %s: %s", server_name(l->kind), error->message);
    l->missing = TRUE;
    g_clear_error(&error);
    g_free(tsserver);
    return;
  }
  l->err = err_tail_new(g_subprocess_get_stderr_pipe(l->process));
  if (l->kind == SERVER_CLANGD) {
    if (!l->written)
      l->written = g_string_new(NULL);
    watch_databases(l);
  }
  l->ch = channel_new(g_subprocess_get_stdout_pipe(l->process), g_subprocess_get_stdin_pipe(l->process),
                      G_OBJECT(l->process), l);
  l->ch->message = on_message;
  status_progress_changed(l->app); /* "starting" */
  l->ch->on_closed = on_server_closed;
  channel_read(l->ch);
  l->rss_base = 0;
  l->own_kb = l->gap_base = 0;
  l->closed = FALSE;
  l->active = g_get_monotonic_time();
  if (server_restarts_cheaply(l->kind))
    l->trim_id = g_timeout_add_seconds(TRIM_CHECK_SECONDS, trim_check, l);
  l->shown = l->active;
  l->hidden_id = g_timeout_add_seconds(HIDDEN_CHECK_SECONDS, hidden_check, l);

  options = server_options(l->kind, l->app);
  options = with_tsserver(options, tsserver);
  uri = lsp_path_to_uri(l->workspace);
  quoted = json_quote(uri ? uri : "");
  params = g_strdup_printf(
      "{\"processId\":%d,\"rootUri\":%s,\"workspaceFolders\":[{\"uri\":%s,\"name\":\"root\"}],"
      "\"capabilities\":{"
      "\"general\":{\"positionEncodings\":[\"utf-8\",\"utf-16\"]},"
      "\"window\":{\"workDoneProgress\":true,\"showDocument\":{\"support\":true}},"
      "\"workspace\":{\"inlayHint\":{\"refreshSupport\":true}},"
      "\"offsetEncoding\":[\"utf-8\",\"utf-16\"],"
      "\"textDocument\":{"
      "\"synchronization\":{\"didSave\":true},"
      "\"publishDiagnostics\":{\"relatedInformation\":false},"
      "\"inactiveRegionsCapabilities\":{\"inactiveRegions\":true},"
      "\"completion\":{\"contextSupport\":true,\"editsNearCursor\":true,\"completionItem\":{\"snippetSupport\":true,"
      "\"documentationFormat\":[\"plaintext\"],\"labelDetailsSupport\":true}},"
      "\"hover\":{\"contentFormat\":[\"plaintext\"]},"
      "\"signatureHelp\":{\"signatureInformation\":{\"documentationFormat\":[\"plaintext\"],"
      "\"parameterInformation\":{\"labelOffsetSupport\":true},\"activeParameterSupport\":true}},"
      "\"codeAction\":{\"isPreferredSupport\":true,\"codeActionLiteralSupport\":{\"codeActionKind\":"
      "{\"valueSet\":[\"quickfix\",\"refactor\",\"refactor.extract\",\"refactor.inline\",\"refactor.rewrite\","
      "\"source\",\"source.organizeImports\"]}}},"
      "\"definition\":{},\"declaration\":{},\"references\":{},\"formatting\":{},\"rename\":{},\"inlayHint\":{},"
      "\"callHierarchy\":{},\"typeHierarchy\":{},"
      "\"semanticTokens\":{\"requests\":{\"full\":{\"delta\":true}},\"formats\":[\"relative\"],"
      "\"tokenTypes\":[\"namespace\",\"type\",\"class\",\"enum\",\"interface\",\"struct\",\"typeParameter\","
      "\"parameter\",\"variable\",\"property\",\"enumMember\",\"function\",\"method\",\"macro\",\"concept\"],"
      "\"tokenModifiers\":[\"declaration\",\"definition\",\"readonly\",\"static\",\"deprecated\"]}}}}",
      getpid(), quoted, quoted);
  if (options) {
    params[strlen(params) - 1] = '\0'; /* its closing brace */
    char *with = g_strdup_printf("%s,\"initializationOptions\":%s}", params, options);
    g_free(params);
    params = with;
  }
  lsp_send(l, NULL, "initialize", params, NULL, on_initialized, l);
  l->init_timeout_id = g_timeout_add(init_timeout_ms, on_init_timeout, l);
  g_free(params);
  g_free(options);
  g_free(quoted);
  g_free(uri);
}

/* settings.server_idle seconds without editors: the server stops. */
gboolean lsp_idle_stop(gpointer data)
{
  Lsp *l = data;

  l->idle_id = 0;
  if (g_hash_table_size(l->docs) == 0)
    lsp_server_stop(l);
  return G_SOURCE_REMOVE;
}

guint64 lsp_own_memory(App *t, int pid)
{
  for (guint i = 0; t->lsps && i < t->lsps->len; i++) {
    Lsp *l = g_ptr_array_index(t->lsps, i);
    const char *id = l->process ? g_subprocess_get_identifier(l->process) : NULL;
    if (id && atoi(id) == pid && l->kind == SERVER_CLANGD) {
      ask_memory_usage(l, FALSE);
      return l->own_kb * 1024;
    }
  }
  return 0;
}

void lsp_own_processes(App *t, GHashTable *owners)
{
  for (guint i = 0; t->lsps && i < t->lsps->len; i++) {
    Lsp *l = g_ptr_array_index(t->lsps, i);
    const char *id = l->process ? g_subprocess_get_identifier(l->process) : NULL;
    if (id) {
      char *label = g_strdup_printf(_("Language server: %s"), server_name(l->kind));
      procs_own(owners, atoi(id), PROC_SERVER, label);
      g_free(label);
    }
  }
}
