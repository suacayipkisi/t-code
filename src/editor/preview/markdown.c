/*
 * The preview's Markdown (see state.h): md4c parses the file (GitHub flavor: tables, task lists,
 * strikethrough, autolinks, $math$) and its blocks and spans are appended as text with tags. Code
 * blocks are colored with GtkSourceView's language definitions and the editor's style scheme; local
 * images and tables become widgets in the text, formulas (math.c) paintables; quotes that start with
 * [!NOTE], [!TIP], ... are GitHub's alerts.
 */
#include "editor/preview/state.h"

#include "application/i18n.h"
#include "editor/editorview.h"

#include <md4c.h>
#include <stdlib.h>
#include <string.h>

#include "editor/preview/emoji_bin.h"
#include "editor/preview/entities.h" /* entity_names */

/* Appending ---------------------------------------------------------------------------------- */

int preview_end_offset(Render *r)
{
  return gtk_text_buffer_get_char_count(r->p->buffer);
}

void preview_append(Render *r, const char *text, gssize len)
{
  GtkTextIter end;

  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  gtk_text_buffer_insert(r->p->buffer, &end, text, len);
}

/* Applies tag (a name, or a tag when name is NULL) from start to the end of the buffer. */
void preview_tag(Render *r, const char *name, GtkTextTag *tag, int start)
{
  GtkTextIter from, end;

  gtk_text_buffer_get_iter_at_offset(r->p->buffer, &from, start);
  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  if (name)
    gtk_text_buffer_apply_tag_by_name(r->p->buffer, name, &from, &end);
  else
    gtk_text_buffer_apply_tag(r->p->buffer, tag, &from, &end);
}

/* Applies name to the buffer's last line (paragraph spacing is a property of a whole line). */
int preview_content_level(Render *r)
{
  return MIN(r->level + (r->nlists > 0), MAX_LEVEL);
}

/* The text from start (a code block's, without its last line break) in a box. */
void preview_end_code_box(Render *r, int start)
{
  char pre[16];
  GtkTextIter from, first_end;

  preview_end_paragraph(r, start, "pre-bottom");
  preview_tag(r, "pre", NULL, start);
  g_snprintf(pre, sizeof pre, "pre%d", preview_content_level(r));
  preview_tag(r, pre, NULL, start);
  preview_add_block(r, BLOCK_PRE, start, preview_content_level(r));
  gtk_text_buffer_get_iter_at_offset(r->p->buffer, &from, start);
  first_end = from;
  gtk_text_iter_forward_line(&first_end);
  gtk_text_buffer_apply_tag_by_name(r->p->buffer, "pre-top", &from, &first_end);
  preview_append(r, "\n", 1);
  preview_tag_last_line(r, "pre-after");
}

void preview_tag_last_line(Render *r, const char *name)
{
  GtkTextIter from, end;

  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  from = end;
  if (gtk_text_iter_backward_char(&from)) /* the last line break */
    gtk_text_iter_set_line_offset(&from, 0);
  gtk_text_buffer_apply_tag_by_name(r->p->buffer, name, &from, &end);
}

/* A block starts on a line of its own. */
void preview_begin_block(Render *r)
{
  GtkTextIter end;

  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  if (gtk_text_iter_backward_char(&end) && gtk_text_iter_get_char(&end) != '\n')
    preview_append(r, "\n", 1);
}

/* Ends the paragraph that started at start: a line break, its indent and the space after it. */
/* A paragraph this long (a line of JSON, say) has its inline code's background drawn by the text's own tag, square and
 * in one pass: the rounded one (draw_code_spans) asks the paragraph's layout for positions, each costing its length. */
#define LONG_PARAGRAPH 4000

static void flatten_code_spans(Render *r, int start)
{
  GArray *spans = r->p->code_spans;
  guint first = spans->len;

  if (preview_end_offset(r) - start <= LONG_PARAGRAPH)
    return;
  while (first > 0 && g_array_index(spans, CodeSpan, first - 1).start >= start)
    first--;
  for (guint i = first; i < spans->len; i++)
    g_array_index(spans, CodeSpan, i).flat = TRUE;
}

/* The tags of all inline code, once the text is there; the flat ones need no box and leave the list. A tag costs
 * the pieces its line is already cut into, and so does every insert after it: tagging each span as it was
 * appended took a paragraph with thousands of them tens of seconds. The last goes first: the text before it
 * is still in one piece. */
static void tag_code_spans(Preview *p)
{
  GArray *spans = p->code_spans;
  guint kept = 0;

  for (guint i = spans->len; i-- > 0;) {
    const CodeSpan *span = &g_array_index(spans, CodeSpan, i);
    GtkTextIter from, to;
    gtk_text_buffer_get_iter_at_offset(p->buffer, &from, span->start);
    gtk_text_buffer_get_iter_at_offset(p->buffer, &to, span->end);
    gtk_text_buffer_apply_tag_by_name(p->buffer, span->flat ? "code-flat" : "code", &from, &to);
  }
  for (guint i = 0; i < spans->len; i++)
    if (!g_array_index(spans, CodeSpan, i).flat)
      g_array_index(spans, CodeSpan, kept++) = g_array_index(spans, CodeSpan, i);
  g_array_set_size(spans, kept);
}

void preview_end_paragraph(Render *r, int start, const char *gap)
{
  char name[16];

  flatten_code_spans(r, start);
  preview_append(r, "\n", 1);
  g_snprintf(name, sizeof name, "indent%d", preview_content_level(r));
  preview_tag(r, name, NULL, start);
  if (gap)
    preview_tag_last_line(r, gap);
}

/* A block drawn below the text (draw_blocks), from start to the end of the buffer. */
void preview_add_block(Render *r, BlockKind kind, int start, int level)
{
  Block block = { kind, start, preview_end_offset(r), level, 0 };

  g_array_append_val(r->p->blocks, block);
}

static void push_start(Render *r)
{
  int start = preview_end_offset(r);

  g_array_append_val(r->starts, start);
}

