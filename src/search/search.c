/*
 * The Search panel, a tab next to the file manager and Source Control (Ctrl+Shift+F):
 * the text to find with Match Case, Match Whole Word and Use Regular Expression, files to
 * include and exclude under "⋯", and the results grouped by file. Clicking a file's heading folds
 * its lines; clicking a line opens the file there. "⇄" shows the replacement: each result then shows
 * the match struck out and what replaces it, and Replace All (after asking) replaces every match in
 * the project: in an open file's editor (unsaved, undoable), else in the file on disk.
 * ripgrep does the work (it skips what .gitignore ignores and binary files); grep stands in when
 * it is missing. Its output is read line by line as it comes, and searchmatch.c finds the matches
 * in each line to mark them.
 */
#include "search/search.h"

#include "application/i18n.h"
#include "editor/editor.h"
#include "editor/tabs.h"
#include "files/files.h"
#include "popups/contextmenu.h"
#include "search/searchmatch.h"
#include "window/palette.h"
#include "window/statusbar.h"
#include "window/window.h"

#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <string.h>

#define MAX_HITS 2000   /* results shown; the search stops there */
#define DEBOUNCE_MS 300 /* typing pauses this long before a search starts */
#define FLUSH_MS 32     /* batch incoming hits into one list splice per ~2 frames */

typedef struct {
  GSubprocess *proc;
  GDataInputStream *out;
  GCancellable *cancel;
  GRegex *regex;
  char *root; /* the folder searched: result paths are relative to it */
} Run;

typedef struct SearchGroup SearchGroup;

struct _TcodeSearchRow {
  GObject parent;
  gboolean heading;
  SearchGroup *group; /* heading rows: borrowed while in search.groups */
  char *path;         /* full path on disk */
  char *relative;     /* heading rows: relative path */
  char *text;         /* hit rows: raw line text (markup built lazily on bind) */
  char *tip;          /* hit rows: stripped line text for tooltip and Copy Line */
  int line, column, start, end;
  GtkWidget *bound; /* the row widget showing it, NULL when none: a splice that puts the same row back
                       keeps its widget without binding it again, so changes are drawn through this */
};

#define TCODE_TYPE_SEARCH_ROW (tcode_search_row_get_type())
G_DECLARE_FINAL_TYPE(TcodeSearchRow, tcode_search_row, TCODE, SEARCH_ROW, GObject)
G_DEFINE_FINAL_TYPE(TcodeSearchRow, tcode_search_row, G_TYPE_OBJECT)

static void tcode_search_row_finalize(GObject *object)
{
  TcodeSearchRow *self = TCODE_SEARCH_ROW(object);

  g_free(self->path);
  g_free(self->relative);
  g_free(self->text);
  g_free(self->tip);
  G_OBJECT_CLASS(tcode_search_row_parent_class)->finalize(object);
}

static void tcode_search_row_class_init(TcodeSearchRowClass *klass)
{
  G_OBJECT_CLASS(klass)->finalize = tcode_search_row_finalize;
}

static void tcode_search_row_init(TcodeSearchRow *self G_GNUC_UNUSED)
{
}

struct SearchGroup {
  TcodeSearchRow *heading; /* owned ref */
  GPtrArray *hits;         /* TcodeSearchRow *, owned refs */
  gboolean folded;
};

static void search_group_free(SearchGroup *g)
{
  g_clear_object(&g->heading);
  g_ptr_array_unref(g->hits);
  g_free(g);
}

static struct {
  App *app;
  GtkEntry *entry, *include, *exclude, *replacement;
  GtkToggleButton *match_case, *whole_word, *regex, *details, *replacing;
  GtkWidget *details_box, *replace_box;
  GRegex *shown;                /* what the results were found with, for the replacement's preview */
  GCancellable *replace_cancel; /* Replace All listing the files */
  GtkLabel *summary;
  GtkListView *list;
  GListStore *model; /* TcodeSearchRow (visible headings + unfolded hits) */
  GPtrArray *groups; /* SearchGroup *, sorted by relative path */
  SearchGroup *last; /* group of the file currently arriving */
  guint debounce_id;
  guint flush_id;
  Run *run; /* the search running, NULL when none */
  int hits, files;
  gboolean truncated; /* stopped at MAX_HITS */
} search;

static const char *const css =
    ".tcode-search { background: var(--tc-panel); }"
    ".tcode-search .field { background: var(--tc-input); border: 1px solid var(--tc-border-strong); border-radius: 6px; margin: 8px 8px 0; }"
    ".tcode-search .field:focus-within { border-color: var(--tc-accent); }"
    ".tcode-search .field entry { background: none; border: none; box-shadow: none; outline: none; color: var(--tc-fg);"
    "  min-height: 24px; padding: 0 6px; }"
    ".tcode-search .field button.option { min-height: 0; min-width: 0; padding: 0 4px; margin: 3px 2px;"
    "  border-radius: 4px; border: 1px solid transparent; background: none; box-shadow: none; color: var(--tc-fg);"
    "  font-family: 'Cascadia Code', monospace; font-size: 0.85em; }"
    ".tcode-search .field button.option:hover { background: color-mix(in srgb, var(--tc-fg) 25%, transparent); }"
    ".tcode-search .field button.option:checked { background: color-mix(in srgb, var(--tc-accent) 51%, transparent); border-color: var(--tc-accent);"
    "  color: var(--tc-fg-strong); }"
    ".tcode-search .label { color: var(--tc-fg-dim); font-size: 0.85em; margin: 8px 8px 0; }"
    ".tcode-search button.details { min-height: 0; min-width: 0; padding: 0 6px; margin: 4px 8px 0;"
    "  background: none; box-shadow: none; color: var(--tc-fg); }"
    ".tcode-search button.details:checked { color: var(--tc-fg-strong); background: color-mix(in srgb, var(--tc-fg) 8%, transparent); }"
    ".tcode-search .summary { color: var(--tc-fg-dim); font-size: 0.85em; margin: 8px 8px 4px; }"
    ".tcode-search .summary.error { color: var(--tc-error); }"
    ".tcode-search button.tool { min-height: 0; min-width: 0; padding: 0 5px; margin-top: 4px; }"
    ".tcode-search listview { background: transparent; }"
    ".tcode-search listview > row { padding: 0 8px; margin: 0 4px; min-height: 22px; border-radius: 4px; color: var(--tc-fg); }"
    ".tcode-search .hit-row { padding-left: 24px; }"
    ".tcode-search row:hover { background: var(--tc-hover); }"
    ".tcode-search row:selected { background: var(--tc-selection); }"
    ".tcode-search row .dim { color: var(--tc-fg-faint); font-size: 0.85em; }"
    ".tcode-search row .chevron { color: var(--tc-fg); min-width: 14px; }"
    ".tcode-search row .removed { text-decoration: line-through; }"
    ".tcode-search button.replacing { min-height: 0; min-width: 0; padding: 0 6px; margin: 4px 0 0 8px;"
    "  background: none; box-shadow: none; color: var(--tc-fg); }"
    ".tcode-search button.replacing:checked { color: var(--tc-fg-strong); background: color-mix(in srgb, var(--tc-fg) 8%, transparent); }"
    ".tcode-search row .badge { background: var(--tc-border-strong); color: var(--tc-fg-strong); border-radius: 9px; padding: 0 6px;"
    "  font-size: 0.85em; }";

