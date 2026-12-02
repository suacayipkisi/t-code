/*
 * An editor's symbols (see symbols.h).
 */
#include "lsp/symbols/symbols.h"

#include "editor/decor/breadcrumbs.h"
#include "editor/editorview.h"
#include "lsp/client/client.h"
#include "lsp/json.h"
#include "lsp/symbols/hierarchy.h"
#include "lsp/symbols/outline.h"

#define SYMBOLS_MS 500        /* after the last change */
#define CURSOR_MS 120         /* the cursor rests this long before the breadcrumbs follow it */
#define SYMBOLS_IN_THREAD 500 /* answers this big are built (and old trees freed) off the main thread */

struct Symbols {
  Tab *tab;
  GtkTextBuffer *buffer; /* outlives the page: the tab symbols_holds a reference */
  GPtrArray *roots;      /* Sym; NULL before the first answer */
  guint update_id, cursor_id;
  GCancellable *asking;
};

typedef struct {
  Symbols *symbols;
  GCancellable *cancel;
  guint changes; /* the text it is about (tab->view->changes): an answer about older text is dropped */
  gboolean utf16;
} SymbolsAsking;

static Symbols *symbols_of(Tab *tab)
{
  return tab && tab->view ? tab->view->symbols : NULL;
}

static void sym_free(Sym *sym)
{
  g_free(sym->name);
  g_free(sym->detail);
  g_ptr_array_unref(sym->children);
  g_free(sym);
}

static Sym *sym_new(void)
{
  Sym *sym = g_new0(Sym, 1);

  sym->children = g_ptr_array_new_with_free_func((GDestroyNotify)sym_free);
  return sym;
}

/* Where an answer's positions go: its editor, and the line asked for last (an answer has tens of
 * thousands of positions in a big file, nearly all on ASCII lines, a few on each). */
typedef struct {
  Tab *tab;
  gboolean utf16;
  gint64 line; /* the line below is about; -1 for none yet */
  gboolean ascii;
  int length; /* its characters, without the line end */
} Where;

/* A position of the answer as the editor's line and character offset. On an ASCII line a character is
 * a byte and a UTF-16 unit: the offset is the position's, up to the line's end. */
static void symbols_position(Where *w, JsonNode *position, int *line, int *column)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(w->tab->buffer);
  gint64 at_line = json_int_at(position, "line", 0), character = json_int_at(position, "character", 0);
  GtkTextIter iter;

  if (at_line != w->line) {
    w->line = at_line;
    w->ascii = at_line >= 0 && at_line < gtk_text_buffer_get_line_count(buffer);
    if (w->ascii) {
      gtk_text_buffer_get_iter_at_line(buffer, &iter, (int)at_line);
      w->ascii = gtk_text_iter_get_bytes_in_line(&iter) == gtk_text_iter_get_chars_in_line(&iter);
      if (!gtk_text_iter_ends_line(&iter))
        gtk_text_iter_forward_to_line_end(&iter);
      w->length = gtk_text_iter_get_line_offset(&iter);
    }
  }
  if (w->ascii) {
    *line = (int)at_line;
    *column = (int)CLAMP(character, 0, w->length);
    return;
  }
  lsp_iter_at_encoding(w->tab, position, &iter, w->utf16);
  *line = gtk_text_iter_get_line(&iter);
  *column = gtk_text_iter_get_line_offset(&iter);
}

static void symbols_range(Where *w, Sym *sym, JsonNode *range)
{
  symbols_position(w, json_at(range, "start"), &sym->line, &sym->column);
  symbols_position(w, json_at(range, "end"), &sym->end_line, &sym->end_column);
}

/* A DocumentSymbol and its children. */
static Sym *symbols_from_document(Where *w, JsonNode *node)
{
  Sym *sym = sym_new();
  JsonNode *children = json_at(node, "children"), *selection = json_at(node, "selectionRange.start");

  sym->name = g_strdup(json_string_at(node, "name") ?: "");
  sym->detail = g_strdup(json_string_at(node, "detail"));
  sym->kind = (int)json_int_at(node, "kind", 0);
  symbols_range(w, sym, json_at(node, "range"));
  if (selection)
    symbols_position(w, selection, &sym->name_line, &sym->name_column);
  else {
    sym->name_line = sym->line;
    sym->name_column = sym->column;
  }
  for (guint i = 0;
       children && JSON_NODE_HOLDS_ARRAY(children) && i < json_array_get_length(json_node_get_array(children)); i++)
    g_ptr_array_add(sym->children, symbols_from_document(w, json_array_get_element(json_node_get_array(children), i)));
  return sym;
}