static int pop_start(Render *r)
{
  int start = r->starts->len ? g_array_index(r->starts, int, r->starts->len - 1) : 0;

  if (r->starts->len)
    g_array_set_size(r->starts, r->starts->len - 1);
  return start;
}

gboolean preview_at_line_start(Render *r)
{
  GtkTextIter end;

  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  return !gtk_text_iter_backward_char(&end) || gtk_text_iter_get_char(&end) == '\n';
}

/* A horizontal rule on a line of its own, a little space above and below it. */
void preview_add_rule(Render *r)
{
  int start;

  preview_begin_block(r);
  preview_append(r, "\n", 1);
  preview_tag_last_line(r, "spacer");
  start = preview_end_offset(r);
  preview_append(r, " \n", 2); /* the line the rule is drawn on */
  preview_tag(r, "hr", NULL, start);
  preview_add_block(r, BLOCK_HR, start, preview_content_level(r));
  preview_append(r, "\n", 1);
  preview_tag_last_line(r, "spacer");
}

void preview_add_named_anchor(Render *r, const char *name, int offset)
{
  if (*name && !g_hash_table_contains(r->p->anchors, name))
    g_hash_table_insert(r->p->anchors, g_strdup(name), GINT_TO_POINTER(offset));
}

void preview_add_link(Render *r, int start, char *url, char *title)
{
  Link link = { start, preview_end_offset(r), url, title };

  g_array_append_val(r->p->links, link);
  preview_tag(r, "link", NULL, start);
}

void preview_add_code_span(Render *r, int start)
{
  CodeSpan span = { start, preview_end_offset(r), FALSE };

  if (span.end > span.start)
    g_array_append_val(r->p->code_spans, span); /* tagged at the end (tag_code_spans) */
}

/* Names ---------------------------------------------------------------------------------------- */

static int compare_name(const void *key, const void *entry)
{
  return strcmp(key, ((const PreviewName *)entry)->name);
}

static const char *find_name(const PreviewName *names, gsize count, const char *name, gsize len)
{
  char *key = g_strndup(name, len);
  const PreviewName *found = bsearch(key, names, count, sizeof *names, compare_name);

  g_free(key);
  return found ? found->text : NULL;
}

char *preview_decode_entity(const char *text, gsize size)
{
  char utf8[8];

  if (size > 3 && text[1] == '#') { /* &#169; &#xA9;: what is not a character is U+FFFD */
    gboolean hex = text[2] == 'x' || text[2] == 'X';
    gunichar c = (gunichar)g_ascii_strtoull(text + (hex ? 3 : 2), NULL, hex ? 16 : 10);
    if (!c || !g_unichar_validate(c))
      c = 0xFFFD;
    return g_strndup(utf8, g_unichar_to_utf8(c, utf8));
  }
  if (size > 2 && text[0] == '&' && text[size - 1] == ';') {
    const char *named = find_name(entity_names, G_N_ELEMENTS(entity_names), text + 1, size - 2);
    if (named)
      return g_strdup(named);
  }
  return g_strndup(text, size);
}

static void append_entity(Render *r, const char *text, gsize size)
{
  char *decoded = preview_decode_entity(text, size);

  preview_append(r, decoded, -1);
  g_free(decoded);
}

char *preview_emojify(const char *text, gsize size)
{
  GString *out = NULL;
  const char *end = text + size, *copied = text;

  for (const char *c = text; c < end; c++) {
    if (*c != ':')
      continue;
    const char *name = c + 1, *close = name;
    while (close < end && (g_ascii_isalnum(*close) || *close == '_' || *close == '+' || *close == '-'))
      close++;
    const char *emoji = close < end && *close == ':' && close > name ? emoji_bin_lookup(name, close - name) : NULL;
    if (!emoji)
      continue;
    if (!out)
      out = g_string_new(NULL);
    g_string_append_len(out, copied, c - copied);
    g_string_append(out, emoji);
    copied = close + 1;
    c = close;
  }
  if (!out)
    return NULL;
  g_string_append_len(out, copied, end - copied);
  return g_string_free(out, FALSE);
}

void preview_append_text(Render *r, const char *text, gsize size)
{
  char *emojified = memchr(text, ':', size) ? preview_emojify(text, size) : NULL;

  preview_append(r, emojified ? emojified : text, emojified ? -1 : (gssize)size);
  g_free(emojified);
}

/* Images ------------------------------------------------------------------------------------- */

char *preview_target(const MD_ATTRIBUTE *target)
{
  return target->text ? g_strndup(target->text, target->size) : g_strdup("");
}

/* The work tree root above dir (the folder holding .git), or NULL. */
static char *git_root(const char *dir)
{
  char *at = g_strdup(dir);

  while (at) {
    char *git = g_build_filename(at, ".git", NULL);
    gboolean found = g_file_test(git, G_FILE_TEST_EXISTS);
    g_free(git);
    if (found)
      return at;
    char *up = g_path_get_dirname(at);
    if (strcmp(up, at) == 0)
      g_clear_pointer(&up, g_free);
    g_free(at);
    at = up;
  }
  return NULL;
}

char *preview_local_path(const char *dir, const char *target)
{
  char *path = NULL, *plain;
  const char *cut;

  if (!target)
    return NULL;
  if (g_str_has_prefix(target, "file://"))
    return g_filename_from_uri(target, NULL, NULL);
  if (g_uri_peek_scheme(target) || !*target || *target == '#')
    return NULL;
  cut = strpbrk(target, "#?");
  plain = g_uri_unescape_segment(target, cut, NULL);
  if (plain && *plain) {
    if (g_path_is_absolute(plain) && !g_file_test(plain, G_FILE_TEST_EXISTS)) { /* GitHub's /: the repository's root */
      char *root = git_root(dir);
      path = g_build_filename(root ? root : dir, plain, NULL);
      g_free(root);
    } else {
      path = g_path_is_absolute(plain) ? g_strdup(plain) : g_build_filename(dir, plain, NULL);
    }
  }
  g_free(plain);
  return path;
}