/* Searching ---------------------------------------------------------------------------------- */

static void run_free(Run *run)
{
  g_clear_object(&run->out);
  g_clear_object(&run->proc);
  g_clear_object(&run->cancel);
  g_clear_pointer(&run->regex, g_regex_unref);
  g_free(run->root);
  g_free(run);
#ifdef __GLIBC__
  malloc_trim(0); /* glibc keeps what a search freed (its results can be large): give it back */
#endif
}

/* Stops the search running; its pending read then ends with an error and frees it. */
static void stop_run(void)
{
  if (!search.run)
    return;
  g_cancellable_cancel(search.run->cancel);
  g_subprocess_force_exit(search.run->proc);
  search.run = NULL;
}

/* The line above the results ("12 results in 3 files"); errors in red. */
static void set_summary(const char *text, gboolean error)
{
  gtk_label_set_text(search.summary, text);
  if (error)
    gtk_widget_add_css_class(GTK_WIDGET(search.summary), "error");
  else
    gtk_widget_remove_css_class(GTK_WIDGET(search.summary), "error");
}

/* The parts of "12 occurrences in 3 files", to be put together by a translated sentence. */
static char *in_files(int files)
{
  return g_strdup_printf(i18n_plural("in %d file", "in %d files", (unsigned long)files), files);
}

static char *occurrences(int count)
{
  return g_strdup_printf(i18n_plural("%d occurrence", "%d occurrences", (unsigned long)count), count);
}

/* The summary for the results so far. */
static void update_summary(void)
{
  char *text;

  if (search.hits == 0) {
    set_summary(search.run ? _("Searching…") : _("No results found."), FALSE);
    return;
  }
  char *results = g_strdup_printf(i18n_plural("%d result", "%d results", (unsigned long)search.hits), search.hits);
  char *files = in_files(search.files);
  /* TRANSLATORS: "12 results" and "in 3 files"; %2$s %1$s puts them the other way round. */
  text = g_strdup_printf(search.truncated ? _("%s %s (search stopped there)") : C_("search results", "%s %s"), results,
                         files);
  set_summary(text, FALSE);
  g_free(text);
  g_free(results);
  g_free(files);
}

static void fill_row(GtkWidget *wrap, TcodeSearchRow *row);

/* Draws again the rows on screen: the headings (chevron, count), and the lines too when hits (their
 * preview changed). */
static void refresh_bound(gboolean hits)
{
  for (guint i = 0; search.groups && i < search.groups->len; i++) {
    SearchGroup *g = search.groups->pdata[i];
    if (g->heading->bound)
      fill_row(g->heading->bound, g->heading);
    for (guint j = 0; hits && !g->folded && j < g->hits->len; j++) {
      TcodeSearchRow *row = g->hits->pdata[j];
      if (row->bound)
        fill_row(row->bound, row);
    }
  }
}

/* Rebuilds the flat GtkListView model from search.groups in one splice. */
static void flush_results(void)
{
  GPtrArray *items;

  g_clear_handle_id(&search.flush_id, g_source_remove);
  if (!search.model || !search.groups)
    return;
  items = g_ptr_array_new();
  for (guint i = 0; i < search.groups->len; i++) {
    SearchGroup *g = search.groups->pdata[i];
    g_ptr_array_add(items, g->heading);
    if (!g->folded)
      for (guint j = 0; j < g->hits->len; j++)
        g_ptr_array_add(items, g->hits->pdata[j]);
  }
  g_list_store_splice(search.model, 0, g_list_model_get_n_items(G_LIST_MODEL(search.model)), items->pdata, items->len);
  g_ptr_array_unref(items);
  refresh_bound(FALSE);
  update_summary();
}

static gboolean on_flush_timer(gpointer data G_GNUC_UNUSED)
{
  search.flush_id = 0;
  flush_results();
  return G_SOURCE_REMOVE;
}

static void schedule_flush(void)
{
  if (!search.flush_id)
    search.flush_id = g_timeout_add(FLUSH_MS, on_flush_timer, NULL);
}

/* Empties the result list. */
static void clear_results(void)
{
  g_clear_handle_id(&search.flush_id, g_source_remove);
  if (search.model)
    g_list_store_remove_all(search.model);
  if (search.groups)
    g_ptr_array_set_size(search.groups, 0);
  search.hits = search.files = 0;
  search.truncated = FALSE;
  search.last = NULL;
}

