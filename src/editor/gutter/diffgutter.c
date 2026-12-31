/*
 * The diff gutter (see diffgutter.h): a GtkSourceGutterRenderer drawing each line's mark. The base
 * text comes from git show (HEAD or a commit) or from a file; the marks are worked out again
 * (git/linediff.c) a moment after the text or the base changes.
 */
#include "editor/gutter/diffgutter.h"

#include "editor/editor.h"
#include "editor/editorview.h"
#include "editor/gutter/folding.h"
#include "editor/tabs.h"
#include "git/compare.h"
#include "git/linediff.h"
#include "window/palette.h"

#include <string.h>

#define UPDATE_MS 300 /* after a change */
/* Characters: a text this big has its marks made once it rests (each change starts the wait again).
 * A smaller one has them at most UPDATE_MS after its first change, also while typing goes on. */
static int marks_big = 200000;
#define WIDTH 4       /* pixels */
#define CONTEXT 3     /* unchanged lines a comparison keeps around a change */
#define MIN_FOLDED 4  /* fewer unchanged lines than this stay shown */
#define RESIZE_MS 120 /* a comparison's gaps follow its width once it rests this long */

typedef enum { BASE_HEAD, BASE_FILE, BASE_NONE } BaseKind;

typedef struct Loading Loading;

struct DiffGutter {
  Tab *tab;
  GtkWidget *renderer;
  BaseKind kind;
  char *value;           /* the file */
  char *base;            /* its text; NULL: no marks (not in git, a new file) */
  GArray *marks;         /* guint8 LineMark per line, NULL before the first */
  Tab *partner;          /* the other tab in a side-by-side comparison, or NULL */
  gboolean is_old_side;  /* TRUE for the right-hand (older) tab in a comparison */
  GArray *gaps;          /* DiffGap per hunk gap when partner != NULL */
  GPtrArray *gap_tags;   /* GtkTextTag* for each of gaps, in the same order */
  GPtrArray *fold_tags;  /* GtkTextTag* for rows */
  GArray *hunks;         /* the comparison's DiffHunk list for texts (kept on the new side) */
  int wrap_width;        /* the width the gaps were made for with word wrap (0: no wrap) */
  int pending_width;     /* the width a relayout waits to rest at */
  GArray *changed;       /* guint8 per line: TRUE where the line differs from the other side */
  int fold_px;           /* the height of each of rows */
  gboolean show_all;     /* the comparison shows its unchanged lines (kept on the new side) */
  char *texts;           /* a checksum of both texts: the same again keeps gaps and colors */
  char *paired;          /* a checksum of the lines' heights the gaps were made from */
  guint relayout_id;     /* the gaps are made again (a view's width changed; on the new side) */
  gboolean jumped;       /* a comparison went to its first change once */
  gboolean base_pending; /* git show waits for the tab to be shown */
  guint update_id;
  Loading *loading; /* the git show in flight */
  /* A comparison hides its unchanged lines by showing excerpts: a read-only editor per side with
   * only the lines around the changes (editor_view_detached), in place of both sides. Hiding the
   * lines in the files' own views (invisible text) cost every frame a walk over all the hidden
   * lines between the top and bottom rows on the screen: scrolling stuttered. */
  Tab *excerpt[2];   /* the new side's: the excerpts of the new and old side while shown (references
                      * to their pages), or NULL */
  gboolean quiet;    /* the new side's: its own cursor moves (the first change) show no lines */
  DiffGutter *whole; /* an excerpt's: the gutter of the side it is an excerpt of */
  GArray *lines;     /* an excerpt's: per line (guint), its line in whole's text */
  GArray *given;     /* the new side excerpt's: its DiffHunk list, from the whole texts' */
  GArray *rows;      /* an excerpt's: Folded, a row standing for unchanged lines above a line */
};

/* count unchanged lines left out above line (of an excerpt); a row there stands for them. */
typedef struct {
  int line, count;
} Folded;

static void sync_pair_gaps(DiffGutter *g);
static DiffGutter *new_side(DiffGutter *g);
static void show_all_lines(DiffGutter *g);
static void leave_excerpts(DiffGutter *ng, gboolean keep_place);

/* A git show; dropped when gutter is NULL (the editor went, or another base was asked for). */
struct Loading {
  DiffGutter *gutter;
};

/* The renderer ----------------------------------------------------------------------------- */

struct _TcodeDiffRenderer {
  GtkSourceGutterRenderer parent;
  DiffGutter *gutter;
};

#define TCODE_TYPE_DIFF_RENDERER (tcode_diff_renderer_get_type())
G_DECLARE_FINAL_TYPE(TcodeDiffRenderer, tcode_diff_renderer, TCODE, DIFF_RENDERER, GtkSourceGutterRenderer)
G_DEFINE_FINAL_TYPE(TcodeDiffRenderer, tcode_diff_renderer, GTK_SOURCE_TYPE_GUTTER_RENDERER)

/* The gutter's added, modified and deleted colors. */

static void snapshot_line(GtkSourceGutterRenderer *renderer, GtkSnapshot *snapshot, GtkSourceGutterLines *lines,
                          guint line)
{
  DiffGutter *g = TCODE_DIFF_RENDERER(renderer)->gutter;
  double y, height;
  int width = gtk_widget_get_width(GTK_WIDGET(renderer));
  guint8 mark;

  if (!g || !g->marks || line >= g->marks->len || !(mark = g_array_index(g->marks, guint8, line)))
    return;
  gtk_source_gutter_lines_get_line_extent(lines, line, GTK_SOURCE_GUTTER_RENDERER_ALIGNMENT_MODE_FIRST, &y, &height);
  if (mark == LINE_DELETED_ABOVE) { /* a small triangle at the line's top */
    GskPathBuilder *builder = gsk_path_builder_new();
    GskPath *path;
    gsk_path_builder_move_to(builder, 0, y - 4);
    gsk_path_builder_line_to(builder, width, y);
    gsk_path_builder_line_to(builder, 0, y + 4);
    gsk_path_builder_close(builder);
    path = gsk_path_builder_free_to_path(builder);
    gtk_snapshot_append_fill(snapshot, path, GSK_FILL_RULE_WINDING, palette_rgba(PAL_DIFF_DELETED));
    gsk_path_unref(path);
  } else {
    const GdkRGBA *color = palette_rgba(mark != LINE_ADDED             ? PAL_DIFF_MODIFIED
                                        : g->partner && g->is_old_side ? PAL_DIFF_DELETED
                                                                       : PAL_DIFF_ADDED);
    gtk_snapshot_append_color(snapshot, color, &GRAPHENE_RECT_INIT(0, y, MIN(width, 3), height));
  }
}