/* A paintable as a picture in the text, at the end. */
void preview_add_picture(Render *r, GtkWidget *picture)
{
  GtkTextIter end;

  preview_size_picture(picture, preview_content_width(r->p));
  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  gtk_text_view_add_child_at_anchor(r->p->view, picture, gtk_text_buffer_create_child_anchor(r->p->buffer, &end));
  g_ptr_array_add(r->p->pictures, picture);
}

gboolean preview_append_image(Render *r, const char *src, int width, int height, const char *href, const char *title)
{
  GdkPaintable *paintable = preview_image(r->p, r->dir, src);

  if (!paintable)
    return FALSE;
  if (width <= 0 && height > 0 && gdk_paintable_get_intrinsic_height(paintable) > 0)
    width = height * gdk_paintable_get_intrinsic_width(paintable) / gdk_paintable_get_intrinsic_height(paintable);
  preview_add_picture(r, preview_picture_new(r->p, paintable, width, href, title));
  g_object_unref(paintable);
  return TRUE;
}

/* Code blocks -------------------------------------------------------------------------------- */

/* The GtkSourceView language for a code block's info string (```c, ```bash, ...), or NULL. */
static GtkSourceLanguage *code_language(const char *lang)
{
  static const char *const aliases[][2] = {
    { "c++", "cpp" },  { "cxx", "cpp" },     { "hpp", "cpphdr" },    { "h", "chdr" },        { "bash", "sh" },
    { "shell", "sh" }, { "zsh", "sh" },      { "console", "sh" },    { "py", "python3" },    { "rs", "rust" },
    { "yml", "yaml" }, { "md", "markdown" }, { "make", "makefile" }, { "ts", "typescript" },
  };
  GtkSourceLanguageManager *languages = gtk_source_language_manager_get_default();
  GtkSourceLanguage *language;
  char *id, *name;

  if (!lang || !*lang)
    return NULL;
  id = g_ascii_strdown(lang, -1);
  for (gsize i = 0; i < G_N_ELEMENTS(aliases); i++)
    if (strcmp(id, aliases[i][0]) == 0)
      g_set_str(&id, aliases[i][1]);
  language = gtk_source_language_manager_get_language(languages, id);
  if (!language) {
    name = g_strconcat("file.", id, NULL);
    language = gtk_source_language_manager_guess_language(languages, name, NULL);
    g_free(name);
  }
  g_free(id);
  return language;
}

/* The preview's tag with the colors of a style scheme tag, made the first time; NULL when it sets
 * none of them. */
static GtkTextTag *color_tag(Preview *p, GtkTextTag *source)
{
  gboolean fg_set, weight_set, style_set;
  GdkRGBA *fg = NULL;
  int weight = 0, style = 0;
  char *key, *color;
  GtkTextTag *tag;

  g_object_get(source, "foreground-set", &fg_set, "weight-set", &weight_set, "style-set", &style_set, NULL);
  if (!fg_set && !weight_set && !style_set)
    return NULL;
  if (fg_set)
    g_object_get(source, "foreground-rgba", &fg, NULL);
  if (weight_set)
    g_object_get(source, "weight", &weight, NULL);
  if (style_set)
    g_object_get(source, "style", &style, NULL);
  color = fg ? gdk_rgba_to_string(fg) : g_strdup("");
  key = g_strdup_printf("%s|%d|%d", color, weight, style);
  tag = g_hash_table_lookup(p->colors, key);
  if (!tag) {
    tag = gtk_text_buffer_create_tag(p->buffer, NULL, NULL);
    if (fg)
      g_object_set(tag, "foreground-rgba", fg, NULL);
    if (weight_set)
      g_object_set(tag, "weight", weight, NULL);
    if (style_set)
      g_object_set(tag, "style", style, NULL);
    g_hash_table_insert(p->colors, g_steal_pointer(&key), tag);
  }
  g_free(key);
  g_free(color);
  if (fg)
    gdk_rgba_free(fg);
  return tag;
}

/* A part of a code block's text in one color: its characters, and its tags (the preview's, NULL-terminated). */
typedef struct {
  int length;
  GtkTextTag **tags;
} CodePiece;

static void code_piece_clear(gpointer data)
{
  g_free(((CodePiece *)data)->tags);
}

/* The colors of text (CodePiece): GtkSourceView highlights it in a buffer of its own. */
static GArray *color_code(Render *r, const char *text, GtkSourceLanguage *language)
{
  GArray *pieces = g_array_new(FALSE, FALSE, sizeof(CodePiece));
  GtkSourceBuffer *source;
  GtkTextIter at, end;

  g_array_set_clear_func(pieces, code_piece_clear);
  /* a buffer per language: changing a buffer's language builds its highlighting again, which a file that
   * alternates between two paid at every block */
  if (!r->colors)
    r->colors = g_hash_table_new_full(NULL, NULL, NULL, g_object_unref);
  source = g_hash_table_lookup(r->colors, language);
  if (!source) {
    source = gtk_source_buffer_new_with_language(language);
    gtk_source_buffer_set_style_scheme(source, editor_style_scheme(r->p->app));
    g_hash_table_insert(r->colors, language, source);
  }
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(source), text, -1);
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(source), &at, &end);
  gtk_source_buffer_ensure_highlight(source, &at, &end);
  while (!gtk_text_iter_equal(&at, &end)) {
    GtkTextIter next = at;
    gtk_text_iter_forward_to_tag_toggle(&next, NULL);
    GSList *tags = gtk_text_iter_get_tags(&at);
    GPtrArray *ours = g_ptr_array_new();
    for (GSList *each = tags; each; each = each->next) {
      GtkTextTag *tag = color_tag(r->p, each->data);
      if (tag)
        g_ptr_array_add(ours, tag);
    }
    g_ptr_array_add(ours, NULL);
    CodePiece piece = { gtk_text_iter_get_offset(&next) - gtk_text_iter_get_offset(&at),
                        (GtkTextTag **)g_ptr_array_free(ours, FALSE) };
    g_array_append_val(pieces, piece);
    g_slist_free(tags);
    at = next;
  }
  return pieces;
}