/* What replaces the match at start..end of a line, or NULL when nothing is being replaced. */
static char *replaced_by(const char *text, int start, int end)
{
  GArray *edits;
  char *by = NULL;

  if (!search.replacing || !gtk_toggle_button_get_active(search.replacing) || !search.shown || start == end)
    return NULL;
  edits = search_edits(search.shown, text, gtk_editable_get_text(GTK_EDITABLE(search.replacement)),
                       gtk_toggle_button_get_active(search.regex), NULL);
  for (guint i = 0; edits && i < edits->len && !by; i++)
    if (g_array_index(edits, SearchEdit, i).start == start)
      by = g_strdup(g_array_index(edits, SearchEdit, i).text);
  search_edits_free(edits);
  return by ? by : g_strdup("");
}

/* A result's line: the match marked, or, while replacing, struck out with the replacement after it. */
static char *hit_markup(const char *text, int start, int end, const char *before, const char *match, const char *after)
{
  char *by = replaced_by(text, start, end), *markup;

  if (by)
    markup =
        g_markup_printf_escaped("%s<span background=\"%s\" bgalpha=\"40%%\" strikethrough=\"true\">%s</span>"
                                "<span background=\"%s\" bgalpha=\"40%%\">%s</span>%s",
                                before, palette_hex(PAL_GIT_DELETED), match, palette_hex(PAL_GIT_ADDED), by, after);
  else
    markup = g_markup_printf_escaped("%s<span background=\"%s\" bgalpha=\"40%%\">%s</span>%s", before,
                                     palette_hex(PAL_MATCH), match, after);
  g_free(by);
  return markup;
}

/* Builds the Pango markup for one hit row (called lazily only for visible rows). */
static char *format_hit_markup(const TcodeSearchRow *row)
{
  char *before, *match, *after, *markup;

  before = search_snippet(row->text, row->start, row->end, &match, &after);
  if (row->start == row->end)
    g_strchug(after);
  markup = hit_markup(row->text, row->start, row->end, before, match, after);
  g_free(before);
  g_free(match);
  g_free(after);
  return markup;
}

/* The replacement or its being shown changed: the rows on screen show the new preview (the others get
 * it when they are bound). */
static void show_preview(void)
{
  refresh_bound(TRUE);
}

/* Where a new file's group goes: sorted by relative path (ripgrep gives them in order, so the walk
 * from the end stops at once; grep gives them in folder order). */
static SearchGroup *find_or_insert_group(const char *root, const char *relative)
{
  if (search.last && strcmp(search.last->heading->relative, relative) == 0)
    return search.last;
  guint pos = search.groups->len;
  while (pos > 0) {
    SearchGroup *g = search.groups->pdata[pos - 1];
    int cmp = strcmp(g->heading->relative, relative);
    if (cmp == 0) {
      search.last = g;
      return g;
    }
    if (cmp < 0)
      break;
    pos--;
  }
  SearchGroup *g = g_new0(SearchGroup, 1);
  TcodeSearchRow *h = g_object_new(TCODE_TYPE_SEARCH_ROW, NULL);
  h->heading = TRUE;
  h->group = g;
  h->path = g_build_filename(root, relative, NULL);
  h->relative = g_strdup(relative);
  g->heading = h;
  g->hits = g_ptr_array_new_with_free_func(g_object_unref);
  g_ptr_array_insert(search.groups, (int)pos, g);
  search.files++;
  search.last = g;
  return g;
}

/* A result: stored in its file's group and batched into the GtkListView. */
static void add_hit(const SearchHit *hit, gpointer data)
{
  Run *run = data;
  SearchGroup *g;
  TcodeSearchRow *row;

  if (search.hits >= MAX_HITS) {
    search.truncated = TRUE;
    return;
  }
  g = find_or_insert_group(run->root, hit->path);
  row = g_object_new(TCODE_TYPE_SEARCH_ROW, NULL);
  row->path = g_build_filename(run->root, hit->path, NULL);
  row->text = g_strdup(hit->text);
  row->tip = g_strstrip(g_strdelimit(g_strdup(hit->text), "\t", ' '));
  row->line = hit->line;
  row->column = hit->column;
  row->start = hit->start;
  row->end = hit->end;
  g_ptr_array_add(g->hits, row);
  search.hits++;
  schedule_flush();
}

/* The search program exited: flush any buffered hits and show the final summary. */
static void on_exit(GObject *source, GAsyncResult *result, gpointer data)
{
  Run *run = data;
  gboolean ok = g_subprocess_wait_finish(G_SUBPROCESS(source), result, NULL);

  if (run == search.run) {
    search.run = NULL;
    flush_results();
    /* 0: found, 1: nothing found, 2: an error (a regular expression ripgrep cannot read). */
    if (ok && search.hits == 0 && g_subprocess_get_if_exited(G_SUBPROCESS(source)) &&
        g_subprocess_get_exit_status(G_SUBPROCESS(source)) > 1) {
      g_warning("search failed (exit %d)", g_subprocess_get_exit_status(G_SUBPROCESS(source)));
      set_summary(_("The search failed (is the regular expression valid?)"), TRUE);
    } else
      update_summary();
  }
  run_free(run);
}

/* A line of the search program's output: one result, then the next line is read. */
static void on_line(GObject *source, GAsyncResult *result, gpointer data)
{
  Run *run = data;
  gsize len;
  GError *error = NULL;
  char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), result, &len, &error);

  if (run != search.run) { /* stopped: a newer search runs, or none */
    g_clear_error(&error);
    g_free(line);
    run_free(run);
    return;
  }
  if (!line) { /* the end, or the pipe failed: the exit status tells */
    if (error && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
      g_debug("search read ended: %s", error->message);
    g_clear_error(&error);
    g_subprocess_wait_async(run->proc, run->cancel, on_exit, run);
    return;
  }
  search_parse_line(line, len, run->regex, add_hit, run);
  g_free(line);
  if (search.truncated) {
    stop_run();
    flush_results();
    run_free(run);
    return;
  }
  g_data_input_stream_read_line_async(run->out, G_PRIORITY_DEFAULT, run->cancel, on_line, run);
}