static void tcode_diff_renderer_class_init(TcodeDiffRendererClass *klass)
{
  GTK_SOURCE_GUTTER_RENDERER_CLASS(klass)->snapshot_line = snapshot_line;
}

static void tcode_diff_renderer_init(TcodeDiffRenderer *self)
{
  gtk_widget_set_size_request(GTK_WIDGET(self), WIDTH, -1);
}

/* Marks ------------------------------------------------------------------------------------- */

static gboolean update_marks_now(gpointer data)
{
  DiffGutter *g = data;
  GtkTextIter start, end;
  char *text;

  g->update_id = 0;
  if (!g->whole) /* an excerpt's come from the whole side's */
    g_clear_pointer(&g->marks, g_array_unref);
  if (g->base && !g->whole) {
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(g->tab->buffer), &start, &end);
    text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(g->tab->buffer), &start, &end, TRUE);
    if (g->tab->view->crlf) { /* the buffer has "\n" for the file's "\r\n" (editorview.h): the base too */
      char *to = g->base;
      for (const char *from = g->base; *from; from++)
        if (!(from[0] == '\r' && from[1] == '\n'))
          *to++ = *from;
      *to = '\0';
    }
    g->marks = line_diff(g->base, text);
    g_free(text);
  }
  if (g->partner)
    sync_pair_gaps(g);
  gtk_widget_queue_draw(g->renderer);
  editor_view_show_problems(g->tab); /* the strip beside the minimap marks them too */
  return G_SOURCE_REMOVE;
}

/* A big text waits until it rests: copying and comparing all of it every 300 ms while typing went on
 * was what stopped typing in it longest. A smaller one is marked while typing goes on. */
static void update_marks_later(DiffGutter *g)
{
  if (g->update_id && gtk_text_buffer_get_char_count(GTK_TEXT_BUFFER(g->tab->buffer)) < marks_big)
    return;
  g_clear_handle_id(&g->update_id, g_source_remove);
  g->update_id = g_timeout_add(UPDATE_MS, update_marks_now, g);
}

static void on_text_changed(GtkTextBuffer *buffer G_GNUC_UNUSED, DiffGutter *g)
{
  if (!g->tab->view->loading)
    update_marks_later(g);
}

/* The base ----------------------------------------------------------------------------------- */

static void set_base(DiffGutter *g, char *text)
{
  g_free(g->base);
  g->base = text;
  /* Nobody types here: marked before the next frame, so that a comparison opens with its colors. Not at once:
   * the tab may still be on its way. */
  g_clear_handle_id(&g->update_id, g_source_remove);
  g->update_id = g_idle_add_full(G_PRIORITY_HIGH_IDLE, update_marks_now, g, NULL);
}

static void on_shown(GObject *source, GAsyncResult *result, gpointer data)
{
  Loading *loading = data;
  DiffGutter *g = loading->gutter;
  char *out = NULL;
  gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &out, NULL, NULL) &&
                g_subprocess_get_if_exited(G_SUBPROCESS(source)) &&
                g_subprocess_get_exit_status(G_SUBPROCESS(source)) == 0;

  if (g && g->loading == loading) {
    g->loading = NULL;
    set_base(g, ok ? g_steal_pointer(&out) : NULL);
  }
  g_free(out);
  g_free(loading);
}

/* Reads the base again: git show (hg cat, svn cat: the file's repository's, vcs.h) in the background,
 * or the file. */
static void load_base(DiffGutter *g)
{
  char *dir, *name, **args;
  GSubprocess *process;
  VcsKind kind;

  if (g->loading) {
    g->loading->gutter = NULL;
    g->loading = NULL;
  }
  if (g->kind == BASE_NONE || !g->tab->path ||
      (g->kind == BASE_HEAD && (g->tab->app->settings.panels_off & PANEL_SCM_OFF))) { /* Source Control off */
    set_base(g, NULL);
    return;
  }
  if (g->kind == BASE_FILE) {
    char *text = NULL;
    g_file_get_contents(g->value, &text, NULL, NULL);
    set_base(g, text);
    return;
  }
  dir = g_path_get_dirname(g->tab->path);
  kind = vcs_kind_of(dir, NULL);
  if (kind == VCS_NONE) { /* in no repository: nothing to compare with */
    g_free(dir);
    set_base(g, NULL);
    return;
  }
  name = g_path_get_basename(g->tab->path);
  args = vcs_cat_args(kind, "HEAD", name, NULL);
  GSubprocessLauncher *launcher =
      g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  GPtrArray *argv = g_ptr_array_new();
  g_ptr_array_add(argv, (gpointer)vcs_program(kind));
  for (int i = 0; args[i]; i++)
    g_ptr_array_add(argv, args[i]);
  g_ptr_array_add(argv, NULL);
  g_subprocess_launcher_set_cwd(launcher, dir);
  g_subprocess_launcher_setenv(launcher, "HGPLAIN", "1", TRUE);
  process = g_subprocess_launcher_spawnv(launcher, (const char *const *)argv->pdata, NULL);
  g_ptr_array_free(argv, TRUE);
  g_object_unref(launcher);
  g_strfreev(args);
  if (process) {
    g->loading = g_new0(Loading, 1);
    g->loading->gutter = g;
    g_subprocess_communicate_utf8_async(process, NULL, NULL, on_shown, g->loading);
    g_object_unref(process);
  }
  g_free(name);
  g_free(dir);
}

/* Reads the base again, now or (git show and the others, for a tab not shown: a restored session would start one
 * git per tab) once the tab is shown. */
static void load_base_when_shown(DiffGutter *g)
{
  g->base_pending = g->kind == BASE_HEAD && !gtk_widget_get_mapped(GTK_WIDGET(g->tab->source));
  if (!g->base_pending)
    load_base(g);
}

static void set_kind(Tab *tab, BaseKind kind, const char *value)
{
  DiffGutter *g = tab->view->diff;

  g->kind = kind;
  g_set_str(&g->value, value);
  if (!tab->view->loading)
    load_base_when_shown(g);
}

void diff_gutter_compare_file(Tab *tab, const char *path)
{
  set_kind(tab, path ? BASE_FILE : BASE_NONE, path);
}

#define CHANGED_WORDS "tcode-changed-words"

/* Takes the gap rows and the changed lines' and words' colors out of the buffer (the tags that make
 * them). The view is not touched: it may be gone already (the tab closing). */