/* A code block's text, colored like the editor colors it. Its colors are kept for the next rendering: a preview
 * is rendered again when its width changes, and for each image that arrives. */
static void append_code(Render *r, const char *text, const char *lang)
{
  GtkSourceLanguage *language = code_language(lang);

  if (!language) {
    preview_append(r, text, -1);
    return;
  }
  char *key = g_strconcat(gtk_source_language_get_id(language), "\n", text, NULL);
  GArray *pieces = g_hash_table_lookup(r->code_seen, key);
  if (!pieces) {
    pieces = r->p->code ? g_hash_table_lookup(r->p->code, key) : NULL;
    pieces = pieces ? g_array_ref(pieces) : color_code(r, text, language);
    g_hash_table_insert(r->code_seen, g_steal_pointer(&key), pieces);
  }
  g_free(key);

  int start = preview_end_offset(r);
  preview_append(r, text, -1);
  for (guint i = 0; i < pieces->len; i++) {
    const CodePiece *piece = &g_array_index(pieces, CodePiece, i);
    GtkTextIter from, to;
    if (piece->tags[0]) {
      gtk_text_buffer_get_iter_at_offset(r->p->buffer, &from, start);
      gtk_text_buffer_get_iter_at_offset(r->p->buffer, &to, start + piece->length);
      for (GtkTextTag **tag = piece->tags; *tag; tag++)
        gtk_text_buffer_apply_tag(r->p->buffer, *tag, &from, &to);
    }
    start += piece->length;
  }
}

/* What the last rendering kept holds only for the same colors, fonts and size. */
static void keep_measured(Preview *p)
{
  PangoContext *context = gtk_widget_get_pango_context(GTK_WIDGET(p->view));
  GtkSourceStyleScheme *scheme = editor_style_scheme(p->app);
  char *font = pango_font_description_to_string(pango_context_get_font_description(context));
  char *now =
      g_strdup_printf("%s|%s|%s|%g|%u", scheme ? gtk_source_style_scheme_get_id(scheme) : "", font,
                      p->app->settings.font ? p->app->settings.font : "", p->scale, pango_context_get_serial(context));

  if (g_strcmp0(now, p->measured) != 0) {
    g_clear_pointer(&p->code, g_hash_table_unref);
    g_clear_pointer(&p->widths, g_hash_table_unref);
  }
  g_free(p->measured);
  p->measured = now;
  g_free(font);
}

/* A code block of a kind GitHub draws (a map, a 3D model, a diagram without mmdc): a line saying so
 * above its code. */
static void code_caption(Render *r)
{
  static const char *const kinds[][2] = {
    { "mermaid", N_("Mermaid diagram") },
    { "geojson", N_("GeoJSON map") },
    { "topojson", N_("TopoJSON map") },
    { "stl", N_("STL 3D model") },
  };

  for (gsize i = 0; r->lang && i < G_N_ELEMENTS(kinds); i++)
    if (g_ascii_strcasecmp(r->lang, kinds[i][0]) == 0) {
      int start = preview_end_offset(r);
      preview_append(r, _(kinds[i][1]), -1);
      if (i == 0 && !preview_can_draw_mermaid())
        preview_append(r, _(" (install mermaid-cli, mmdc, to see it drawn)"), -1);
      preview_append(r, "\n", 1);
      preview_tag(r, "caption", NULL, start);
    }
}

/* Math --------------------------------------------------------------------------------------- */

/* The tag that lowers a formula depth pixels: it is drawn on the baseline, its depth goes below it. */
static GtkTextTag *rise_tag(Preview *p, int depth)
{
  GtkTextTag *tag = g_hash_table_lookup(p->rises, GINT_TO_POINTER(depth));

  if (!tag) {
    tag = gtk_text_buffer_create_tag(p->buffer, NULL, "rise", -depth * PANGO_SCALE, NULL);
    g_hash_table_insert(p->rises, GINT_TO_POINTER(depth), tag);
  }
  return tag;
}

/* A TeX formula: inline on the text's baseline, or (display) centered on a line of its own. */
void preview_append_math(Render *r, const char *tex, gboolean display)
{
  double size = BODY_POINTS * r->p->scale * 96.0 / 72.0 * MATH_SCALE;
  int depth = 0, start;
  GdkPaintable *math;
  GtkTextIter end;

  if (r->heading)
    size *= preview_heading_scale(r->heading);
  if (display) /* a display formula is set larger, as TeX and GitHub do */
    size *= 1.2;
  math = preview_math_new(tex, display, size, &depth);
  if (!math)
    return;
  if (display)
    preview_begin_block(r);
  start = preview_end_offset(r);
  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  gtk_text_buffer_insert_paintable(r->p->buffer, &end, math);
  g_object_unref(math);
  if (depth > 0)
    preview_tag(r, NULL, rise_tag(r->p, depth), start);
  if (display) {
    preview_tag(r, "math-display", NULL, start);
    r->after_display = TRUE;
  }
}

/* Text after a display formula starts a new line. */
static void after_display(Render *r)
{
  if (r->after_display) {
    r->after_display = FALSE;
    preview_append(r, "\n", 1);
  }
}

/* Alerts ------------------------------------------------------------------------------------- */

/* A quote's first paragraph (from start) that begins with [!NOTE], [!TIP], ...: the marker becomes
 * the alert's title, in its color with its icon, and the quote is drawn in it. */