/* The query as the panel holds it. */
static SearchQuery panel_query(void)
{
  return (SearchQuery){
    .text = gtk_editable_get_text(GTK_EDITABLE(search.entry)),
    .match_case = gtk_toggle_button_get_active(search.match_case),
    .whole_word = gtk_toggle_button_get_active(search.whole_word),
    .regex = gtk_toggle_button_get_active(search.regex),
    .include = gtk_editable_get_text(GTK_EDITABLE(search.include)),
    .exclude = gtk_editable_get_text(GTK_EDITABLE(search.exclude)),
  };
}

/* Starts a search for what the panel holds now, stopping the one that runs. */
static void start_search(void)
{
  App *t = search.app;
  SearchQuery q = panel_query();
  char *rg = g_find_program_in_path("rg");
  GSubprocessLauncher *launcher;
  GError *error = NULL;
  GRegex *regex;
  char **argv;
  Run *run;

  g_clear_handle_id(&search.debounce_id, g_source_remove);
  stop_run();
  clear_results();
  if (!*q.text) {
    set_summary("", FALSE);
    g_free(rg);
    return;
  }
  regex = search_regex(&q, &error);
  if (!regex) {
    set_summary(_("Invalid regular expression"), TRUE);
    g_error_free(error);
    g_free(rg);
    return;
  }
  g_clear_pointer(&search.shown, g_regex_unref);
  search.shown = g_regex_ref(regex);
  argv = search_argv(&q, rg != NULL);
  launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  g_subprocess_launcher_set_cwd(launcher, t->project.root);
  run = g_new0(Run, 1);
  run->regex = regex;
  run->root = g_strdup(t->project.root);
  run->proc = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv, &error);
  g_object_unref(launcher);
  g_strfreev(argv);
  g_free(rg);
  if (!run->proc) {
    g_warning("cannot run search: %s", error->message);
    set_summary(error->message, TRUE);
    g_error_free(error);
    run_free(run);
    return;
  }
  run->out = g_data_input_stream_new(g_subprocess_get_stdout_pipe(run->proc));
  run->cancel = g_cancellable_new();
  search.run = run;
  update_summary();
  g_data_input_stream_read_line_async(run->out, G_PRIORITY_DEFAULT, run->cancel, on_line, run);
}

/* schedule_search()'s timeout. */
static gboolean on_debounced(gpointer data G_GNUC_UNUSED)
{
  search.debounce_id = 0;
  start_search();
  return G_SOURCE_REMOVE;
}

/* Typing: search once it pauses. */
static void schedule_search(void)
{
  g_clear_handle_id(&search.debounce_id, g_source_remove);
  search.debounce_id = g_timeout_add(DEBOUNCE_MS, on_debounced, NULL);
}

/* Replacing --------------------------------------------------------------------------------- */

/* Replaces in an open file's editor, as one undo step (left unsaved, like any edit); the count. */
static int replace_in_editor(Tab *tab, GRegex *regex, const char *replacement, gboolean is_regex)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter start, end;
  char *text;
  GArray *edits;
  int count;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
  edits = search_edits(regex, text, replacement, is_regex, NULL);
  count = edits ? (int)edits->len : 0;
  if (count > 0 && gtk_text_view_get_editable(GTK_TEXT_VIEW(tab->source))) {
    /* The character offsets of every edit in one walk over the text (the edits are in order): from
     * the start of the text for each one took M times its length. */
    glong *offsets = g_new(glong, 2 * edits->len), chars = 0;
    int at = 0;
    for (guint i = 0; i < edits->len; i++) {
      SearchEdit *edit = &g_array_index(edits, SearchEdit, i);
      chars += g_utf8_strlen(text + at, (gssize)(edit->start - at));
      offsets[2 * i] = chars;
      chars += g_utf8_strlen(text + edit->start, (gssize)(edit->end - edit->start));
      offsets[2 * i + 1] = chars;
      at = edit->end;
    }
    gtk_text_buffer_begin_user_action(buffer);
    for (guint i = edits->len; i-- > 0;) { /* from the end: the earlier offsets stay right */
      SearchEdit *edit = &g_array_index(edits, SearchEdit, i);
      gtk_text_buffer_get_iter_at_offset(buffer, &start, (int)offsets[2 * i]);
      gtk_text_buffer_get_iter_at_offset(buffer, &end, (int)offsets[2 * i + 1]);
      gtk_text_buffer_delete(buffer, &start, &end);
      gtk_text_buffer_insert(buffer, &start, edit->text, -1);
    }
    gtk_text_buffer_end_user_action(buffer);
    g_free(offsets);
  } else {
    count = 0;
  }
  search_edits_free(edits);
  g_free(text);
  return count;
}

/* Replaces in a file on disk (its permissions kept); the count. Files that are not UTF-8 are left. */
static int replace_in_file(const char *path, GRegex *regex, const char *replacement, gboolean is_regex)
{
  char *text = NULL, *changed;
  gsize length;
  GArray *edits;
  int count = 0;

  if (!g_file_get_contents(path, &text, &length, NULL) || !g_utf8_validate(text, (gssize)length, NULL) ||
      strlen(text) != length) {
    g_free(text);
    return 0;
  }
  edits = search_edits(regex, text, replacement, is_regex, NULL);
  if (edits && edits->len > 0) {
    GFile *file = g_file_new_for_path(path);
    changed = search_apply_edits(text, edits);
    if (g_file_replace_contents(file, changed, strlen(changed), NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL, NULL))
      count = (int)edits->len;
    g_object_unref(file);
    g_free(changed);
  }
  search_edits_free(edits);
  g_free(text);
  return count;
}

/* The files with a match came: each is replaced in, the results are searched again. data: the
 * project's folder they were listed in (to free). */