static int symbols_by_place(gconstpointer a, gconstpointer b)
{
  const Sym *x = *(Sym **)a, *y = *(Sym **)b;

  if (x->line != y->line)
    return x->line - y->line;
  if (x->column != y->column)
    return x->column - y->column;
  return (y->end_line - y->line) - (x->end_line - x->line); /* the bigger one first: it symbols_holds the other */
}

static gboolean symbols_holds(const Sym *outer, const Sym *inner)
{
  gboolean starts = outer->line < inner->line || (outer->line == inner->line && outer->column <= inner->column);
  gboolean ends = outer->end_line > inner->end_line ||
                  (outer->end_line == inner->end_line && outer->end_column >= inner->end_column);
  return starts && ends;
}

/* SymbolInformation[]: flat, nested here by their ranges. */
static GPtrArray *symbols_from_information(Where *w, JsonArray *array)
{
  GPtrArray *all = g_ptr_array_new(), *roots = g_ptr_array_new_with_free_func((GDestroyNotify)sym_free);
  GPtrArray *open = g_ptr_array_new(); /* the symbols holding the next one, outermost first */

  for (guint i = 0; i < json_array_get_length(array); i++) {
    JsonNode *node = json_array_get_element(array, i);
    Sym *sym = sym_new();
    sym->name = g_strdup(json_string_at(node, "name") ?: "");
    sym->detail = g_strdup(json_string_at(node, "containerName"));
    sym->kind = (int)json_int_at(node, "kind", 0);
    symbols_range(w, sym, json_at(node, "location.range"));
    sym->name_line = sym->line;
    sym->name_column = sym->column;
    g_ptr_array_add(all, sym);
  }
  g_ptr_array_sort(all, symbols_by_place);
  for (guint i = 0; i < all->len; i++) {
    Sym *sym = all->pdata[i];
    while (open->len > 0 && !symbols_holds(open->pdata[open->len - 1], sym))
      g_ptr_array_remove_index(open, open->len - 1);
    g_ptr_array_add(open->len > 0 ? ((Sym *)open->pdata[open->len - 1])->children : roots, sym);
    g_ptr_array_add(open, sym);
  }
  g_ptr_array_unref(open);
  g_ptr_array_unref(all);
  return roots;
}

/* What worker threads read positions against: a copy of the editor's text taken with the answer (its
 * version), so they convert positions as symbols_position does without touching the buffer. */
typedef struct {
  char *text;
  gsize size;
  GArray *starts; /* gsize: where each line starts in text */
  gboolean utf16;
  gint64 line; /* the line below is about; -1 for none yet */
  const char *at;
  gsize bytes; /* its bytes, without the line end */
  gboolean ascii;
  int length; /* its characters */
} RawText;

static RawText *raw_text_new(GtkTextBuffer *buffer, gboolean utf16)
{
  RawText *raw = g_new0(RawText, 1);
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  raw->text = gtk_text_buffer_get_slice(buffer, &start, &end, TRUE); /* one character per offset */
  raw->size = strlen(raw->text);
  raw->utf16 = utf16;
  raw->line = -1;
  return raw;
}

static void raw_text_free(RawText *raw)
{
  if (!raw)
    return;
  g_free(raw->text);
  if (raw->starts)
    g_array_unref(raw->starts);
  g_free(raw);
}