static void find_alert(Render *r, int start)
{
  static const char *const markers[] = { "[!NOTE]", "[!TIP]", "[!IMPORTANT]", "[!WARNING]", "[!CAUTION]" };
  static const char *const titles[] = { "\u2003 Note", "\u2003 Tip", "\u2003 Important", "\u2003 Warning",
                                        "\u2003 Caution" }; /* view.c draws the icon in the wide space */
  GtkTextBuffer *b = r->p->buffer;
  GtkTextIter from, to;
  char *text;

  gtk_text_buffer_get_iter_at_offset(b, &from, start);
  gtk_text_buffer_get_end_iter(b, &to);
  text = gtk_text_iter_get_text(&from, &to);
  for (int i = 0; i < (int)G_N_ELEMENTS(markers); i++) {
    int len = (int)strlen(markers[i]);
    if (g_ascii_strncasecmp(text, markers[i], len) != 0 || (text[len] && text[len] != ' '))
      continue;
    gboolean more = text[len] == ' ' && text[len + 1];
    char *title = g_strconcat(titles[i], more ? "\u2028" : "", NULL); /* the text goes on the next line */
    int removed = len + (text[len] == ' '), added = (int)g_utf8_strlen(title, -1), shift = added - removed;
    char name[16];

    to = from;
    gtk_text_iter_forward_chars(&to, removed);
    gtk_text_buffer_delete(b, &from, &to);
    gtk_text_buffer_insert(b, &from, title, -1);
    gtk_text_buffer_get_iter_at_offset(b, &from, start);
    gtk_text_buffer_get_iter_at_offset(b, &to, start + (int)g_utf8_strlen(titles[i], -1));
    g_snprintf(name, sizeof name, "alert%d", i + 1);
    gtk_text_buffer_apply_tag_by_name(b, "bold", &from, &to);
    gtk_text_buffer_apply_tag_by_name(b, name, &from, &to);
    for (guint l = 0; l < r->p->links->len; l++) { /* links and code after it moved */
      Link *link = &g_array_index(r->p->links, Link, l);
      if (link->start >= start) {
        link->start += shift;
        link->end += shift;
      }
    }
    for (guint c = 0; c < r->p->code_spans->len; c++) {
      CodeSpan *span = &g_array_index(r->p->code_spans, CodeSpan, c);
      if (span->start >= start) {
        span->start += shift;
        span->end += shift;
      }
    }
    for (guint d = 0; d < r->p->details->len; d++) {
      Details *details = &g_array_index(r->p->details, Details, d);
      for (int *offset = &details->summary; offset <= &details->end; offset++)
        if (*offset >= start)
          *offset += shift;
    }
    g_array_index(r->alerts, int, r->alerts->len - 1) = i + 1;
    g_free(title);
    break;
  }
  g_free(text);
}

/* Headings ----------------------------------------------------------------------------------- */

/* A heading's anchor as GitHub makes it: lower case, spaces to '-', punctuation left out; the
 * second "Usage" is "usage-1". */
void preview_add_anchor(Render *r, int start)
{
  GtkTextIter from, end;
  GString *slug = g_string_new(NULL);
  char *text;

  gtk_text_buffer_get_iter_at_offset(r->p->buffer, &from, start);
  gtk_text_buffer_get_end_iter(r->p->buffer, &end);
  text = gtk_text_iter_get_text(&from, &end);
  for (const char *c = text; *c; c = g_utf8_next_char(c)) {
    gunichar ch = g_utf8_get_char(c);
    if (ch == ' ')
      g_string_append_c(slug, '-');
    else if (g_unichar_isalnum(ch) || ch == '-' || ch == '_')
      g_string_append_unichar(slug, g_unichar_tolower(ch));
  }
  g_free(text);
  char *key = g_strdup(slug->str);
  for (int n = 1; g_hash_table_contains(r->p->anchors, key); n++) {
    g_free(key);
    key = g_strdup_printf("%s-%d", slug->str, n);
  }
  g_hash_table_insert(r->p->anchors, key, GINT_TO_POINTER(start));
  g_string_free(slug, TRUE);
}

/* md4c's callbacks --------------------------------------------------------------------------- */

/* The space after a list item's marker (from start to the end), widened so that the item's text starts where its
 * wrapped lines and next paragraphs do: the indent the marker hangs in. */
static void marker_space(Render *r, int start)
{
  GtkTextIter from, to;
  PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(r->p->view), NULL);
  PangoFontDescription *font =
      pango_font_description_copy(pango_context_get_font_description(pango_layout_get_context(layout)));
  int width;

  gtk_text_buffer_get_iter_at_offset(r->p->buffer, &from, start);
  gtk_text_buffer_get_end_iter(r->p->buffer, &to);
  char *marker = gtk_text_iter_get_text(&from, &to);
  char *markup = g_markup_printf_escaped(g_str_equal(marker, "\u2022") || g_str_equal(marker, "\u25e6") ||
                                                 g_str_equal(marker, "\u25aa")
                                             ? "<span size=\"130%%\">%s</span> "
                                             : "%s ",
                                         marker);
  pango_font_description_set_size(font, (int)(BODY_POINTS * r->p->scale * PANGO_SCALE));
  pango_layout_set_font_description(layout, font);
  pango_layout_set_markup(layout, markup, -1);
  pango_layout_get_size(layout, &width, NULL);
  /* in Pango's units: no rounding. Never below 0: a GtkTextTag refuses a negative letter-spacing (a
   * marker wider than the indent, as with a wide font, then just pushes the text on). */
  int widen = MAX(INDENT * PANGO_SCALE - width, 0);
  GtkTextTag *tag = g_hash_table_lookup(r->p->spacers, GINT_TO_POINTER(widen));
  if (!tag) {
    tag = gtk_text_buffer_create_tag(r->p->buffer, NULL, "letter-spacing", widen, NULL);
    g_hash_table_insert(r->p->spacers, GINT_TO_POINTER(widen), tag);
  }
  int space = preview_end_offset(r);
  preview_append(r, " ", 1);
  preview_tag(r, NULL, tag, space);
  pango_font_description_free(font);
  g_object_unref(layout);
  g_free(markup);
  g_free(marker);
}