static void remove_gap_tags(DiffGutter *g)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(g->tab->buffer);
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  if (gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), CHANGED_WORDS))
    gtk_text_buffer_remove_tag_by_name(buffer, CHANGED_WORDS, &start, &end);
  g_clear_pointer(&g->changed, g_array_unref);
  g_clear_pointer(&g->hunks, g_array_unref);
  g_clear_pointer(&g->texts, g_free);
  g_clear_pointer(&g->paired, g_free);
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
  for (guint i = 0; g->gap_tags && i < g->gap_tags->len; i++)
    gtk_text_tag_table_remove(table, g_ptr_array_index(g->gap_tags, i));
  for (guint i = 0; g->fold_tags && i < g->fold_tags->len; i++)
    gtk_text_tag_table_remove(table, g_ptr_array_index(g->fold_tags, i));
  if (g->gap_tags)
    g_ptr_array_set_size(g->gap_tags, 0);
  if (g->fold_tags)
    g_ptr_array_set_size(g->fold_tags, 0);
  g_clear_pointer(&g->gaps, g_array_unref);
}

/* The same, and the view draws again. */
static void clear_side_gaps(DiffGutter *g)
{
  remove_gap_tags(g);
  gtk_widget_queue_draw(GTK_WIDGET(g->tab->source));
}

/* Puts gaps (in line order) in place of the side's current gaps. A gap on the same line and edge as
 * before keeps its tag, set to the new height when that changed: each tag added, removed or changed
 * lays its line out again, and a new width changes only a few gaps' heights. */
static void apply_side_gaps(DiffGutter *g, GArray *gaps)
{
  GtkTextBuffer *buf = GTK_TEXT_BUFFER(g->tab->buffer);
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buf);
  GArray *old = g->gaps;
  GPtrArray *old_tags = g->gap_tags;
  guint j = 0;

  g->gaps = gaps;
  g->gap_tags = g_ptr_array_new();
  for (guint i = 0; i < gaps->len; i++) {
    DiffGap *gap = &g_array_index(gaps, DiffGap, i);
    const char *property = gap->above ? "pixels-above-lines" : "pixels-below-lines";
    int px = gap->count + gap->pad;
    GtkTextTag *tag = NULL;
    for (; old && j < old->len && g_array_index(old, DiffGap, j).line < gap->line; j++)
      gtk_text_tag_table_remove(table, g_ptr_array_index(old_tags, j));
    if (old && j < old->len && g_array_index(old, DiffGap, j).line == gap->line &&
        g_array_index(old, DiffGap, j).above == gap->above) {
      DiffGap *was = &g_array_index(old, DiffGap, j);
      tag = g_ptr_array_index(old_tags, j++);
      if (was->count + was->pad != px)
        g_object_set(tag, property, px, NULL);
    } else {
      GtkTextIter start, end;
      tag = gtk_text_buffer_create_tag(buf, NULL, property, px, NULL);
      gtk_text_buffer_get_iter_at_line(buf, &start, gap->line);
      end = start;
      if (!gtk_text_iter_ends_line(&end))
        gtk_text_iter_forward_to_line_end(&end);
      else
        gtk_text_iter_forward_char(&end);
      gtk_text_buffer_apply_tag(buf, tag, &start, &end);
    }
    g_ptr_array_add(g->gap_tags, tag);
  }
  for (; old && j < old->len; j++)
    gtk_text_tag_table_remove(table, g_ptr_array_index(old_tags, j));
  if (old)
    g_array_unref(old);
  if (old_tags)
    g_ptr_array_free(old_tags, TRUE);
  gtk_widget_queue_draw(GTK_WIDGET(g->tab->source));
}

/* Puts an excerpt's rows (one line's height, line_px) above their lines, where the view draws how
 * many unchanged lines each stands for. */
static void apply_side_rows(DiffGutter *g, int line_px)
{
  GtkTextBuffer *buf = GTK_TEXT_BUFFER(g->tab->buffer);

  if (!g->fold_tags)
    g->fold_tags = g_ptr_array_new();
  g->fold_px = line_px;
  for (guint i = 0; g->rows && i < g->rows->len; i++) {
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_line(buf, &start, g_array_index(g->rows, Folded, i).line);
    end = start;
    if (!gtk_text_iter_ends_line(&end))
      gtk_text_iter_forward_to_line_end(&end);
    GtkTextTag *row = gtk_text_buffer_create_tag(buf, NULL, "pixels-above-lines", line_px, NULL);
    gtk_text_buffer_apply_tag(buf, row, &start, &end);
    g_ptr_array_add(g->fold_tags, row);
  }
}

/* The row above line, or NULL. */
static Folded *row_at(DiffGutter *g, int line)
{
  if (!g || !g->partner || !g->rows)
    return NULL;
  guint low = 0, high = g->rows->len;

  while (low < high) {
    guint middle = (low + high) / 2;
    if (g_array_index(g->rows, Folded, middle).line < line)
      low = middle + 1;
    else
      high = middle;
  }
  return low < g->rows->len && g_array_index(g->rows, Folded, low).line == line ? &g_array_index(g->rows, Folded, low)
                                                                                : NULL;
}

/* The width view wraps its lines at: its text area without the margins, and without the pixel
 * GtkTextView keeps for the cursor at the end of a row (SPACE_FOR_CURSOR). Without that pixel, a line
 * that just fits was one row here and two in the view, and every line below it out of step. */
static int wrap_width(GtkTextView *view)
{
  GdkRectangle visible;

  gtk_text_view_get_visible_rect(view, &visible);
  return visible.width - 1 - gtk_text_view_get_left_margin(view) - gtk_text_view_get_right_margin(view);
}

/* The height of one row of text in view's font. */
static int row_height(GtkTextView *view)
{
  PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(view), "x");
  int height;

  pango_layout_get_size(layout, NULL, &height);
  g_object_unref(layout);
  return PANGO_PIXELS(height);
}

/* The height in pixels each line of text takes in tab's view, as the view lays it out: with word
 * wrap at its width, font and tab stops (a line's height is rounded once, for all its rows: three
 * rows are not three times one). *width_out: the wrap width (0: no wrap). */