/* A position as the editor's line and character offset (see symbols_position). Runs in the thread. */
static void raw_position(RawText *raw, JsonNode *position, int *line, int *column)
{
  gint64 at_line = MAX(json_int_at(position, "line", 0), 0), character = json_int_at(position, "character", 0);

  if (!raw->starts) { /* the line starts, once */
    gsize zero = 0;
    raw->starts = g_array_new(FALSE, FALSE, sizeof(gsize));
    g_array_append_val(raw->starts, zero);
    for (const char *nl = raw->text; (nl = memchr(nl, '\n', raw->size - (gsize)(nl - raw->text))); nl++) {
      gsize next = (gsize)(nl - raw->text) + 1;
      g_array_append_val(raw->starts, next);
    }
  }
  if (at_line >= raw->starts->len) { /* past the end: the end */
    at_line = raw->starts->len - 1;
    character = G_MAXINT64;
  }
  if (at_line != raw->line) {
    gsize from = g_array_index(raw->starts, gsize, at_line);
    gsize to = (guint)at_line + 1 < raw->starts->len ? g_array_index(raw->starts, gsize, at_line + 1) - 1 : raw->size;
    if (to > from && raw->text[to - 1] == '\r')
      to--;
    raw->line = at_line;
    raw->at = raw->text + from;
    raw->bytes = to - from;
    raw->ascii = TRUE;
    for (gsize k = 0; k < raw->bytes && raw->ascii; k++)
      raw->ascii = (guchar)raw->at[k] < 0x80;
    raw->length = raw->ascii ? (int)raw->bytes : (int)g_utf8_strlen(raw->at, (gssize)raw->bytes);
  }
  *line = (int)at_line;
  if (raw->ascii) {
    *column = (int)CLAMP(character, 0, raw->length);
    return;
  }
  /* Character by character, so a position inside a character (or past the line) cannot be. */
  const char *p = raw->at, *end = raw->at + raw->bytes;
  gint64 units = 0;
  int chars = 0;
  for (; p < end; p = g_utf8_next_char(p), chars++) {
    gunichar c = g_utf8_get_char(p);
    units += raw->utf16 ? (c >= 0x10000 ? 2 : 1) : g_unichar_to_utf8(c, NULL);
    if (units > character)
      break;
  }
  *column = chars;
}

/* Pure GLib variants of symbols_from_document / symbols_from_information for worker threads: no
 * GtkTextBuffer access, positions read against a RawText. */
static void symbols_range_raw(RawText *raw, Sym *sym, JsonNode *range)
{
  raw_position(raw, json_at(range, "start"), &sym->line, &sym->column);
  raw_position(raw, json_at(range, "end"), &sym->end_line, &sym->end_column);
}

static Sym *symbols_from_document_raw(RawText *raw, JsonNode *node)
{
  Sym *sym = sym_new();
  JsonNode *children = json_at(node, "children"), *selection = json_at(node, "selectionRange.start");

  sym->name = g_strdup(json_string_at(node, "name") ?: "");
  sym->detail = g_strdup(json_string_at(node, "detail"));
  sym->kind = (int)json_int_at(node, "kind", 0);
  symbols_range_raw(raw, sym, json_at(node, "range"));
  if (selection) {
    raw_position(raw, selection, &sym->name_line, &sym->name_column);
  } else {
    sym->name_line = sym->line;
    sym->name_column = sym->column;
  }
  for (guint i = 0;
       children && JSON_NODE_HOLDS_ARRAY(children) && i < json_array_get_length(json_node_get_array(children)); i++)
    g_ptr_array_add(sym->children,
                    symbols_from_document_raw(raw, json_array_get_element(json_node_get_array(children), i)));
  return sym;
}

static GPtrArray *symbols_from_information_raw(RawText *raw, JsonArray *array)
{
  GPtrArray *all = g_ptr_array_new(), *roots = g_ptr_array_new_with_free_func((GDestroyNotify)sym_free);
  GPtrArray *open = g_ptr_array_new();

  for (guint i = 0; i < json_array_get_length(array); i++) {
    JsonNode *node = json_array_get_element(array, i);
    Sym *sym = sym_new();
    sym->name = g_strdup(json_string_at(node, "name") ?: "");
    sym->detail = g_strdup(json_string_at(node, "containerName"));
    sym->kind = (int)json_int_at(node, "kind", 0);
    symbols_range_raw(raw, sym, json_at(node, "location.range"));
    sym->name_line = sym->line;
    sym->name_column = sym->column;
    g_ptr_array_add(all, sym);
  }
  g_ptr_array_sort(all, symbols_by_place);
  for (guint i = 0; i < all->len; i++) {
    Sym *sym = all->pdata[i];
    while (open->len > 0 && !symbols_holds(open->pdata[open->len - 1], sym))
      g_ptr_array_remove_index(open, open->len - 1);
    g_ptr_array_add(open->len > 0 ? ((Sym *)open->pdata[open->len - 1])->children : roots, sym);
    g_ptr_array_add(open, sym);
  }
  g_ptr_array_unref(open);
  g_ptr_array_unref(all);
  return roots;
}