static void on_files_listed(GObject *source, GAsyncResult *result, gpointer data)
{
  g_autofree char *root = data;
  GBytes *out = NULL;
  GError *error = NULL;

  if (!g_subprocess_communicate_finish(G_SUBPROCESS(source), result, &out, NULL, &error)) {
    if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      g_warning("search failed: %s", error->message);
      set_summary(error->message, TRUE);
    }
    g_clear_error(&error);
    return;
  }
  if (g_strcmp0(root, search.app->project.root) != 0) { /* another project now: its files are not these */
    if (out)
      g_bytes_unref(out);
    return;
  }
  SearchQuery q = panel_query();
  const char *replacement = gtk_editable_get_text(GTK_EDITABLE(search.replacement));
  GRegex *regex = search_regex(&q, NULL);
  gsize size = 0;
  const char *paths = out ? g_bytes_get_data(out, &size) : NULL;
  int replaced = 0, files = 0;

  for (gsize at = 0; regex && paths && at < size;) {
    const char *path = paths + at, *nul = memchr(path, '\0', size - at);
    gsize len = nul ? (gsize)(nul - path) : size - at;
    char *relative = g_strndup(path, len), *full;
    g_strstrip(relative);
    full = g_build_filename(root, g_str_has_prefix(relative, "./") ? relative + 2 : relative, NULL);
    Tab *tab = *relative ? find_tab(search.app, TAB_EDITOR, full) : NULL;
    int count = !*relative ? 0
                : tab      ? replace_in_editor(tab, regex, replacement, q.regex)
                           : replace_in_file(full, regex, replacement, q.regex);
    replaced += count;
    files += count > 0;
    g_free(full);
    g_free(relative);
    at += len + 1;
  }
  if (regex)
    g_regex_unref(regex);
  if (out)
    g_bytes_unref(out);
  char *what = occurrences(replaced), *where = in_files(files);
  /* TRANSLATORS: "2 occurrences" and "in 1 file". */
  char *said = g_strdup_printf(_("Replaced %s %s"), what, where);
  status_say(search.app, said);
  g_free(what);
  g_free(where);
  g_free(said);
  start_search(); /* what is left */
}

void search_replace_run(void)
{
  SearchQuery q = panel_query();
  char *rg = g_find_program_in_path("rg");
  char **argv;
  GSubprocessLauncher *launcher;
  GSubprocess *proc;
  GError *error = NULL;

  if (!*q.text || !search.app || !search.app->project.root) {
    g_free(rg);
    return;
  }
  argv = search_files_argv(&q, rg != NULL);
  launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  g_subprocess_launcher_set_cwd(launcher, search.app->project.root);
  proc = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv, &error);
  g_object_unref(launcher);
  g_strfreev(argv);
  g_free(rg);
  if (!proc) {
    g_warning("cannot run search: %s", error->message);
    set_summary(error->message, TRUE);
    g_error_free(error);
    return;
  }
  g_cancellable_cancel(search.replace_cancel);
  g_clear_object(&search.replace_cancel);
  search.replace_cancel = g_cancellable_new();
  set_summary(_("Replacing…"), FALSE);
  g_subprocess_communicate_async(proc, NULL, search.replace_cancel, on_files_listed,
                                 g_strdup(search.app->project.root));
  g_object_unref(proc);
}

static void on_replace_answer(GObject *dialog, GAsyncResult *result, gpointer data G_GNUC_UNUSED)
{
  if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(dialog), result, NULL) == 1)
    search_replace_run();
}

/* Replace All: asks first, with what the results counted. */
static void replace_all(void)
{
  const char *const buttons[] = { _("Cancel"), _("Replace"), NULL };
  const char *replacement = gtk_editable_get_text(GTK_EDITABLE(search.replacement));
  GtkAlertDialog *dialog;
  char *question;

  if (!*gtk_editable_get_text(GTK_EDITABLE(search.entry)) || search.hits == 0)
    return;
  char *what = occurrences(search.hits), *where = in_files(search.files);
  /* TRANSLATORS: "2 occurrences", "in 1 file" and the new text. */
  question = g_strdup_printf(search.truncated ? _("Replace at least %s %s with “%s”?") : _("Replace %s %s with “%s”?"),
                             what, where, replacement);
  g_free(what);
  g_free(where);
  dialog = gtk_alert_dialog_new("%s", question);
  gtk_alert_dialog_set_detail(dialog, _("Open files are changed in their editors (unsaved, undoable); the others are "
                                        "written on disk."));
  gtk_alert_dialog_set_buttons(dialog, buttons);
  gtk_alert_dialog_set_cancel_button(dialog, 0);
  gtk_alert_dialog_set_default_button(dialog, 1);
  gtk_alert_dialog_choose(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(search.list))), NULL, on_replace_answer,
                          NULL);
  g_object_unref(dialog);
  g_free(question);
}

/* ⇄ shows or hides the replacement (and the results' preview). */
static void on_replacing(GtkToggleButton *button, gpointer data G_GNUC_UNUSED)
{
  gtk_widget_set_visible(search.replace_box, gtk_toggle_button_get_active(button));
  show_preview();
  if (gtk_toggle_button_get_active(button))
    gtk_widget_grab_focus(GTK_WIDGET(search.replacement));
}

/* The panel ---------------------------------------------------------------------------------- */

static TcodeSearchRow *row_of_widget(GtkWidget *w)
{
  for (; w; w = gtk_widget_get_parent(w)) {
    TcodeSearchRow *row = g_object_get_data(G_OBJECT(w), "search-row");
    if (row)
      return row;
  }
  return NULL;
}

static void on_row_activated(GtkListView *list G_GNUC_UNUSED, guint position, gpointer data G_GNUC_UNUSED)
{
  TcodeSearchRow *row = search.model ? g_list_model_get_item(G_LIST_MODEL(search.model), position) : NULL;

  if (!row)
    return;
  if (row->heading) {
    row->group->folded = !row->group->folded;
    flush_results();
  } else {
    open_file_at(search.app, row->path, row->line, row->column);
  }
  g_object_unref(row);
}