static int *line_heights(Tab *tab, const char *text, int *width_out)
{
  GtkTextView *view = GTK_TEXT_VIEW(tab->source);
  GtkWrapMode mode = gtk_text_view_get_wrap_mode(view);
  PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(view), "x");
  guint n = line_count(text), i = 0;
  int *heights = g_new(int, MAX(n, 1)), width, one;
  PangoTabArray *tabs;

  width = wrap_width(view);
  *width_out = mode == GTK_WRAP_NONE ? 0 : MAX(width, 0);
  pango_layout_get_size(layout, NULL, &one);
  one = PANGO_PIXELS(one);
  if (mode == GTK_WRAP_NONE || width <= 0) { /* every line one row */
    for (i = 0; i < n; i++)
      heights[i] = one;
    g_object_unref(layout);
    return heights;
  }
  pango_layout_set_width(layout, width * PANGO_SCALE);
  pango_layout_set_wrap(layout, mode == GTK_WRAP_CHAR   ? PANGO_WRAP_CHAR
                                : mode == GTK_WRAP_WORD ? PANGO_WRAP_WORD
                                                        : PANGO_WRAP_WORD_CHAR);
  if ((tabs = gtk_text_view_get_tabs(view))) {
    pango_layout_set_tabs(layout, tabs);
    pango_tab_array_free(tabs);
  }
  for (const char *p = text; i < n; i++) {
    const char *nl = strchr(p, '\n');
    int height;
    pango_layout_set_text(layout, p, nl ? (int)(nl - p) : -1);
    pango_layout_get_size(layout, NULL, &height);
    heights[i] = pango_layout_get_line_count(layout) > 1 ? PANGO_PIXELS(height) : one;
    p = nl ? nl + 1 : p + strlen(p);
  }
  g_object_unref(layout);
  return heights;
}

/* Marks the changed lines (guides.c tints them) and colors their changed words: green
 * on the new side, red on the old one. */
static void apply_side_changes(DiffGutter *g, GArray *spans)
{
  /* Inserted and removed text backgrounds. */
  GdkRGBA inserted = *palette_rgba(PAL_DIFF_ADDED), removed = *palette_rgba(PAL_DIFF_DELETED);
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(g->tab->buffer);
  GtkTextTag *words = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), CHANGED_WORDS);
  int lines = gtk_text_buffer_get_line_count(buffer);

  inserted.alpha = 0.28f;
  removed.alpha = 0.30f;
  if (!words)
    words = gtk_text_buffer_create_tag(buffer, CHANGED_WORDS, NULL);
  g_object_set(words, "background-rgba", g->is_old_side ? &removed : &inserted, NULL);
  g->changed = g_array_new(FALSE, TRUE, sizeof(guint8));
  g_array_set_size(g->changed, lines);
  for (guint i = 0; i < spans->len; i++) {
    DiffSpan *span = &g_array_index(spans, DiffSpan, i);
    GtkTextIter start, end;
    if (span->line >= lines)
      continue;
    if (span->end < 0) {
      g_array_index(g->changed, guint8, span->line) = TRUE;
      continue;
    }
    gtk_text_buffer_get_iter_at_line(buffer, &end, span->line);
    if (!gtk_text_iter_ends_line(&end))
      gtk_text_iter_forward_to_line_end(&end);
    if (span->end > gtk_text_iter_get_line_index(&end)) /* the text changed meanwhile */
      continue;
    gtk_text_buffer_get_iter_at_line_index(buffer, &start, span->line, span->start);
    gtk_text_buffer_get_iter_at_line_index(buffer, &end, span->line, span->end);
    gtk_text_buffer_apply_tag(buffer, words, &start, &end);
  }
  g_array_unref(spans);
}

gboolean diff_gutter_line_changed(Tab *tab, int line)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;

  return g && g->partner && g->changed && line >= 0 && (guint)line < g->changed->len &&
         g_array_index(g->changed, guint8, line);
}

/* A checksum of two blocks and a flag. */
static char *pair_key(const void *a, gsize a_size, const void *b, gsize b_size, gboolean flag)
{
  GChecksum *sum = g_checksum_new(G_CHECKSUM_SHA1);
  char *key;

  g_checksum_update(sum, a, (gssize)a_size);
  g_checksum_update(sum, b, (gssize)b_size);
  g_checksum_update(sum, (const guchar *)&flag, sizeof flag);
  key = g_strdup(g_checksum_get_string(sum));
  g_checksum_free(sum);
  return key;
}

/* The line of an excerpt for whole's line: the first shown at or after it (the last one past them). */
static int excerpt_line(DiffGutter *eg, int whole_line)
{
  guint low = 0, high = eg->lines->len;

  while (low < high) {
    guint middle = (low + high) / 2;
    if ((int)g_array_index(eg->lines, guint, middle) < whole_line)
      low = middle + 1;
    else
      high = middle;
  }
  return (int)MIN(low, eg->lines->len ? eg->lines->len - 1 : 0);
}

/* The line at the top of tab's view (its first line before it was laid out). */
static int top_line(Tab *tab)
{
  GtkTextView *view = GTK_TEXT_VIEW(tab->source);
  GdkRectangle visible;
  GtkTextIter at;

  if (!gtk_widget_get_mapped(GTK_WIDGET(view)))
    return -1;
  gtk_text_view_get_visible_rect(view, &visible);
  gtk_text_view_get_line_at_y(view, &at, visible.y, NULL);
  return gtk_text_iter_get_line(&at);
}

static int cursor_line_of(Tab *tab)
{
  GtkTextIter at;

  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &at,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer)));
  return gtk_text_iter_get_line(&at);
}

/* Scrolls the view's marked line to its top. The first line: to the text's very top, as GTK 4.25 scrolls past
 * the room above a line, where the row of the unchanged lines is drawn. */
static void scroll_to_top_mark(GtkTextView *view)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkTextMark *mark = gtk_text_buffer_get_mark(buffer, "tcode-compared-top");
  GtkAdjustment *rows = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
  GtkTextIter at;

  gtk_text_buffer_get_iter_at_mark(buffer, &at, mark);
  if (rows && gtk_text_iter_get_line(&at) == 0)
    gtk_adjustment_set_value(rows, 0);
  else
    gtk_text_view_scroll_to_mark(view, mark, 0, TRUE, 0, 0);
}

static gboolean scroll_later(gpointer view)
{
  scroll_to_top_mark(view);
  return G_SOURCE_REMOVE;
}

/* The view got its first size: it scrolls in an idle, after this layout. */
static void on_page_size(GtkAdjustment *rows, GParamSpec *spec G_GNUC_UNUSED, GtkTextView *view)
{
  if (gtk_adjustment_get_page_size(rows) <= 1)
    return;
  g_signal_handlers_disconnect_by_func(rows, on_page_size, view);
  g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, scroll_later, g_object_ref(view), g_object_unref);
}