static void roots_free_thread(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data,
                              GCancellable *cancel G_GNUC_UNUSED)
{
  g_ptr_array_unref(data);
  g_task_return_boolean(task, TRUE);
}

static void roots_free(GPtrArray *roots)
{
  if (!roots)
    return;
  if (roots->len >= SYMBOLS_IN_THREAD) {
    GTask *task = g_task_new(NULL, NULL, NULL, NULL);
    g_task_set_task_data(task, roots, NULL);
    g_task_run_in_thread(task, roots_free_thread);
    g_object_unref(task);
  } else {
    g_ptr_array_unref(roots);
  }
}

typedef struct {
  SymbolsAsking *asking;
  JsonNode *result; /* ref'd; unref'd in the worker thread */
  RawText *raw;     /* the text the answer is about; freed in the worker thread */
  GPtrArray *roots; /* built in the worker thread */
} SymbolsJob;

static void symbols_build_thread(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data,
                                 GCancellable *cancel G_GNUC_UNUSED)
{
  SymbolsJob *job = data;
  JsonArray *array = json_node_get_array(job->result);

  if (json_array_get_length(array) > 0 && json_at(json_array_get_element(array, 0), "location")) {
    job->roots = symbols_from_information_raw(job->raw, array);
  } else {
    job->roots = g_ptr_array_new_with_free_func((GDestroyNotify)sym_free);
    for (guint i = 0; i < json_array_get_length(array); i++)
      g_ptr_array_add(job->roots, symbols_from_document_raw(job->raw, json_array_get_element(array, i)));
  }
  g_clear_pointer(&job->result, json_node_unref);
  g_clear_pointer(&job->raw, raw_text_free);
  g_task_return_boolean(task, TRUE);
}

static void symbols_on_built(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer data G_GNUC_UNUSED)
{
  SymbolsJob *job = g_task_get_task_data(G_TASK(res));
  SymbolsAsking *a = job->asking;

  if (!g_cancellable_is_cancelled(a->cancel) && a->changes == a->symbols->tab->view->changes) {
    Symbols *s = a->symbols;
    g_clear_object(&s->asking);
    roots_free(s->roots);
    s->roots = job->roots;
    job->roots = NULL;
    breadcrumbs_update(s->tab);
    outline_symbols_changed(s->tab);
  }
  roots_free(job->roots);
  g_object_unref(a->cancel);
  g_free(a);
  g_free(job);
}

static void symbols_on_answer(JsonNode *result, gpointer data)
{
  SymbolsAsking *a = data;
  Symbols *s = a->symbols;
  JsonArray *array = result && JSON_NODE_HOLDS_ARRAY(result) ? json_node_get_array(result) : NULL;

  if (g_cancellable_is_cancelled(a->cancel) || a->changes != s->tab->view->changes || !array) {
    g_object_unref(a->cancel);
    g_free(a);
    return;
  }
  if (json_array_get_length(array) >= SYMBOLS_IN_THREAD) {
    SymbolsJob *job = g_new0(SymbolsJob, 1);
    GTask *task = g_task_new(NULL, NULL, symbols_on_built, NULL);
    job->asking = a;
    job->result = json_node_ref(result);
    job->raw = raw_text_new(s->buffer, a->utf16);
    g_task_set_task_data(task, job, NULL);
    g_task_run_in_thread(task, symbols_build_thread);
    g_object_unref(task);
    return;
  }
  g_clear_object(&s->asking);
  roots_free(s->roots);
  Where w = { s->tab, a->utf16, -1, FALSE, 0 };
  if (json_array_get_length(array) > 0 && json_at(json_array_get_element(array, 0), "location")) {
    s->roots = symbols_from_information(&w, array);
  } else {
    s->roots = g_ptr_array_new_with_free_func((GDestroyNotify)sym_free);
    for (guint i = 0; i < json_array_get_length(array); i++)
      g_ptr_array_add(s->roots, symbols_from_document(&w, json_array_get_element(array, i)));
  }
  breadcrumbs_update(s->tab);
  outline_symbols_changed(s->tab);
  g_object_unref(a->cancel);
  g_free(a);
}