/* A result's or a file's right-click menu: what it points at, copied (the list may be made again
 * before an item runs). */
typedef struct {
  char *path, *relative, *text;
  int line, column; /* 0 for a file's heading */
} Hit;

static void hit_free(Hit *h)
{
  g_free(h->path);
  g_free(h->relative);
  g_free(h->text);
  g_free(h);
}

static void hit_open(gpointer data)
{
  Hit *h = data;

  if (h->line > 0)
    open_file_at(search.app, h->path, h->line, h->column);
  else
    open_file(search.app, h->path);
}

static void hit_open_side(gpointer data)
{
  Hit *h = data;

  open_to_side(search.app, h->path);
  if (h->line > 0)
    open_file_at(search.app, h->path, h->line, h->column);
}

/* clang-format off */
static void hit_copy_path(gpointer data) { copy_to_clipboard(((Hit *)data)->path); }
static void hit_copy_relative(gpointer data) { copy_to_clipboard(((Hit *)data)->relative); }
static void hit_copy_line(gpointer data) { copy_to_clipboard(((Hit *)data)->text); }
/* clang-format on */

static void hit_reveal(gpointer data)
{
  show_sidebar_page(search.app, "files");
  files_reveal(search.app, ((Hit *)data)->path);
}

static void on_results_menu(GtkWidget *list, double x, double y, gpointer data G_GNUC_UNUSED)
{
  const MenuItem file_items[] = {
    { _("Open File"), hit_open },
    { _("Open to the Side"), hit_open_side },
    { NULL, NULL },
    { _("Copy Path"), hit_copy_path },
    { _("Copy Relative Path"), hit_copy_relative },
    { _("Reveal in Files"), hit_reveal },
  };
  const MenuItem line_items[] = {
    { _("Open"), hit_open },           { _("Open to the Side"), hit_open_side }, { NULL, NULL },
    { _("Copy Line"), hit_copy_line }, { _("Copy Path"), hit_copy_path },
  };
  TcodeSearchRow *row = row_of_widget(gtk_widget_pick(list, x, y, GTK_PICK_DEFAULT));
  Hit *h;

  if (!row)
    return;
  h = g_new0(Hit, 1);
  if (!row->heading) {
    h->path = g_strdup(row->path);
    h->text = g_strdup(row->tip);
    h->line = row->line;
    h->column = row->column;
    context_menu(list, x, y, line_items, G_N_ELEMENTS(line_items), h, (GDestroyNotify)hit_free);
  } else {
    h->path = g_strdup(row->path);
    h->relative = g_strdup(row->relative);
    context_menu(list, x, y, file_items, G_N_ELEMENTS(file_items), h, (GDestroyNotify)hit_free);
  }
}

/* Folds every file; when all are folded already, unfolds them. */
static void fold_all(void)
{
  gboolean all = TRUE;

  if (!search.groups)
    return;
  for (guint i = 0; i < search.groups->len; i++)
    if (!((SearchGroup *)search.groups->pdata[i])->folded)
      all = FALSE;
  for (guint i = 0; i < search.groups->len; i++)
    ((SearchGroup *)search.groups->pdata[i])->folded = !all;
  flush_results();
}

/* The ✕ button: empties the search text and the results. */
static void clear_search(void)
{
  gtk_editable_set_text(GTK_EDITABLE(search.entry), ""); /* the change clears the results */
  start_search();
  gtk_widget_grab_focus(GTK_WIDGET(search.entry));
}

/* The ⋯ button shows or hides the include / exclude fields. */
static void on_details(GtkToggleButton *button, gpointer data G_GNUC_UNUSED)
{
  gtk_widget_set_visible(search.details_box, gtk_toggle_button_get_active(button));
}

/* Down from the text goes to the results. */
static gboolean on_entry_key(GtkEventControllerKey *controller G_GNUC_UNUSED, guint key, guint code G_GNUC_UNUSED,
                             GdkModifierType state G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  if (key != GDK_KEY_Down)
    return FALSE;
  return gtk_widget_child_focus(GTK_WIDGET(search.list), GTK_DIR_TAB_FORWARD);
}

/* An entry that searches as it changes (and at once on Enter). */
static GtkEntry *new_entry(const char *placeholder)
{
  GtkWidget *entry = gtk_entry_new();

  gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
  gtk_widget_set_hexpand(entry, TRUE);
  g_signal_connect_swapped(entry, "changed", G_CALLBACK(schedule_search), NULL);
  g_signal_connect_swapped(entry, "activate", G_CALLBACK(start_search), NULL);
  return GTK_ENTRY(entry);
}

/* A framed field: the entry, with option buttons on its right. */
static GtkWidget *field(GtkEntry *entry)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

  gtk_widget_add_css_class(box, "field");
  gtk_box_append(GTK_BOX(box), GTK_WIDGET(entry));
  return box;
}

/* An option button (Aa, ab, .*) on the right of a field; flipping it searches again. */
static GtkToggleButton *option(GtkWidget *field, const char *text, const char *tooltip)
{
  GtkWidget *button = gtk_toggle_button_new_with_label(text);

  gtk_widget_add_css_class(button, "option");
  gtk_widget_set_focusable(button, FALSE);
  gtk_widget_set_tooltip_text(button, tooltip);
  gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
  g_signal_connect_swapped(button, "toggled", G_CALLBACK(start_search), NULL);
  gtk_box_append(GTK_BOX(field), button);
  return GTK_TOGGLE_BUTTON(button);
}

/* A small dimmed label above a field. */
static GtkWidget *small_label(const char *text)
{
  GtkWidget *label = gtk_label_new(text);

  gtk_widget_add_css_class(label, "label");
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  return label;
}