/* tab's view scrolls line to its top, once it is laid out. A view without a size yet waits for it: GTK, asked
 * before, drew a text shorter than the view from its end on, away from what the scrollbar says. */
static void scroll_line_to_top(Tab *tab, int line)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextMark *mark = gtk_text_buffer_get_mark(buffer, "tcode-compared-top");
  GtkTextIter at;

  gtk_text_buffer_get_iter_at_line(buffer, &at, MAX(line, 0));
  if (mark)
    gtk_text_buffer_move_mark(buffer, mark, &at);
  else
    gtk_text_buffer_create_mark(buffer, "tcode-compared-top", &at, TRUE);

  GtkAdjustment *rows = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(tab->source));
  if (rows && gtk_adjustment_get_page_size(rows) <= 1) {
    g_signal_handlers_disconnect_by_func(rows, on_page_size, tab->source);
    g_signal_connect_object(rows, "notify::page-size", G_CALLBACK(on_page_size), tab->source, 0);
  } else {
    scroll_to_top_mark(GTK_TEXT_VIEW(tab->source));
  }
}

/* An excerpt's marks: those of its lines on the whole side. */
static void map_marks(DiffGutter *eg)
{
  GArray *whole = eg->whole->marks;

  g_clear_pointer(&eg->marks, g_array_unref);
  if (whole) {
    eg->marks = g_array_new(FALSE, TRUE, sizeof(guint8));
    g_array_set_size(eg->marks, eg->lines->len);
    for (guint i = 0; i < eg->lines->len; i++) {
      guint line = g_array_index(eg->lines, guint, i);
      g_array_index(eg->marks, guint8, i) = line < whole->len ? g_array_index(whole, guint8, line) : LINE_SAME;
    }
  }
  gtk_widget_queue_draw(eg->renderer);
  editor_view_show_problems(eg->tab);
}

/* A key that would change the text, pressed in an excerpt (read-only): the comparison shows its
 * sides again, the cursor at the same place, and a character typed goes in. */
static gboolean on_excerpt_key(GtkEventControllerKey *keys G_GNUC_UNUSED, guint keyval, guint keycode G_GNUC_UNUSED,
                               GdkModifierType state, DiffGutter *eg)
{
  gunichar c = gdk_keyval_to_unicode(keyval);
  gboolean typed = c && !g_unichar_iscntrl(c) && !(state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK));
  gboolean edit = typed || ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter || keyval == GDK_KEY_BackSpace ||
                             keyval == GDK_KEY_Delete || keyval == GDK_KEY_Tab) &&
                            !(state & (GDK_CONTROL_MASK | GDK_ALT_MASK)));
  DiffGutter *whole = eg->whole, *ng = new_side(whole);
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(whole->tab->buffer);
  GtkTextIter at;
  int line, column;

  if (!edit || !ng->excerpt[0] || !gtk_text_view_get_editable(GTK_TEXT_VIEW(whole->tab->source)))
    return FALSE; /* a comparison's sides are read-only copies but in tests */
  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(eg->tab->buffer), &at,
                                   gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(eg->tab->buffer)));
  line = (int)g_array_index(eg->lines, guint, gtk_text_iter_get_line(&at));
  column = gtk_text_iter_get_line_offset(&at);
  ng->quiet = TRUE;
  gtk_text_buffer_get_iter_at_line_offset(buffer, &at, line, column);
  gtk_text_buffer_place_cursor(buffer, &at);
  ng->quiet = FALSE;
  ng->show_all = TRUE;
  leave_excerpts(ng, TRUE);
  gtk_widget_grab_focus(GTK_WIDGET(whole->tab->source));
  if (typed) {
    char utf8[8];
    gtk_text_buffer_insert_interactive_at_cursor(buffer, utf8, g_unichar_to_utf8(c, utf8), TRUE);
  }
  return TRUE;
}

/* One side's excerpt, standing for whole's lines that folds leave. */
static Tab *new_excerpt(DiffGutter *whole, const char *text)
{
  Tab *tab = editor_view_detached(whole->tab, text);
  DiffGutter *eg = tab->view->diff;
  GtkEventController *keys = gtk_event_controller_key_new();

  eg->kind = BASE_NONE;
  eg->whole = whole;
  eg->is_old_side = whole->is_old_side;
  eg->jumped = TRUE; /* the whole sides' first change is where it opens */
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_excerpt_key), eg);
  gtk_widget_add_controller(GTK_WIDGET(tab->source), keys);
  return tab;
}

/* The comparison of ng's tab (the new side) with og's shows excerpts in place of both sides: its
 * changes, CONTEXT lines around each and a row for each stretch of unchanged lines between them,
 * made from the whole texts and hunks; or both sides again when it shows everything or nothing is
 * left out. opening: the comparison is new (its cursor at its first change). */