static gboolean symbols_ask(gpointer data)
{
  Symbols *s = data;
  SymbolsAsking *a;
  char *document, *params;

  s->update_id = 0;
  if (!lsp_has(s->tab) || !lsp_capability(s->tab, "documentSymbolProvider"))
    return G_SOURCE_REMOVE;
  g_cancellable_cancel(s->asking);
  g_clear_object(&s->asking);
  s->asking = g_cancellable_new();
  a = g_new0(SymbolsAsking, 1);
  a->symbols = s;
  a->cancel = g_object_ref(s->asking);
  a->changes = s->tab->view->changes;
  a->utf16 = lsp_utf16(s->tab);
  document = lsp_document_params(s->tab);
  params = g_strdup_printf("{%s}", document);
  lsp_request(s->tab, "textDocument/documentSymbol", params, s->asking, symbols_on_answer, a);
  g_free(params);
  g_free(document);
  return G_SOURCE_REMOVE;
}

void symbols_update(Tab *tab)
{
  Symbols *s = symbols_of(tab);

  if (!s)
    return;
  g_clear_handle_id(&s->update_id, g_source_remove);
  s->update_id = g_timeout_add(SYMBOLS_MS, symbols_ask, s);
}

GPtrArray *symbols_roots(Tab *tab)
{
  Symbols *s = symbols_of(tab);

  return s ? s->roots : NULL;
}

GPtrArray *symbols_at(Tab *tab, const GtkTextIter *iter)
{
  GPtrArray *chain = g_ptr_array_new(), *level = symbols_roots(tab);
  Sym here = { .line = gtk_text_iter_get_line(iter), .column = gtk_text_iter_get_line_offset(iter) };

  here.end_line = here.line;
  here.end_column = here.column;
  while (level) {
    Sym *inside = NULL;
    for (guint i = 0; i < level->len && !inside; i++)
      if (symbols_holds(level->pdata[i], &here))
        inside = level->pdata[i];
    if (!inside)
      break;
    g_ptr_array_add(chain, inside);
    level = inside->children;
  }
  return chain;
}

const char *symbols_kind_mark(int kind)
{
  switch (kind) {
    case 2:
    case 3:
    case 4: return "{}"; /* module, namespace, package */
    case 5: return "C";  /* class */
    case 6:
    case 9:
    case 12: return "ƒ"; /* method, constructor, function */
    case 7:
    case 8: return "·";  /* property, field */
    case 10: return "E"; /* enum */
    case 11: return "I"; /* interface */
    case 13:
    case 14: return "v"; /* variable, constant */
    case 22: return "e"; /* enum member */
    case 23: return "S"; /* struct */
    case 26: return "T"; /* type parameter */
    default: return "•";
  }
}

/* The cursor moved: the breadcrumbs, the outline and the hierarchy follow once it rests. */
static gboolean symbols_cursor_rested(gpointer data)
{
  Symbols *s = data;

  s->cursor_id = 0;
  breadcrumbs_update(s->tab);
  outline_cursor_moved(s->tab);
  hierarchy_cursor_moved(s->tab);
  return G_SOURCE_REMOVE;
}

static void on_symbols_mark_set(GtkTextBuffer *buffer, const GtkTextIter *where G_GNUC_UNUSED, GtkTextMark *mark,
                                Symbols *s)
{
  if (mark != gtk_text_buffer_get_insert(buffer))
    return;
  g_clear_handle_id(&s->cursor_id, g_source_remove);
  s->cursor_id = g_timeout_add(CURSOR_MS, symbols_cursor_rested, s);
}

void symbols_attach(Tab *tab)
{
  Symbols *s = g_new0(Symbols, 1);

  s->tab = tab;
  s->buffer = GTK_TEXT_BUFFER(tab->buffer);
  g_signal_connect(s->buffer, "mark-set", G_CALLBACK(on_symbols_mark_set), s);
  tab->view->symbols = s;
}

void symbols_free(Symbols *s)
{
  if (!s)
    return;
  g_cancellable_cancel(s->asking);
  g_clear_object(&s->asking);
  g_clear_handle_id(&s->update_id, g_source_remove);
  g_clear_handle_id(&s->cursor_id, g_source_remove);
  g_signal_handlers_disconnect_by_data(s->buffer, s);
  roots_free(s->roots);
  g_free(s);
}