/* A flat button next to the summary (refresh, fold all, clear). */
static GtkWidget *tool_button(const char *icon, const char *tooltip, GCallback clicked)
{
  GtkWidget *button = gtk_button_new_from_icon_name(icon);

  gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
  gtk_widget_set_focusable(button, FALSE);
  gtk_widget_set_tooltip_text(button, tooltip);
  gtk_widget_add_css_class(button, "tool");
  g_signal_connect_swapped(button, "clicked", clicked, NULL);
  return button;
}

typedef struct {
  GtkWidget *head_box, *chevron, *name, *folder, *badge;
  GtkWidget *hit_label;
} SearchRowWidgets;

static void setup_search_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item,
                             gpointer data G_GNUC_UNUSED)
{
  GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  SearchRowWidgets *w = g_new0(SearchRowWidgets, 1);

  w->head_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  w->chevron = gtk_label_new("▾");
  w->name = gtk_label_new(NULL);
  w->folder = gtk_label_new(NULL);
  w->badge = gtk_label_new(NULL);
  gtk_widget_add_css_class(w->chevron, "chevron");
  gtk_label_set_ellipsize(GTK_LABEL(w->folder), PANGO_ELLIPSIZE_START);
  gtk_widget_add_css_class(w->folder, "dim");
  gtk_widget_set_hexpand(w->folder, TRUE);
  gtk_label_set_xalign(GTK_LABEL(w->folder), 0);
  gtk_widget_add_css_class(w->badge, "badge");
  gtk_widget_set_valign(w->badge, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(w->head_box), w->chevron);
  gtk_box_append(GTK_BOX(w->head_box), w->name);
  gtk_box_append(GTK_BOX(w->head_box), w->folder);
  gtk_box_append(GTK_BOX(w->head_box), w->badge);
  gtk_box_append(GTK_BOX(wrap), w->head_box);

  w->hit_label = gtk_label_new(NULL);
  gtk_widget_add_css_class(w->hit_label, "hit-row");
  gtk_label_set_ellipsize(GTK_LABEL(w->hit_label), PANGO_ELLIPSIZE_END);
  gtk_label_set_xalign(GTK_LABEL(w->hit_label), 0);
  gtk_label_set_single_line_mode(GTK_LABEL(w->hit_label), TRUE);
  gtk_box_append(GTK_BOX(wrap), w->hit_label);

  g_object_set_data_full(G_OBJECT(wrap), "widgets", w, g_free);
  gtk_list_item_set_child(item, wrap);
}

/* Shows row in its widget (a recycled one, or the one it is bound to again). */
static void fill_row(GtkWidget *wrap, TcodeSearchRow *row)
{
  SearchRowWidgets *w = g_object_get_data(G_OBJECT(wrap), "widgets");

  gtk_widget_set_visible(w->head_box, row->heading);
  gtk_widget_set_visible(w->hit_label, !row->heading);
  if (row->heading) {
    char *name = g_path_get_basename(row->relative), *dir = g_path_get_dirname(row->relative);
    char count[16];
    g_snprintf(count, sizeof(count), "%u", row->group ? row->group->hits->len : 0);
    gtk_label_set_text(GTK_LABEL(w->chevron), row->group && row->group->folded ? "▸" : "▾");
    gtk_label_set_text(GTK_LABEL(w->name), name);
    gtk_label_set_text(GTK_LABEL(w->folder), strcmp(dir, ".") == 0 ? "" : dir);
    gtk_label_set_text(GTK_LABEL(w->badge), count);
    gtk_widget_set_tooltip_text(wrap, row->relative);
    g_free(dir);
    g_free(name);
    return;
  }
  char *markup = format_hit_markup(row);
  gtk_label_set_markup(GTK_LABEL(w->hit_label), markup);
  gtk_widget_set_tooltip_text(wrap, row->tip);
  g_free(markup);
}

static void bind_search_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item,
                            gpointer data G_GNUC_UNUSED)
{
  TcodeSearchRow *row = gtk_list_item_get_item(item);
  GtkWidget *wrap = gtk_list_item_get_child(item);

  g_object_set_data(G_OBJECT(wrap), "search-row", row);
  row->bound = wrap;
  fill_row(wrap, row);
}

static void unbind_search_row(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item,
                              gpointer data G_GNUC_UNUSED)
{
  TcodeSearchRow *row = gtk_list_item_get_item(item);
  GtkWidget *wrap = gtk_list_item_get_child(item);

  if (row && row->bound == wrap)
    row->bound = NULL;
  if (wrap)
    g_object_set_data(G_OBJECT(wrap), "search-row", NULL);
}

static void on_search_panel_destroyed(GtkWidget *panel G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  g_clear_handle_id(&search.debounce_id, g_source_remove);
  g_clear_handle_id(&search.flush_id, g_source_remove);
  stop_run();
  g_clear_object(&search.model);
  g_clear_pointer(&search.groups, g_ptr_array_unref);
  search.list = NULL;
  search.last = NULL;
}

gboolean search_busy(void)
{
  return search.debounce_id != 0 || search.run != NULL;
}

int search_count_rows(gboolean headings, gboolean visible_only)
{
  int n = 0;

  if (!search.groups)
    return 0;
  for (guint i = 0; i < search.groups->len; i++) {
    SearchGroup *g = search.groups->pdata[i];
    if (headings)
      n++;
    else if (!visible_only || !g->folded)
      n += (int)g->hits->len;
  }
  return n;
}