static void show_excerpts(DiffGutter *ng, DiffGutter *og, const char *new_text, const char *old_text,
                          const GArray *hunks, gboolean opening)
{
  GArray *folds = ng->show_all ? NULL : line_diff_folds(hunks, line_count(new_text), CONTEXT, MIN_FOLDED);
  DiffGutter *wholes[] = { ng, og };
  const char *texts[] = { new_text, old_text };
  gboolean entering = !ng->excerpt[0];
  int at = -1;

  if (!folds || !folds->len) {
    leave_excerpts(ng, TRUE);
    if (folds)
      g_array_unref(folds);
    return;
  }
  if (entering) /* the place the sides showed, or their cursor (the first change) */
    at = opening || gtk_widget_get_height(GTK_WIDGET(ng->tab->source)) <= 1 ? -1 : top_line(ng->tab);
  for (int side = 0; side < 2; side++) {
    GArray *lines;
    char *text = line_diff_excerpt(texts[side], folds, side == 1, &lines);
    if (entering)
      ng->excerpt[side] = new_excerpt(wholes[side], text);
    DiffGutter *eg = ng->excerpt[side]->view->diff;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(ng->excerpt[side]->buffer);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    char *was = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    if (strcmp(was, text) != 0)
      gtk_text_buffer_set_text(buffer, text, -1);
    g_free(was);
    g_free(text);
    if (eg->lines)
      g_array_unref(eg->lines);
    eg->lines = lines;
    if (!eg->rows)
      eg->rows = g_array_new(FALSE, FALSE, sizeof(Folded));
    g_array_set_size(eg->rows, 0);
    guint gone = 0;
    for (guint i = 0; i < folds->len; i++) { /* each row is above the line after its fold */
      DiffFold *fold = &g_array_index(folds, DiffFold, i);
      Folded row = { (int)((side ? fold->old_line : fold->new_line) - gone), (int)fold->count };
      g_array_append_val(eg->rows, row);
      gone += fold->count;
    }
    map_marks(eg);
    folding_apply_settings(ng->excerpt[side]); /* as wide as the file's numbers */
  }
  DiffGutter *eng = ng->excerpt[0]->view->diff, *eog = ng->excerpt[1]->view->diff;
  if (eng->given)
    g_array_unref(eng->given);
  eng->given = line_diff_excerpt_hunks(hunks, folds);
  g_array_unref(folds);
  if (entering) {
    Tab *left = ng->excerpt[0], *right = ng->excerpt[1];
    GtkRoot *root = gtk_widget_get_root(ng->tab->page);
    GtkWidget *focus = root ? gtk_root_get_focus(root) : NULL;
    /* Anywhere in a side (its text, its find bar): a focus left in a page taken out of the window
     * keeps that page alive after its tab is closed (GTK 4.22). */
    gboolean focused = focus && (gtk_widget_is_ancestor(focus, ng->tab->page) || focus == ng->tab->page ||
                                 gtk_widget_is_ancestor(focus, og->tab->page) || focus == og->tab->page);
    eng->partner = right;
    eog->partner = left;
    left->compare.old_side = right;
    ng->tab->compare.folded = left;
    sync_scroll(left, right);
    comparison_show(ng->tab, left->page, right->page);
    if (focused)
      gtk_widget_grab_focus(GTK_WIDGET(left->source));
  }
  sync_pair_gaps(eng);
  if (entering) { /* the cursor's line a few lines down, or the top line at the top */
    int line = excerpt_line(eng, at >= 0 ? at : cursor_line_of(ng->tab));
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(ng->excerpt[0]->buffer), &cursor, line);
    gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(ng->excerpt[0]->buffer), &cursor);
    scroll_line_to_top(ng->excerpt[0], at >= 0 ? line : line - CONTEXT);
  }
}

/* The excerpts go (their pages, unless shown). */
static void drop_excerpts(DiffGutter *ng)
{
  Tab *left = ng->excerpt[0], *right = ng->excerpt[1];

  if (!left)
    return;
  unsync_scroll(left);
  left->view->diff->partner = NULL;
  right->view->diff->partner = NULL;
  left->compare.old_side = NULL;
  ng->tab->compare.folded = NULL;
  ng->excerpt[0] = ng->excerpt[1] = NULL;
  g_object_unref(left->page);
  g_object_unref(right->page);
}

/* The comparison shows both sides again, in place of the excerpts; keep_place: at the line the
 * excerpts showed at the top (else where the sides' own cursor takes them). */
static void leave_excerpts(DiffGutter *ng, gboolean keep_place)
{
  Tab *left = ng->excerpt[0], *right = ng->excerpt[1];

  if (!left)
    return;
  int top = keep_place ? diff_gutter_whole_line(left, top_line(left)) : -1;
  gboolean focused = gtk_widget_has_focus(GTK_WIDGET(left->source)) || gtk_widget_has_focus(GTK_WIDGET(right->source));

  comparison_show(ng->tab, NULL, NULL);
  drop_excerpts(ng);
  if (top >= 0) {
    ng->tab->view->scroll_pending = FALSE; /* not to the cursor once shown: where the excerpts were */
    scroll_line_to_top(ng->tab, top);
  }
  if (focused)
    gtk_widget_grab_focus(GTK_WIDGET(ng->tab->source));
}

/* Both sides' gap rows and changed lines and words made again (each tag change lays the views out
 * again: nothing happens when nothing they depend on changed, and only the gaps when only the lines'
 * heights did, as a new width does); then the excerpts in place of the sides, or not. Excerpts
 * take their hunks from the whole sides', and have rows for the lines they leave out. */
static void sync_pair_gaps(DiffGutter *g)
{
  if (!g || !g->partner)
    return;
  Tab *new_tab = g->is_old_side ? g->partner : g->tab;
  Tab *old_tab = g->is_old_side ? g->tab : g->partner;
  if (!new_tab->view || !old_tab->view || new_tab->view->loading || old_tab->view->loading)
    return;
  DiffGutter *ng = new_tab->view->diff, *og = old_tab->view->diff;
  gboolean excerpt = ng->whole != NULL;
  GtkTextIter s1, e1, s2, e2;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(new_tab->buffer), &s1, &e1);
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(old_tab->buffer), &s2, &e2);
  char *new_text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(new_tab->buffer), &s1, &e1, TRUE);
  char *old_text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(old_tab->buffer), &s2, &e2, TRUE);

  guint new_lines = line_count(new_text), old_lines = line_count(old_text);
  char *texts = pair_key(new_text, strlen(new_text) + 1, old_text, strlen(old_text) + 1, FALSE);
  gboolean same_texts = ng->hunks && g_strcmp0(texts, ng->texts) == 0 && g_strcmp0(texts, og->texts) == 0;
  GArray *hunks = excerpt && ng->given ? g_array_ref(ng->given)
                  : same_texts         ? g_array_ref(ng->hunks)
                                       : line_diff_hunks(old_text, new_text);
  int *new_heights = line_heights(new_tab, new_text, &ng->wrap_width);
  int *old_heights = line_heights(old_tab, old_text, &og->wrap_width);
  ng->pending_width = ng->wrap_width;
  og->pending_width = og->wrap_width;
  char *heights = pair_key(new_heights, new_lines * sizeof(int), old_heights, old_lines * sizeof(int), FALSE);

  if (!same_texts) {
    int row = row_height(GTK_TEXT_VIEW(new_tab->source));
    clear_side_gaps(ng);
    clear_side_gaps(og);
    ng->texts = texts;
    og->texts = g_strdup(texts);
    ng->hunks = g_array_ref(hunks);
    ng->paired = heights;
    og->paired = g_strdup(heights);
    apply_side_gaps(ng, line_diff_gaps(old_text, new_text, hunks, old_heights, new_heights, FALSE));
    apply_side_gaps(og, line_diff_gaps(old_text, new_text, hunks, old_heights, new_heights, TRUE));
    apply_side_rows(ng, row);
    apply_side_rows(og, row);
    apply_side_changes(ng, line_diff_spans(old_text, new_text, hunks, FALSE));
    apply_side_changes(og, line_diff_spans(old_text, new_text, hunks, TRUE));
  } else if (g_strcmp0(heights, ng->paired) != 0 || g_strcmp0(heights, og->paired) != 0) {
    g_free(texts);
    g_free(ng->paired);
    g_free(og->paired);
    ng->paired = heights;
    og->paired = g_strdup(heights);
    apply_side_gaps(ng, line_diff_gaps(old_text, new_text, hunks, old_heights, new_heights, FALSE));
    apply_side_gaps(og, line_diff_gaps(old_text, new_text, hunks, old_heights, new_heights, TRUE));
  } else {
    g_free(texts);
    g_free(heights);
  }
  gboolean opening = !ng->jumped;
  if (opening) { /* a comparison opens at its first change, not at the file's top */
    int first = -1;
    for (guint i = 0; ng->changed && i < ng->changed->len && first < 0; i++)
      if (g_array_index(ng->changed, guint8, i))
        first = (int)i;
    for (guint i = 0; ng->gaps && i < ng->gaps->len; i++) { /* lines deleted there */
      DiffGap *gap = &g_array_index(ng->gaps, DiffGap, i);
      if (gap->count && (first < 0 || gap->line < first))
        first = gap->above ? 0 : gap->line;
    }
    ng->jumped = TRUE;
    ng->quiet = TRUE;
    if (first >= 0)
      editor_goto(new_tab, first + 1, 1);
    ng->quiet = FALSE;
  }
  if (!excerpt)
    show_excerpts(ng, og, new_text, old_text, hunks, opening);
  g_array_unref(hunks);
  g_free(new_heights);
  g_free(old_heights);
  g_free(new_text);
  g_free(old_text);
}