static int enter_block(MD_BLOCKTYPE type, void *detail, void *data)
{
  Render *r = data;
  gboolean first_in_quote = r->quote_start;

  r->depth++;
  r->quote_start = FALSE;
  switch (type) {
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
      if (r->nlists < MAX_LEVEL) {
        r->lists[r->nlists] = type == MD_BLOCK_OL ? (int)((MD_BLOCK_OL_DETAIL *)detail)->start : 0;
        r->tight[r->nlists] =
            type == MD_BLOCK_OL ? ((MD_BLOCK_OL_DETAIL *)detail)->is_tight : ((MD_BLOCK_UL_DETAIL *)detail)->is_tight;
      }
      r->nlists++;
      r->level++;
      break;
    case MD_BLOCK_LI: {
      static const char *const bullets[] = { "•", "◦", "▪" };
      MD_BLOCK_LI_DETAIL *li = detail;
      int list = MIN(r->nlists, MAX_LEVEL) - 1;
      preview_begin_block(r);
      push_start(r);
      r->in_item_start = TRUE;
      r->in_item_p = FALSE;
      int marker = preview_end_offset(r);
      if (li->is_task) {
        preview_append(r, li->task_mark == ' ' ? "☐" : "☑", -1);
        /* the character stays, unseen, for copying and searching: view.c draws the box */
        preview_tag(r, "unseen", NULL, marker);
        preview_add_block(r, BLOCK_TASK, marker, r->level);
        g_array_index(r->p->blocks, Block, r->p->blocks->len - 1).alert = li->task_mark != ' ';
      } else if (list >= 0 && r->lists[list] > 0) {
        char *number = g_strdup_printf("%d.", r->lists[list]++);
        preview_append(r, number, -1);
        g_free(number);
      } else {
        preview_append(r, bullets[MAX(list, 0) % 3], -1);
        preview_tag(r, "bullet", NULL, marker);
      }
      marker_space(r, marker);
      break;
    }
    case MD_BLOCK_QUOTE: {
      int none = 0;
      preview_begin_block(r);
      push_start(r);
      r->level++;
      g_array_append_val(r->alerts, none);
      r->quote_start = TRUE;
      break;
    }
    case MD_BLOCK_CODE: {
      MD_BLOCK_CODE_DETAIL *code = detail;
      preview_begin_block(r);
      push_start(r);
      r->code = g_string_new(NULL);
      r->lang = preview_target(&code->lang);
      break;
    }
    case MD_BLOCK_HR: preview_add_rule(r); break;
    case MD_BLOCK_TABLE:
      preview_begin_block(r);
      preview_table_begin(r);
      break;
    case MD_BLOCK_TR:
      r->row++;
      r->cell = 0;
      break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
      if (r->table)
        preview_cell_begin(r, ((MD_BLOCK_TD_DETAIL *)detail)->align);
      break;
    case MD_BLOCK_HTML:
      r->html_block = TRUE;
      preview_begin_block(r);
      push_start(r);
      break;
    case MD_BLOCK_H:
      preview_begin_block(r);
      push_start(r);
      r->heading = (int)((MD_BLOCK_H_DETAIL *)detail)->level;
      break;
    case MD_BLOCK_P:
      r->alert_p = first_in_quote;
      if (r->in_item_start) {
        r->in_item_start = FALSE;
        r->in_item_p = TRUE;
      } else {
        preview_begin_block(r);
      }
      push_start(r);
      break;
    default: /* the document, a table's head and body */ break;
  }
  return 0;
}

static int leave_block(MD_BLOCKTYPE type, void *detail, void *data)
{
  Render *r = data;

  preview_html_close_inline(r);
  r->depth--;
  r->after_display = FALSE; /* the block's line break ends a display formula's line */
  switch (type) {
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
      r->nlists--;
      r->level--;
      if (r->nlists == 0) /* a list inside an item keeps the item's spacing */
        preview_tag_last_line(r, "gap");
      break;
    case MD_BLOCK_LI: {
      int start = pop_start(r);
      GtkTextIter end;
      gtk_text_buffer_get_end_iter(r->p->buffer, &end);
      if (gtk_text_iter_backward_char(&end) && gtk_text_iter_get_char(&end) != '\n')
        preview_append(r, "\n", 1);

      GtkTextIter from, to;
      gtk_text_buffer_get_iter_at_offset(r->p->buffer, &from, start);
      to = from;
      gtk_text_iter_forward_to_line_end(&to);
      if (!gtk_text_iter_is_end(&to))
        gtk_text_iter_forward_char(&to);

      char name[16];
      g_snprintf(name, sizeof name, "li%d", MIN(MAX(r->level, 1), MAX_LEVEL)); /* its marker where the list is */
      gtk_text_buffer_apply_tag_by_name(r->p->buffer, name, &from, &to);

      gboolean tight = r->nlists > 0 && r->tight[MIN(r->nlists, MAX_LEVEL) - 1];
      preview_tag_last_line(r, tight ? "tight" : "gap");
      r->in_item_start = FALSE;
      r->in_item_p = FALSE;
      break;
    }
    case MD_BLOCK_QUOTE:
      preview_begin_block(r);
      int start = pop_start(r), alert = 0;
      if (r->alerts->len) {
        alert = g_array_index(r->alerts, int, r->alerts->len - 1);
        g_array_set_size(r->alerts, r->alerts->len - 1);
      }
      if (!alert) /* an alert's text keeps the text's color */
        preview_tag(r, "quote", NULL, start);
      preview_add_block(r, BLOCK_QUOTE, start, preview_content_level(r) - 1); /* the bar left of its text */
      g_array_index(r->p->blocks, Block, r->p->blocks->len - 1).alert = alert;
      r->level--;
      preview_tag_last_line(r, "gap");
      break;
    case MD_BLOCK_CODE: {
      int start = pop_start(r);
      if (r->lang && g_ascii_strcasecmp(r->lang, "math") == 0) { /* ```math: a display formula */
        preview_append_math(r, r->code->str, TRUE);
        g_string_free(r->code, TRUE);
        g_clear_pointer(&r->lang, g_free);
        r->code = NULL;
        r->after_display = FALSE;
        preview_end_paragraph(r, start, "gap");
        break;
      }
      if (r->lang && g_ascii_strcasecmp(r->lang, "mermaid") == 0) { /* drawn by mmdc, when it is there */
        GdkPaintable *diagram = preview_mermaid(r->p, r->code->str);
        if (diagram) {
          preview_add_picture(
              r, preview_picture_new(r->p, diagram, gdk_paintable_get_intrinsic_width(diagram) / 2, NULL, NULL));
          g_object_unref(diagram);
          g_string_free(r->code, TRUE);
          g_clear_pointer(&r->lang, g_free);
          r->code = NULL;
          preview_end_paragraph(r, start, "gap");
          preview_tag(r, "center", NULL, start);
          break;
        }
      }
      code_caption(r);
      if (r->code->len && r->code->str[r->code->len - 1] == '\n')
        g_string_truncate(r->code, r->code->len - 1);
      append_code(r, r->code->str, r->lang);
      g_string_free(r->code, TRUE);
      g_clear_pointer(&r->lang, g_free);
      r->code = NULL;
      preview_end_code_box(r, start);
      break;
    }
    case MD_BLOCK_H: {
      int start = pop_start(r);
      char name[4];
      r->heading = 0;
      preview_add_anchor(r, start);
      preview_end_paragraph(r, start, NULL);
      unsigned level = MIN(((MD_BLOCK_H_DETAIL *)detail)->level, 6u);
      g_snprintf(name, sizeof name, "h%u", level);
      preview_tag(r, name, NULL, start);
      if (level <= 2)
        preview_add_block(r, BLOCK_RULE, start, MIN(r->level, MAX_LEVEL));
      break;
    }
    case MD_BLOCK_P: {
      int start = pop_start(r);
      if (r->alert_p) {
        r->alert_p = FALSE;
        find_alert(r, start);
      }
      if (r->in_item_p) {
        r->in_item_p = FALSE;
        preview_append(r, "\n", 1);
        if (r->nlists > 0 && !r->tight[MIN(r->nlists, MAX_LEVEL) - 1]) /* a loose list's paragraphs are apart */
          preview_tag_last_line(r, "gap");
      } else if (r->nlists > 0) {
        gboolean in_tight = r->tight[MIN(r->nlists, MAX_LEVEL) - 1];
        preview_end_paragraph(r, start, in_tight ? "tight" : "gap");
      } else {
        preview_end_paragraph(r, start, "gap");
      }
      break;
    }
    case MD_BLOCK_HTML: {
      int start = pop_start(r);
      r->html_block = FALSE;
      if (preview_end_offset(r) > start && !preview_at_line_start(r)) /* not only tags */
        preview_end_paragraph(r, start, "gap");
      break;
    }
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
      if (r->in_cell)
        preview_cell_end(r, type == MD_BLOCK_TH);
      break;
    case MD_BLOCK_TABLE:
      preview_table_end(r); /* its rows end with their line breaks */
      preview_tag_last_line(r, "table-gap");
      break;
    default: break;
  }
  return 0;
}