GtkWidget *search_panel(App *t)
{
  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *query, *details, *head, *scroll = gtk_scrolled_window_new();
  GtkEventController *keys = gtk_event_controller_key_new();

  palette_add_css(css);

  search.app = t;
  gtk_widget_add_css_class(panel, "tcode-search");

  search.entry = new_entry(C_("placeholder", "Search"));
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_entry_key), NULL);
  gtk_widget_add_controller(GTK_WIDGET(search.entry), keys);
  query = field(search.entry);
  search.match_case = option(query, "Aa", _("Match Case"));
  search.whole_word = option(query, "ab", _("Match Whole Word"));
  search.regex = option(query, ".*", _("Use Regular Expression"));
  gtk_box_append(GTK_BOX(panel), query);

  search.replace_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  search.replacement = GTK_ENTRY(gtk_entry_new());
  gtk_entry_set_placeholder_text(search.replacement, _("Replace"));
  gtk_widget_set_hexpand(GTK_WIDGET(search.replacement), TRUE);
  g_signal_connect_swapped(search.replacement, "changed", G_CALLBACK(show_preview), NULL);
  g_signal_connect_swapped(search.replacement, "activate", G_CALLBACK(replace_all), NULL);
  GtkWidget *replace_field = field(search.replacement), *all = gtk_button_new_with_label(C_("replace", "All"));
  gtk_widget_add_css_class(all, "option");
  gtk_widget_set_focusable(all, FALSE);
  gtk_widget_set_tooltip_text(all, _("Replace All"));
  gtk_widget_set_valign(all, GTK_ALIGN_CENTER);
  g_signal_connect_swapped(all, "clicked", G_CALLBACK(replace_all), NULL);
  gtk_box_append(GTK_BOX(replace_field), all);
  gtk_box_append(GTK_BOX(search.replace_box), replace_field);
  gtk_widget_set_visible(search.replace_box, FALSE);
  gtk_box_append(GTK_BOX(panel), search.replace_box);

  GtkWidget *toggles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  search.replacing = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("⇄"));
  gtk_widget_add_css_class(GTK_WIDGET(search.replacing), "replacing");
  gtk_widget_set_focusable(GTK_WIDGET(search.replacing), FALSE);
  gtk_widget_set_tooltip_text(GTK_WIDGET(search.replacing), _("Toggle Replace"));
  g_signal_connect(search.replacing, "toggled", G_CALLBACK(on_replacing), NULL);
  gtk_box_append(GTK_BOX(toggles), GTK_WIDGET(search.replacing));
  search.details = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("⋯"));
  gtk_widget_add_css_class(GTK_WIDGET(search.details), "details");
  gtk_widget_set_focusable(GTK_WIDGET(search.details), FALSE);
  gtk_widget_set_tooltip_text(GTK_WIDGET(search.details), _("Toggle Search Details"));
  gtk_widget_set_halign(GTK_WIDGET(search.details), GTK_ALIGN_END);
  gtk_widget_set_hexpand(GTK_WIDGET(search.details), TRUE);
  g_signal_connect(search.details, "toggled", G_CALLBACK(on_details), NULL);
  gtk_box_append(GTK_BOX(toggles), GTK_WIDGET(search.details));
  gtk_box_append(GTK_BOX(panel), toggles);

  search.details_box = details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  search.include = new_entry(_("e.g. *.c, src/**/include"));
  search.exclude = new_entry(_("e.g. build, *.o"));
  gtk_box_append(GTK_BOX(details), small_label(_("files to include")));
  gtk_box_append(GTK_BOX(details), field(search.include));
  gtk_box_append(GTK_BOX(details), small_label(_("files to exclude")));
  gtk_box_append(GTK_BOX(details), field(search.exclude));
  gtk_widget_set_visible(details, FALSE);
  gtk_box_append(GTK_BOX(panel), details);

  head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  search.summary = GTK_LABEL(gtk_label_new(NULL));
  gtk_widget_add_css_class(GTK_WIDGET(search.summary), "summary");
  gtk_label_set_xalign(search.summary, 0);
  gtk_label_set_wrap(search.summary, TRUE);
  gtk_widget_set_hexpand(GTK_WIDGET(search.summary), TRUE);
  gtk_box_append(GTK_BOX(head), GTK_WIDGET(search.summary));
  gtk_box_append(GTK_BOX(head), tool_button("tcode-refresh-symbolic", _("Refresh"), G_CALLBACK(start_search)));
  gtk_box_append(GTK_BOX(head),
                 tool_button("tcode-collapse-all-symbolic", _("Collapse / Expand All"), G_CALLBACK(fold_all)));
  gtk_box_append(GTK_BOX(head),
                 tool_button("tcode-close-symbolic", _("Clear Search Results"), G_CALLBACK(clear_search)));
  gtk_box_append(GTK_BOX(panel), head);

  GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
  GtkSingleSelection *selection;

  search.groups = g_ptr_array_new_with_free_func((GDestroyNotify)search_group_free);
  search.model = g_list_store_new(TCODE_TYPE_SEARCH_ROW);
  selection = gtk_single_selection_new(G_LIST_MODEL(g_object_ref(search.model)));
  gtk_single_selection_set_autoselect(selection, FALSE);
  gtk_single_selection_set_can_unselect(selection, TRUE);
  g_signal_connect(factory, "setup", G_CALLBACK(setup_search_row), NULL);
  g_signal_connect(factory, "bind", G_CALLBACK(bind_search_row), NULL);
  g_signal_connect(factory, "unbind", G_CALLBACK(unbind_search_row), NULL);
  search.list = GTK_LIST_VIEW(gtk_list_view_new(GTK_SELECTION_MODEL(selection), factory));
  gtk_list_view_set_single_click_activate(search.list, TRUE);
  g_signal_connect(search.list, "activate", G_CALLBACK(on_row_activated), NULL);
  context_menu_attach(GTK_WIDGET(search.list), on_results_menu, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(search.list));
  gtk_widget_set_vexpand(scroll, TRUE);
  gtk_box_append(GTK_BOX(panel), scroll);
  g_signal_connect(panel, "destroy", G_CALLBACK(on_search_panel_destroyed), NULL);
  return panel;
}

/* The keyboard goes to the search text, all of it selected to type over. */
void search_focus(void)
{
  gtk_widget_grab_focus(GTK_WIDGET(search.entry));
  gtk_editable_select_region(GTK_EDITABLE(search.entry), 0, -1);
}

/* Another project: the same search there. */
void search_reset(void)
{
  g_cancellable_cancel(search.replace_cancel); /* a Replace All listing the old project's files */
  if (search.entry)
    start_search();
}