void diff_gutter_pair(Tab *new_tab, Tab *old_tab)
{
  if (new_tab && new_tab->view && new_tab->view->diff) {
    DiffGutter *ng = new_tab->view->diff;
    leave_excerpts(ng, FALSE);
    if (ng->partner && ng->partner != old_tab && ng->partner->view && ng->partner->view->diff) {
      clear_side_gaps(ng->partner->view->diff);
      ng->partner->view->diff->partner = NULL;
    }
    if (!old_tab) {
      clear_side_gaps(ng);
      ng->partner = NULL;
      return;
    }
  }
  if (!new_tab || !old_tab || !new_tab->view || !old_tab->view)
    return;
  DiffGutter *ng = new_tab->view->diff, *og = old_tab->view->diff;
  ng->partner = old_tab;
  ng->is_old_side = FALSE;
  ng->jumped = FALSE;
  ng->show_all = FALSE;
  og->partner = new_tab;
  og->is_old_side = TRUE;
  sync_pair_gaps(ng);
}

gboolean diff_gutter_mark(Tab *tab, int line, PalColor *color)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;
  guint8 mark;

  if (!g || !g->marks || line < 0 || (guint)line >= g->marks->len || !(mark = g_array_index(g->marks, guint8, line)))
    return FALSE;
  *color = mark == LINE_DELETED_ABOVE     ? PAL_DIFF_DELETED
           : mark != LINE_ADDED           ? PAL_DIFF_MODIFIED
           : g->partner && g->is_old_side ? PAL_DIFF_DELETED
                                          : PAL_DIFF_ADDED; /* as the gutter draws it */
  return TRUE;
}

int diff_gutter_line_total(Tab *tab)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;

  return g && g->marks ? (int)g->marks->len : 0;
}

gboolean diff_gutter_line_gaps(Tab *tab, int line, int *above_px, int *below_px)
{
  *above_px = *below_px = 0;
  if (!tab || !tab->view || !tab->view->diff || !tab->view->diff->partner || !tab->view->diff->gaps)
    return FALSE;
  DiffGutter *g = tab->view->diff;
  guint low = 0, high = g->gaps->len;

  while (low < high) { /* the gaps are in line order: the first one at line or after */
    guint middle = (low + high) / 2;
    if (g_array_index(g->gaps, DiffGap, middle).line < line)
      low = middle + 1;
    else
      high = middle;
  }
  for (guint i = low; i < g->gaps->len && g_array_index(g->gaps, DiffGap, i).line == line; i++) {
    DiffGap *gap = &g_array_index(g->gaps, DiffGap, i);
    if (gap->above)
      *above_px += gap->count + gap->pad;
    else
      *below_px += gap->count + gap->pad;
  }
  int row_px;
  if (diff_gutter_line_folded(tab, line, &row_px))
    *above_px += row_px;
  return !g->is_old_side;
}

int diff_gutter_line_folded(Tab *tab, int line, int *row_px)
{
  Folded *row = row_at(tab && tab->view ? tab->view->diff : NULL, line);

  *row_px = row ? tab->view->diff->fold_px : 0;
  return row ? row->count : 0;
}

int diff_gutter_whole_line(Tab *tab, int line)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;

  if (!g || !g->lines || !g->lines->len || line < 0)
    return line;
  if ((guint)line >= g->lines->len) /* the empty line after the last line break */
    return (int)g_array_index(g->lines, guint, g->lines->len - 1) + line - (int)g->lines->len + 1;
  return (int)g_array_index(g->lines, guint, line);
}

Tab *diff_gutter_whole(Tab *tab)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;

  return g && g->whole ? g->whole->tab : NULL;
}

/* The comparison's new side (the gutter holding whether it shows every line). */
static DiffGutter *new_side(DiffGutter *g)
{
  return g->is_old_side && g->partner && g->partner->view ? g->partner->view->diff : g;
}

/* The comparison of an excerpt or a whole side shows both sides with all their lines. */
static void show_all_lines(DiffGutter *g)
{
  g = new_side(g->whole ? g->whole : g);
  g->show_all = TRUE;
  leave_excerpts(g, TRUE);
}

void diff_gutter_toggle_unchanged(Tab *tab)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;

  if (g && g->whole)
    g = g->whole;
  if (!g || !g->partner)
    return;
  g = new_side(g);
  if (g->show_all) {
    g->show_all = FALSE;
    sync_pair_gaps(g);
  } else {
    show_all_lines(g);
  }
}

void diff_gutter_show_sides(Tab *tab)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;

  if (g && g->partner && new_side(g)->excerpt[0])
    show_all_lines(g);
}

/* The cursor of a side moved while excerpts show (a search, Go to Line, an edit): the comparison
 * shows the sides, where the cursor is. */