static int enter_span(MD_SPANTYPE type, void *detail, void *data)
{
  Render *r = data;

  if (r->in_cell) {
    preview_cell_span(r, type, detail);
    return 0;
  }
  if (type == MD_SPAN_LATEXMATH || type == MD_SPAN_LATEXMATH_DISPLAY)
    r->math = g_string_new(NULL);
  else
    after_display(r);
  push_start(r);
  if (type == MD_SPAN_CODE)
    preview_append(r, "\u2009", -1); /* a thin space: the pill's edge, inside it, so the text keeps its spaces */
  if (type == MD_SPAN_A) {
    MD_SPAN_A_DETAIL *a = detail;
    g_ptr_array_add(r->hrefs, preview_target(&a->href));
    g_ptr_array_add(r->titles, a->title.size ? preview_target(&a->title) : NULL);
  } else if (type == MD_SPAN_IMG) {
    MD_SPAN_IMG_DETAIL *img = detail;
    char *src = preview_target(&img->src), *title = img->title.size ? preview_target(&img->title) : NULL;
    const char *href = r->hrefs->len ? g_ptr_array_index(r->hrefs, r->hrefs->len - 1) : NULL;
    gboolean shown = !r->hidden && preview_append_image(r, src, 0, 0, href, title);
    g_array_append_val(r->images, shown);
    r->hidden += shown;
    g_free(title);
    g_free(src);
  }
  return 0;
}

static int leave_span(MD_SPANTYPE type, void *detail G_GNUC_UNUSED, void *data)
{
  Render *r = data;

  if (r->in_cell) {
    preview_cell_span_end(r);
    return 0;
  }
  int start = pop_start(r);

  switch (type) {
    case MD_SPAN_EM: preview_tag(r, "italic", NULL, start); break;
    case MD_SPAN_STRONG: preview_tag(r, "bold", NULL, start); break;
    case MD_SPAN_DEL: preview_tag(r, "strike", NULL, start); break;
    case MD_SPAN_U: preview_tag(r, "underline", NULL, start); break;
    case MD_SPAN_LATEXMATH:
    case MD_SPAN_LATEXMATH_DISPLAY:
      if (r->math && !r->hidden)
        preview_append_math(r, r->math->str, type == MD_SPAN_LATEXMATH_DISPLAY);
      if (r->math)
        g_string_free(r->math, TRUE);
      r->math = NULL;
      break;
    case MD_SPAN_CODE:
      preview_append(r, "\u2009", -1);
      preview_add_code_span(r, start);
      break;
    case MD_SPAN_A: {
      char *url = r->hrefs->len ? g_ptr_array_steal_index(r->hrefs, r->hrefs->len - 1) : NULL;
      char *title = r->titles->len ? g_ptr_array_steal_index(r->titles, r->titles->len - 1) : NULL;
      if (url && preview_end_offset(r) > start) {
        preview_add_link(r, start, url, title);
      } else {
        g_free(url);
        g_free(title);
      }
      break;
    }
    case MD_SPAN_IMG: {
      gboolean shown = r->images->len && g_array_index(r->images, gboolean, r->images->len - 1);
      if (r->images->len)
        g_array_set_size(r->images, r->images->len - 1);
      r->hidden -= shown;
      if (!shown)
        preview_tag(r, "dim", NULL, start); /* its alt text */
      break;
    }
    default: break;
  }
  return 0;
}