static void on_side_cursor_moved(GtkTextBuffer *buffer, const GtkTextIter *where G_GNUC_UNUSED, GtkTextMark *mark,
                                 DiffGutter *g)
{
  DiffGutter *ng = g->partner && !g->whole ? new_side(g) : NULL;

  if (mark == gtk_text_buffer_get_insert(buffer) && ng && ng->excerpt[0] && !ng->quiet) {
    ng->show_all = TRUE;
    leave_excerpts(ng, FALSE);
  }
}

/* A click on an excerpt's row standing for unchanged lines shows them all. */
static void on_view_pressed(GtkGestureClick *click, int n G_GNUC_UNUSED, double x, double y, DiffGutter *g)
{
  GtkTextView *view = GTK_TEXT_VIEW(g->tab->source);
  GtkTextIter at;
  int bx, by, line, top, height, row_px;

  if (!g->partner || !g->rows || !g->rows->len)
    return;
  gtk_text_view_window_to_buffer_coords(view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
  gtk_text_view_get_line_at_y(view, &at, by, NULL);
  line = gtk_text_iter_get_line(&at);
  if (!diff_gutter_line_folded(g->tab, line, &row_px))
    return;
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(g->tab->buffer), &at, line);
  gtk_text_view_get_line_yrange(view, &at, &top, &height);
  if (by < top || by >= top + row_px)
    return;
  gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
  show_all_lines(g);
}

int diff_gutter_line_pad(Tab *tab, int line)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;

  for (guint i = 0; g && g->partner && g->gaps && i < g->gaps->len; i++) {
    DiffGap *gap = &g_array_index(g->gaps, DiffGap, i);
    if (gap->line == line && !gap->above)
      return gap->pad;
    if (gap->line > line)
      break;
  }
  return 0;
}

static gboolean relayout_now(gpointer data)
{
  DiffGutter *g = data;

  g->relayout_id = 0;
  sync_pair_gaps(g);
  return G_SOURCE_REMOVE;
}

/* A side's width changed: both sides' gaps are made again (once, on the new side), when the width
 * rests: dragging a comparison's middle changes it every frame, and a long file's lines take a while
 * to lay out. The first width (nothing laid out yet) is taken at once. */
void diff_gutter_check_width(Tab *tab)
{
  DiffGutter *g = tab && tab->view ? tab->view->diff : NULL;
  GtkTextView *view;
  DiffGutter *ng;
  int width;

  if (!g || !g->partner)
    return;
  ng = new_side(g);
  view = GTK_TEXT_VIEW(tab->source);
  width = wrap_width(view);
  if (gtk_text_view_get_wrap_mode(view) == GTK_WRAP_NONE)
    width = 0;
  if (ng->relayout_id ? width == g->pending_width : width == g->wrap_width)
    return;
  g->pending_width = width;
  g_clear_handle_id(&ng->relayout_id, g_source_remove);
  ng->relayout_id = g->wrap_width > 0 ? g_timeout_add(RESIZE_MS, relayout_now, ng) : g_idle_add(relayout_now, ng);
}

static void on_source_mapped(GtkWidget *widget G_GNUC_UNUSED, DiffGutter *g)
{
  if (g->base_pending) {
    g->base_pending = FALSE;
    load_base(g);
  }
  if (g->partner)
    sync_pair_gaps(g);
}

void diff_gutter_loaded(Tab *tab)
{
  load_base_when_shown(tab->view->diff);
  if (tab->view->diff->partner)
    sync_pair_gaps(tab->view->diff);
}

void diff_gutter_head_moved(App *t)
{
  int n = tab_count(t);

  for (int i = 0; i < n; i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind == TAB_EDITOR && tab->view->diff->kind == BASE_HEAD && !tab->view->loading)
      load_base_when_shown(tab->view->diff);
  }
}

void diff_gutter_attach(Tab *tab)
{
  DiffGutter *g = g_new0(DiffGutter, 1);
  GtkSourceGutter *gutter = gtk_source_view_get_gutter(tab->source, GTK_TEXT_WINDOW_LEFT);

  g->tab = tab;
  g->kind = BASE_HEAD;
  g->renderer = g_object_ref_sink(g_object_new(TCODE_TYPE_DIFF_RENDERER, NULL)); /* ours too: see below */
  TCODE_DIFF_RENDERER(g->renderer)->gutter = g;
  /* Right of the line numbers (-30) and the marks (-20). */
  gtk_source_gutter_insert(gutter, GTK_SOURCE_GUTTER_RENDERER(g->renderer), -10);
  g_signal_connect(tab->buffer, "changed", G_CALLBACK(on_text_changed), g);
  g_signal_connect(tab->buffer, "mark-set", G_CALLBACK(on_side_cursor_moved), g);
  g_signal_connect(tab->source, "map", G_CALLBACK(on_source_mapped), g);
  GtkGesture *click = gtk_gesture_click_new();
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE); /* before the view's */
  g_signal_connect(click, "pressed", G_CALLBACK(on_view_pressed), g);
  gtk_widget_add_controller(GTK_WIDGET(tab->source), GTK_EVENT_CONTROLLER(click));
  tab->view->diff = g;
}

void diff_gutter_free(DiffGutter *g)
{
  if (!g)
    return;
  drop_excerpts(g);                                               /* the comparison's page is going too */
  if (g->partner && g->partner->view && g->partner->view->diff) { /* the other side stays: no gaps there */
    clear_side_gaps(g->partner->view->diff);
    g->partner->view->diff->partner = NULL;
  }
  remove_gap_tags(g);
  if (g->gap_tags)
    g_ptr_array_free(g->gap_tags, TRUE);
  if (g->fold_tags)
    g_ptr_array_free(g->fold_tags, TRUE);
  /* The view's "map" handler went with the view, which is gone (the page goes first). */
  g_signal_handlers_disconnect_by_data(g->tab->buffer, g);
  /* The page went first: the renderer lives on with our reference, and must not draw for us. */
  TCODE_DIFF_RENDERER(g->renderer)->gutter = NULL;
  g_object_unref(g->renderer);
  g_clear_handle_id(&g->update_id, g_source_remove);
  g_clear_handle_id(&g->relayout_id, g_source_remove);
  if (g->loading)
    g->loading->gutter = NULL;
  if (g->marks)
    g_array_unref(g->marks);
  g_clear_pointer(&g->lines, g_array_unref);
  g_clear_pointer(&g->given, g_array_unref);
  g_clear_pointer(&g->rows, g_array_unref);
  g_free(g->base);
  g_free(g->value);
  g_free(g);
}