static int on_text(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *data)
{
  Render *r = data;

  if (r->in_item_start)
    r->in_item_start = FALSE;

  if (r->code) {
    g_string_append_len(r->code, text, size);
    return 0;
  }
  if (r->in_cell) {
    preview_cell_text(r, type, text, size);
    return 0;
  }
  if (r->math) {
    g_string_append_len(r->math, type == MD_TEXT_SOFTBR || type == MD_TEXT_BR ? " " : text,
                        type == MD_TEXT_SOFTBR || type == MD_TEXT_BR ? 1 : size);
    return 0;
  }
  if (r->hidden)
    return 0;
  if (r->html_carry && type != MD_TEXT_HTML) { /* inside a tag md4c gave line by line */
    g_string_append_c(r->html_carry, ' ');
    if (type != MD_TEXT_SOFTBR && type != MD_TEXT_BR)
      g_string_append_len(r->html_carry, text, size);
    return 0;
  }
  if (r->in_comment && type != MD_TEXT_HTML)
    return 0;
  if (r->after_display) { /* the text after a display formula: on the next line, without its spaces */
    if (type == MD_TEXT_SOFTBR || type == MD_TEXT_BR)
      return 0;
    while (size && g_ascii_isspace(*text)) {
      text++;
      size--;
    }
    if (!size)
      return 0;
    after_display(r);
  }
  if (r->after_break && type == MD_TEXT_NORMAL) { /* the spaces that start the line after a <br> */
    while (size && *text == ' ') {
      text++;
      size--;
    }
    if (!size)
      return 0;
  }
  if (type != MD_TEXT_HTML && type != MD_TEXT_SOFTBR)
    r->after_break = FALSE;
  switch (type) {
    case MD_TEXT_NULLCHAR: preview_append(r, "\uFFFD", -1); break;
    case MD_TEXT_BR: preview_append(r, "\u2028", -1); break; /* a line break inside the paragraph */
    case MD_TEXT_SOFTBR:
      if (!r->after_break) /* "a<br>\nb": b starts the next line */
        preview_append(r, " ", 1);
      break;
    case MD_TEXT_ENTITY: append_entity(r, text, size); break;
    case MD_TEXT_HTML: preview_html(r, text, size, r->html_block); break;
    case MD_TEXT_NORMAL: preview_append_text(r, text, size); break;
    default: preview_append(r, text, size); break;
  }
  return 0;
}

/* md4c 0.6 added alerts and footnotes to its GitHub dialect: the preview does both itself (find_alert, its
 * footnotes), from the text md4c gives without them. */
#ifndef MD_FLAG_ADMONITIONS
#define MD_FLAG_ADMONITIONS 0
#endif
#ifndef MD_FLAG_FOOTNOTES
#define MD_FLAG_FOOTNOTES 0
#endif
#define PARSER_FLAGS ((MD_DIALECT_GITHUB | MD_FLAG_LATEXMATHSPANS) & ~(MD_FLAG_ADMONITIONS | MD_FLAG_FOOTNOTES))

void preview_render(Preview *p)
{
  MD_PARSER parser = { 0, PARSER_FLAGS, enter_block, leave_block, enter_span, leave_span, on_text, NULL, NULL };
  Render r = { .p = p };
  char *text = NULL;
  gsize len = 0;
  GError *error = NULL;
  GtkTextIter start, end;

  g_object_set(gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(p->buffer), "base"), "size-points",
               BODY_POINTS * p->scale, NULL);
  if (p->image) {
    preview_render_image(p);
    return;
  }
  r.dir = g_strdup(p->dir);
  r.starts = g_array_new(FALSE, FALSE, sizeof(int));
  r.images = g_array_new(FALSE, FALSE, sizeof(gboolean));
  r.hrefs = g_ptr_array_new_with_free_func(g_free);
  r.titles = g_ptr_array_new_with_free_func(g_free);
  r.alerts = g_array_new(FALSE, FALSE, sizeof(int));
  r.html_open = g_array_new(FALSE, FALSE, sizeof(HtmlOpen));
  r.code_seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_array_unref);
  r.widths_seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  keep_measured(p);
  if (p->text ? (text = g_strdup(p->text), len = strlen(text), TRUE)
              : g_file_get_contents(p->path, &text, &len, &error)) {
    char *notes = preview_footnotes(text);
    if (notes) {
      g_free(text);
      text = notes;
      len = strlen(text);
    }
    md_parse(text, (MD_SIZE)len, &parser, &r);
    preview_html_finish(&r);
  } else {
    preview_append(&r, error->message, -1);
    preview_tag(&r, "error", NULL, 0);
    g_error_free(error);
  }
  if (r.code)
    g_string_free(r.code, TRUE);
  g_free(r.lang);
  g_clear_pointer(&r.colors, g_hash_table_unref);
  g_free(text);
  g_free(r.dir);
  g_array_free(r.starts, TRUE);
  g_array_free(r.images, TRUE);
  g_ptr_array_free(r.hrefs, TRUE);
  g_ptr_array_free(r.titles, TRUE);
  g_array_free(r.alerts, TRUE);
  g_array_free(r.html_open, TRUE);
  if (r.cell_styles)
    g_array_free(r.cell_styles, TRUE);
  if (r.html_carry)
    g_string_free(r.html_carry, TRUE);
  if (r.math)
    g_string_free(r.math, TRUE);
  if (r.table)
    preview_table_free(r.table);
  g_clear_pointer(&p->code, g_hash_table_unref);
  p->code = r.code_seen;
  g_clear_pointer(&p->widths, g_hash_table_unref);
  p->widths = r.widths_seen;
  tag_code_spans(p);
  gtk_text_buffer_get_bounds(p->buffer, &start, &end);
  gtk_text_buffer_apply_tag_by_name(p->buffer, "base", &start, &end);
  for (guint i = 0; i < p->details->len; i++)
    preview_show_details(p, &g_array_index(p->details, Details, i));
}
