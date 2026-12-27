/*
 * VTE's API on Windows (see vte-win32.h): a terminal drawn from libvterm's screen, its program in a
 * pseudo console (ConPTY). A thread reads what the console writes and the main loop gives it to
 * libvterm; keys go through libvterm's keyboard to the console.
 */
#include <gtk/gtk.h>
#ifdef G_OS_WIN32

#include "platform/vte-win32.h"
#include "platform/win32.h"

#include <math.h>
#include <string.h>
#include <vterm.h>
#include <windows.h>

struct _VteRegex {
  GRegex *regex;
  int refs;
};

/* A cell as it is kept and drawn: one character (combining ones are left out). */
typedef struct {
  gunichar ch;    /* 0: blank */
  guint32 fg, bg; /* COLOR_DEFAULT, COLOR_INDEX | n (the theme's 16), else 0xRRGGBB */
  guint8 width;   /* 1, 2 for a wide character, 0 for the cell after one */
  guint8 attrs;
} Cell;

#define COLOR_DEFAULT 0x01000000u
#define COLOR_INDEX 0x02000000u
enum { ATTR_BOLD = 1, ATTR_ITALIC = 2, ATTR_UNDERLINE = 4, ATTR_REVERSE = 8, ATTR_STRIKE = 16, ATTR_CONCEAL = 32 };

/* A line of the scrollback: its trailing blanks are left out. */
typedef struct {
  int len;
  Cell cells[];
} Line;

/* The program's pseudo console. The reader thread holds a reference; term is only touched on the
 * main thread and is NULL once the terminal let go of it. */
typedef struct {
  GMutex lock;
  GByteArray *pending; /* read, not given to libvterm yet (under lock) */
  gboolean scheduled;  /* an idle callback will take pending (under lock) */
  gboolean eof;        /* the console closed its output (under lock) */
  gboolean eof_seen, exited;
  int status;
  HPCON pc;
  HANDLE in, out, process;
  DWORD pid;
  VteTerminal *term;
} Pty;

struct _VteTerminal {
  GtkWidget parent;
  VTerm *vt;
  VTermScreen *screen;
  VTermState *state;
  int rows, cols;
  double cw, ch, ascent;                 /* a cell's size in pixels, and the text's baseline in it */
  PangoFontDescription *font, *fonts[4]; /* fonts: regular, bold, italic, bold italic (scaled) */
  double scale;
  GdkRGBA fg, bg, palette[16];
  gboolean clear_background;

  Line **lines; /* the scrollback, a ring of cap lines from start (oldest), len of them used */
  int cap, start, len, max_lines;
  int offset; /* lines scrolled back from the bottom */
  double scroll_rest;

  VTermPos cursor;
  gboolean cursor_visible, altscreen, focused;
  int cursor_shape, mouse_mode;

  /* the selection, in rows of the screen (negative: the scrollback, -1 the newest line) */
  gboolean selecting, has_selection;
  VTermPos sel_anchor, sel_end;
  double press_x, press_y;

  Pty *pty;
  gboolean cmd;       /* the program is cmd.exe: see feed_child() */
  gboolean no_ctrl_u; /* cmd or PowerShell: Ctrl+U does not empty the line there */
  char *cwd;          /* what the shell said its folder is (OSC 7 or 9;9) */
  GString *osc;       /* an OSC being read */

  GtkIMContext *im;
  GMenuModel *menu_model; /* the right-click menu's */
  GtkWidget *menu;        /* that menu while it shows: made on the click, as VTE does */
  GPtrArray *regexes;
  GPtrArray *cursor_names;
  guint blink_id;     /* the cursor's blinking, while the terminal has the focus */
  gboolean blink_off; /* the cursor is in its hidden half */
  gint64 blink_since; /* when it last moved or the focus came: blinking stops a while after */
};

G_DEFINE_FINAL_TYPE(VteTerminal, vte_terminal, GTK_TYPE_WIDGET)

enum { CHILD_EXITED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void pty_write(VteTerminal *term, const char *data, gsize len);

/* The scrollback ----------------------------------------------------------------------------------- */

static Line *nth_line(VteTerminal *term, int i)
{
  return term->lines[(term->start + i) % term->cap];
}

static void clear_scrollback(VteTerminal *term)
{
  for (int i = 0; i < term->len; i++)
    g_free(nth_line(term, i));
  term->start = term->len = 0;
  term->offset = 0;
}

static guint32 pack_color(VteTerminal *term, VTermColor color, gboolean fg)
{
  if (fg ? VTERM_COLOR_IS_DEFAULT_FG(&color) : VTERM_COLOR_IS_DEFAULT_BG(&color))
    return COLOR_DEFAULT;
  if (VTERM_COLOR_IS_INDEXED(&color)) {
    if (color.indexed.idx < 16)
      return COLOR_INDEX | color.indexed.idx;
    vterm_screen_convert_color_to_rgb(term->screen, &color);
  }
  return (guint32)color.rgb.red << 16 | (guint32)color.rgb.green << 8 | color.rgb.blue;
}

static void pack_cell(VteTerminal *term, const VTermScreenCell *in, Cell *out)
{
  out->width = in->chars[0] == (uint32_t)-1 ? 0 : (guint8)in->width;
  out->ch = in->chars[0] == (uint32_t)-1 ? 0 : in->chars[0];
  out->fg = pack_color(term, in->fg, TRUE);
  out->bg = pack_color(term, in->bg, FALSE);
  out->attrs = (in->attrs.bold ? ATTR_BOLD : 0) | (in->attrs.italic ? ATTR_ITALIC : 0) |
               (in->attrs.underline ? ATTR_UNDERLINE : 0) | (in->attrs.reverse ? ATTR_REVERSE : 0) |
               (in->attrs.strike ? ATTR_STRIKE : 0) | (in->attrs.conceal ? ATTR_CONCEAL : 0);
}

static gboolean blank(const Cell *c)
{
  return (c->ch == 0 || c->ch == ' ') && c->bg == COLOR_DEFAULT && !(c->attrs & (ATTR_REVERSE | ATTR_UNDERLINE));
}

static int sb_pushline(int cols, const VTermScreenCell *cells, void *user)
{
  VteTerminal *term = user;
  Cell *packed = g_newa(Cell, cols);
  int len = cols;

  for (int i = 0; i < cols; i++)
    pack_cell(term, &cells[i], &packed[i]);
  while (len > 0 && blank(&packed[len - 1]))
    len--;
  Line *line = g_malloc(sizeof(Line) + sizeof(Cell) * (gsize)len);
  line->len = len;
  memcpy(line->cells, packed, sizeof(Cell) * (gsize)len);

  if (term->len == term->max_lines) { /* full: the oldest goes */
    g_free(nth_line(term, 0));
    term->start = (term->start + 1) % term->cap;
    term->len--;
  } else if (term->len == term->cap) {
    int cap = MIN(MAX(term->cap * 2, 256), term->max_lines);
    Line **lines = g_new(Line *, cap);
    for (int i = 0; i < term->len; i++)
      lines[i] = nth_line(term, i);
    g_free(term->lines);
    term->lines = lines;
    term->cap = cap;
    term->start = 0;
  }
  term->lines[(term->start + term->len) % term->cap] = line;
  term->len++;
  if (term->offset > 0) /* scrolled back: the same lines stay in view */
    term->offset = MIN(term->offset + 1, term->len);
  term->sel_anchor.row--;
  term->sel_end.row--;
  return 1;
}

static int sb_popline(int cols, VTermScreenCell *cells, void *user)
{
  VteTerminal *term = user;

  if (term->len == 0)
    return 0;
  Line *line = nth_line(term, term->len - 1);
  for (int i = 0; i < cols; i++) {
    VTermScreenCell *c = &cells[i];
    memset(c, 0, sizeof *c);
    c->width = 1;
    vterm_color_indexed(&c->fg, 7);
    c->fg.type = VTERM_COLOR_DEFAULT_FG | VTERM_COLOR_INDEXED;
    vterm_color_indexed(&c->bg, 0);
    c->bg.type = VTERM_COLOR_DEFAULT_BG | VTERM_COLOR_INDEXED;
    if (i < line->len) {
      const Cell *s = &line->cells[i];
      c->chars[0] = s->width == 0 ? (uint32_t)-1 : s->ch;
      c->width = s->width ? (char)s->width : 1;
      c->attrs.bold = !!(s->attrs & ATTR_BOLD);
      c->attrs.italic = !!(s->attrs & ATTR_ITALIC);
      c->attrs.underline = !!(s->attrs & ATTR_UNDERLINE);
      c->attrs.reverse = !!(s->attrs & ATTR_REVERSE);
      c->attrs.strike = !!(s->attrs & ATTR_STRIKE);
      if (s->fg & COLOR_INDEX)
        vterm_color_indexed(&c->fg, (uint8_t)(s->fg & 0xff));
      else if (!(s->fg & COLOR_DEFAULT))
        vterm_color_rgb(&c->fg, s->fg >> 16 & 0xff, s->fg >> 8 & 0xff, s->fg & 0xff);
      if (s->bg & COLOR_INDEX)
        vterm_color_indexed(&c->bg, (uint8_t)(s->bg & 0xff));
      else if (!(s->bg & COLOR_DEFAULT))
        vterm_color_rgb(&c->bg, s->bg >> 16 & 0xff, s->bg >> 8 & 0xff, s->bg & 0xff);
    }
  }
  g_free(line);
  term->len--;
  term->offset = MIN(term->offset, term->len);
  term->sel_anchor.row++;
  term->sel_end.row++;
  return 1;
}

static int sb_clear(void *user)
{
  clear_scrollback(user);
  return 1;
}

/* Row r of the screen (negative: the scrollback) into out, cols cells. */
static void get_row(VteTerminal *term, int r, Cell *out)
{
  if (r >= 0) {
    for (int c = 0; c < term->cols; c++) {
      VTermScreenCell cell;
      vterm_screen_get_cell(term->screen, (VTermPos){ .row = r, .col = c }, &cell);
      pack_cell(term, &cell, &out[c]);
    }
    return;
  }
  const Line *line = -r <= term->len ? nth_line(term, term->len + r) : NULL;
  int n = line ? MIN(line->len, term->cols) : 0;
  if (n)
    memcpy(out, line->cells, sizeof(Cell) * (gsize)n);
  for (int c = n; c < term->cols; c++)
    out[c] = (Cell){ .ch = 0, .fg = COLOR_DEFAULT, .bg = COLOR_DEFAULT, .width = 1 };
}

/* Row r's text (blanks at its end left out); offsets[c] is where column c starts in it. */
static char *row_text(VteTerminal *term, int r, int *offsets)
{
  Cell *cells = g_newa(Cell, term->cols);
  GString *s = g_string_new(NULL);
  gsize keep = 0;

  get_row(term, r, cells);
  for (int c = 0; c < term->cols; c++) {
    if (offsets)
      offsets[c] = (int)s->len;
    if (cells[c].width == 0)
      continue;
    g_string_append_unichar(s, cells[c].ch ? cells[c].ch : ' ');
    if (cells[c].ch && cells[c].ch != ' ')
      keep = s->len;
  }
  if (offsets)
    offsets[term->cols] = (int)s->len;
  g_string_truncate(s, keep);
  return g_string_free(s, FALSE);
}

/* Whether row r runs to the last column, so that its text goes on in the next row: a long line the
 * terminal wrapped. ConPTY writes such a line again as rows of their own, so that is all there is to
 * go by (a line exactly as wide as the terminal reads as one with the next too, as in other terminals). */
static gboolean row_full(VteTerminal *term, int r)
{
  Cell *cells = g_newa(Cell, term->cols);
  const Cell *last;

  get_row(term, r, cells);
  last = &cells[term->cols - 1];
  if (last->width == 0 && term->cols > 1) /* the right half of a wide character */
    last = &cells[term->cols - 2];
  return last->ch && last->ch != ' ';
}

/* libvterm ---------------------------------------------------------------------------------------- */

static int on_damage(VTermRect rect G_GNUC_UNUSED, void *user)
{
  gtk_widget_queue_draw(user);
  return 1;
}

/* The cursor blinks as GTK's text fields do (gtk-cursor-blink, -blink-time, -blink-timeout): from the
 * focus or its last move, for a while, then it stays shown. */
static gboolean blink_tick(gpointer data)
{
  VteTerminal *term = data;
  int timeout = 10;

  g_object_get(gtk_widget_get_settings(GTK_WIDGET(term)), "gtk-cursor-blink-timeout", &timeout, NULL);
  if (g_get_monotonic_time() - term->blink_since > (gint64)timeout * G_USEC_PER_SEC && !term->blink_off) {
    term->blink_id = 0;
    return G_SOURCE_REMOVE;
  }
  term->blink_off = !term->blink_off;
  gtk_widget_queue_draw(GTK_WIDGET(term));
  return G_SOURCE_CONTINUE;
}

static void blink_restart(VteTerminal *term)
{
  GtkSettings *settings = gtk_widget_get_settings(GTK_WIDGET(term));
  gboolean blink = TRUE;
  int time = 1200;

  g_object_get(settings, "gtk-cursor-blink", &blink, "gtk-cursor-blink-time", &time, NULL);
  term->blink_since = g_get_monotonic_time();
  if (term->blink_off) {
    term->blink_off = FALSE;
    gtk_widget_queue_draw(GTK_WIDGET(term));
  }
  if (term->blink_id && (!blink || !term->focused))
    g_clear_handle_id(&term->blink_id, g_source_remove);
  else if (!term->blink_id && blink && term->focused && time > 0)
    term->blink_id = g_timeout_add(MAX(time / 2, 50), blink_tick, term);
}

static int on_movecursor(VTermPos pos, VTermPos old G_GNUC_UNUSED, int visible G_GNUC_UNUSED, void *user)
{
  VteTerminal *term = user;

  term->cursor = pos;
  blink_restart(term);
  gtk_widget_queue_draw(user);
  return 1;
}

static int on_termprop(VTermProp prop, VTermValue *val, void *user)
{
  VteTerminal *term = user;

  switch (prop) {
    case VTERM_PROP_CURSORVISIBLE: term->cursor_visible = val->boolean; break;
    case VTERM_PROP_ALTSCREEN: term->altscreen = val->boolean; break;
    case VTERM_PROP_CURSORSHAPE: term->cursor_shape = val->number; break;
    case VTERM_PROP_MOUSE: term->mouse_mode = val->number; break;
    default: return 0;
  }
  gtk_widget_queue_draw(user);
  return 1;
}

static int on_bell(void *user G_GNUC_UNUSED)
{
  return 1;
}

static const VTermScreenCallbacks screen_callbacks = {
  .damage = on_damage,
  .movecursor = on_movecursor,
  .settermprop = on_termprop,
  .bell = on_bell,
  .sb_pushline = sb_pushline,
  .sb_popline = sb_popline,
  .sb_clear = sb_clear,
};

/* OSC 7 (file://host/path) and Windows Terminal's OSC 9;9 ("path"): the shell's folder. */
static int on_osc(int command, VTermStringFragment frag, void *user)
{
  VteTerminal *term = user;

  if (command != 7 && command != 9)
    return 0;
  if (frag.initial)
    g_string_truncate(term->osc, 0);
  g_string_append_len(term->osc, frag.str, (gssize)frag.len);
  if (!frag.final)
    return 1;
  char *dir = NULL;
  if (command == 7)
    dir = g_filename_from_uri(term->osc->str, NULL, NULL);
  else if (g_str_has_prefix(term->osc->str, "9;")) {
    const char *path = term->osc->str + 2;
    gsize n = strlen(path);
    if (n >= 2 && path[0] == '"' && path[n - 1] == '"')
      dir = g_strndup(path + 1, n - 2);
    else
      dir = g_strdup(path);
    dir = win32_slashes(dir);
  }
  if (dir && *dir) {
    g_free(term->cwd);
    term->cwd = dir;
  } else
    g_free(dir);
  return 1;
}

static const VTermStateFallbacks fallbacks = { .osc = on_osc };

/* What libvterm answers or sends for a key goes to the program. */
static void on_output(const char *s, size_t len, void *user)
{
  pty_write(user, s, len);
}

void vte_terminal_feed(VteTerminal *term, const char *data, gssize length)
{
  vterm_input_write(term->vt, data, length < 0 ? strlen(data) : (gsize)length);
}

static VTermColor vterm_rgb(const GdkRGBA *c)
{
  VTermColor color;
  vterm_color_rgb(&color, (uint8_t)(c->red * 255 + 0.5), (uint8_t)(c->green * 255 + 0.5),
                  (uint8_t)(c->blue * 255 + 0.5));
  return color;
}

static void apply_colors(VteTerminal *term)
{
  VTermColor fg = vterm_rgb(&term->fg), bg = vterm_rgb(&term->bg);

  vterm_state_set_default_colors(term->state, &fg, &bg);
  for (int i = 0; i < 16; i++) {
    VTermColor c = vterm_rgb(&term->palette[i]);
    vterm_state_set_palette_color(term->state, i, &c);
  }
}

void vte_terminal_reset(VteTerminal *term, gboolean clear_tabstops G_GNUC_UNUSED, gboolean clear_history)
{
  vterm_screen_reset(term->screen, 1);
  apply_colors(term);
  if (clear_history)
    clear_scrollback(term);
  term->has_selection = FALSE;
  gtk_widget_queue_draw(GTK_WIDGET(term));
}

void vte_terminal_get_cursor_position(VteTerminal *term, glong *column, glong *row)
{
  VTermPos pos;

  vterm_state_get_cursorpos(term->state, &pos);
  if (column)
    *column = pos.col;
  if (row)
    *row = pos.row;
}

/* Look ----------------------------------------------------------------------------------------------- */

static void update_fonts(VteTerminal *term)
{
  PangoFontDescription *base =
      term->font ? pango_font_description_copy(term->font) : pango_font_description_from_string("monospace 10");
  int size = pango_font_description_get_size(base);

  if (size <= 0)
    size = 10 * PANGO_SCALE;
  if (pango_font_description_get_size_is_absolute(base))
    pango_font_description_set_absolute_size(base, size * term->scale);
  else
    pango_font_description_set_size(base, (int)(size * term->scale));
  for (int i = 0; i < 4; i++) {
    if (term->fonts[i])
      pango_font_description_free(term->fonts[i]);
    term->fonts[i] = pango_font_description_copy(base);
    pango_font_description_set_weight(term->fonts[i], i & 1 ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
    pango_font_description_set_style(term->fonts[i], i & 2 ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL);
  }

  PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(term), "MMMMMMMMMMMMMMMMMMMM");
  PangoRectangle logical;
  pango_layout_set_font_description(layout, term->fonts[0]);
  pango_layout_get_extents(layout, NULL, &logical);
  term->cw = MAX(1.0, pango_units_to_double(logical.width) / 20.0);
  term->ch = MAX(1.0, ceil(pango_units_to_double(logical.height)));
  term->ascent = pango_units_to_double(pango_layout_get_baseline(layout));
  g_object_unref(layout);
  pango_font_description_free(base);
  gtk_widget_queue_resize(GTK_WIDGET(term));
}

void vte_terminal_set_font(VteTerminal *term, const PangoFontDescription *font_desc)
{
  if (term->font)
    pango_font_description_free(term->font);
  term->font = font_desc ? pango_font_description_copy(font_desc) : NULL;
  update_fonts(term);
}

glong vte_terminal_get_column_count(VteTerminal *term)
{
  return term->cols;
}

void vte_terminal_set_font_scale(VteTerminal *term, double scale)
{
  term->scale = scale > 0 ? scale : 1.0;
  update_fonts(term);
}

void vte_terminal_set_colors(VteTerminal *term, const GdkRGBA *foreground, const GdkRGBA *background,
                             const GdkRGBA *palette, gsize palette_size)
{
  if (foreground)
    term->fg = *foreground;
  if (background)
    term->bg = *background;
  for (gsize i = 0; palette && i < MIN(palette_size, 16); i++)
    term->palette[i] = palette[i];
  apply_colors(term);
  gtk_widget_queue_draw(GTK_WIDGET(term));
}

void vte_terminal_set_scrollback_lines(VteTerminal *term, glong lines)
{
  term->max_lines = (int)CLAMP(lines, 0, 1000000);
  while (term->len > term->max_lines) {
    g_free(nth_line(term, 0));
    term->start = (term->start + 1) % term->cap;
    term->len--;
  }
  if (term->max_lines == 0)
    term->max_lines = 1;
}

void vte_terminal_set_mouse_autohide(VteTerminal *term G_GNUC_UNUSED, gboolean setting G_GNUC_UNUSED)
{
}

void vte_terminal_set_clear_background(VteTerminal *term, gboolean setting)
{
  term->clear_background = setting;
  gtk_widget_queue_draw(GTK_WIDGET(term));
}

/* Drawing ------------------------------------------------------------------------------------------- */

static GdkRGBA color_of(VteTerminal *term, guint32 color, gboolean fg)
{
  if (color & COLOR_DEFAULT)
    return fg ? term->fg : term->bg;
  if (color & COLOR_INDEX)
    return term->palette[color & 0xf];
  return (GdkRGBA){ (color >> 16 & 0xff) / 255.0f, (color >> 8 & 0xff) / 255.0f, (color & 0xff) / 255.0f, 1 };
}

static gboolean pos_before(VTermPos a, VTermPos b)
{
  return a.row < b.row || (a.row == b.row && a.col < b.col);
}

static gboolean selected(VteTerminal *term, int row, int col)
{
  if (!term->has_selection)
    return FALSE;
  VTermPos a = term->sel_anchor, b = term->sel_end, at = { .row = row, .col = col };
  if (pos_before(b, a)) {
    VTermPos swap = a;
    a = b;
    b = swap;
  }
  return !pos_before(at, a) && pos_before(at, b);
}

static void draw_text(VteTerminal *term, GtkSnapshot *snapshot, PangoLayout *layout, const char *text, int attrs,
                      const GdkRGBA *color, double x, double y, int cells)
{
  pango_layout_set_font_description(layout, term->fonts[(attrs & ATTR_BOLD ? 1 : 0) | (attrs & ATTR_ITALIC ? 2 : 0)]);
  pango_layout_set_text(layout, text, -1);
  gtk_snapshot_save(snapshot);
  gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((float)x, (float)y));
  gtk_snapshot_append_layout(snapshot, layout, color);
  gtk_snapshot_restore(snapshot);
  if (attrs & ATTR_UNDERLINE)
    gtk_snapshot_append_color(
        snapshot, color, &GRAPHENE_RECT_INIT((float)x, (float)(y + term->ascent + 1), (float)(cells * term->cw), 1));
  if (attrs & ATTR_STRIKE)
    gtk_snapshot_append_color(snapshot, color,
                              &GRAPHENE_RECT_INIT((float)x, (float)(y + term->ch / 2), (float)(cells * term->cw), 1));
}

static void draw_row(VteTerminal *term, GtkSnapshot *snapshot, PangoLayout *layout, int row, double y)
{
  Cell *cells = g_newa(Cell, term->cols);
  GdkRGBA *fgs = g_newa(GdkRGBA, term->cols);
  GString *run = g_string_new(NULL);

  get_row(term, row, cells);
  /* backgrounds, then the selection over them */
  for (int c = 0; c < term->cols; c++) {
    Cell *cell = &cells[c];
    gboolean reverse = (cell->attrs & ATTR_REVERSE) != 0;
    guint32 bg = reverse ? cell->fg : cell->bg;
    fgs[c] = color_of(term, reverse ? cell->bg : cell->fg, !reverse);
    if (!reverse && bg == COLOR_DEFAULT)
      continue;
    int end = c + 1;
    while (end < term->cols && (cells[end].attrs & ATTR_REVERSE) == (cell->attrs & ATTR_REVERSE) &&
           (reverse ? cells[end].fg : cells[end].bg) == bg)
      end++;
    GdkRGBA color = color_of(term, bg, reverse);
    gtk_snapshot_append_color(
        snapshot, &color,
        &GRAPHENE_RECT_INIT((float)(c * term->cw), (float)y, (float)((end - c) * term->cw), (float)term->ch));
    for (int i = c + 1; i < end; i++)
      fgs[i] = color_of(term, reverse ? cells[i].bg : cells[i].fg, !reverse);
    c = end - 1;
  }
  if (term->has_selection) {
    GdkRGBA shade = term->fg;
    shade.alpha = 0.3f;
    for (int c = 0; c < term->cols; c++) {
      if (!selected(term, row, c))
        continue;
      int end = c + 1;
      while (end < term->cols && selected(term, row, end))
        end++;
      gtk_snapshot_append_color(
          snapshot, &shade,
          &GRAPHENE_RECT_INIT((float)(c * term->cw), (float)y, (float)((end - c) * term->cw), (float)term->ch));
      c = end - 1;
    }
  }
  /* text: runs of ASCII in one color and style; any other character on its own, in its cell */
  int run_start = 0, run_attrs = 0;
  GdkRGBA run_color = { 0 };
  gboolean run_ink = FALSE;
  for (int c = 0; c <= term->cols; c++) {
    Cell *cell = c < term->cols ? &cells[c] : NULL;
    gunichar ch = cell ? (cell->ch ? cell->ch : ' ') : 0;
    gboolean alone = cell && (ch >= 0x80 || cell->width == 2);
    int attrs = cell ? cell->attrs & (ATTR_BOLD | ATTR_ITALIC | ATTR_UNDERLINE | ATTR_STRIKE) : 0;
    gboolean same = cell && !alone && run->len && attrs == run_attrs && gdk_rgba_equal(&fgs[c], &run_color);

    if (run->len && !same) {
      if (run_ink || run_attrs & (ATTR_UNDERLINE | ATTR_STRIKE))
        draw_text(term, snapshot, layout, run->str, run_attrs, &run_color, run_start * term->cw, y, (int)run->len);
      g_string_truncate(run, 0);
      run_ink = FALSE;
    }
    if (!cell || cell->width == 0 || cell->attrs & ATTR_CONCEAL)
      continue;
    if (alone) {
      char buf[8];
      buf[g_unichar_to_utf8(ch, buf)] = '\0';
      draw_text(term, snapshot, layout, buf, attrs, &fgs[c], c * term->cw, y, cell->width);
      continue;
    }
    if (!run->len) {
      run_start = c;
      run_attrs = attrs;
      run_color = fgs[c];
    }
    g_string_append_c(run, (char)ch);
    run_ink |= ch != ' ';
  }
  g_string_free(run, TRUE);
}

static void draw_cursor(VteTerminal *term, GtkSnapshot *snapshot, PangoLayout *layout)
{
  int row = term->cursor.row + term->offset;
  if (!term->cursor_visible || row < 0 || row >= term->rows || term->cursor.col >= term->cols)
    return;
  double x = term->cursor.col * term->cw, y = row * term->ch;
  VTermScreenCell cell;
  vterm_screen_get_cell(term->screen, term->cursor, &cell);
  double w = term->cw * (cell.width == 2 ? 2 : 1);

  if (term->focused && term->blink_off)
    return;
  if (!term->focused) {
    graphene_rect_t box = GRAPHENE_RECT_INIT((float)x, (float)y, (float)w, (float)term->ch);
    float widths[4] = { 1, 1, 1, 1 };
    GdkRGBA colors[4] = { term->fg, term->fg, term->fg, term->fg };
    GskRoundedRect outline;
    gsk_rounded_rect_init_from_rect(&outline, &box, 0);
    gtk_snapshot_append_border(snapshot, &outline, widths, colors);
    return;
  }
  if (term->cursor_shape == VTERM_PROP_CURSORSHAPE_BAR_LEFT) {
    gtk_snapshot_append_color(snapshot, &term->fg, &GRAPHENE_RECT_INIT((float)x, (float)y, 2, (float)term->ch));
    return;
  }
  if (term->cursor_shape == VTERM_PROP_CURSORSHAPE_UNDERLINE) {
    gtk_snapshot_append_color(snapshot, &term->fg,
                              &GRAPHENE_RECT_INIT((float)x, (float)(y + term->ch - 2), (float)w, 2));
    return;
  }
  gtk_snapshot_append_color(snapshot, &term->fg, &GRAPHENE_RECT_INIT((float)x, (float)y, (float)w, (float)term->ch));
  if (cell.chars[0] && cell.chars[0] != (uint32_t)-1 && cell.chars[0] != ' ') {
    char buf[8];
    buf[g_unichar_to_utf8(cell.chars[0], buf)] = '\0';
    draw_text(term, snapshot, layout, buf, (cell.attrs.bold ? ATTR_BOLD : 0) | (cell.attrs.italic ? ATTR_ITALIC : 0),
              &term->bg, x, y, 1);
  }
}

static void vte_snapshot(GtkWidget *widget, GtkSnapshot *snapshot)
{
  VteTerminal *term = VTE_TERMINAL(widget);
  int width = gtk_widget_get_width(widget), height = gtk_widget_get_height(widget);
  PangoLayout *layout = gtk_widget_create_pango_layout(widget, NULL);

  if (term->clear_background)
    gtk_snapshot_append_color(snapshot, &term->bg, &GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height));
  gtk_snapshot_push_clip(snapshot, &GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height));
  for (int y = 0; y < term->rows; y++)
    draw_row(term, snapshot, layout, y - term->offset, y * term->ch);
  draw_cursor(term, snapshot, layout);
  gtk_snapshot_pop(snapshot);
  g_object_unref(layout);
}

/* Size ------------------------------------------------------------------------------------------------ */

static void vte_measure(GtkWidget *widget, GtkOrientation orientation, int for_size G_GNUC_UNUSED, int *minimum,
                        int *natural, int *minimum_baseline G_GNUC_UNUSED, int *natural_baseline G_GNUC_UNUSED)
{
  VteTerminal *term = VTE_TERMINAL(widget);
  double cell = orientation == GTK_ORIENTATION_HORIZONTAL ? term->cw : term->ch;

  *minimum = (int)ceil(cell);
  *natural = (int)ceil(cell * (orientation == GTK_ORIENTATION_HORIZONTAL ? 80 : 24));
}

static void vte_size_allocate(GtkWidget *widget, int width, int height, int baseline G_GNUC_UNUSED)
{
  VteTerminal *term = VTE_TERMINAL(widget);
  int cols = MAX(2, (int)(width / term->cw)), rows = MAX(1, (int)(height / term->ch));

  if (term->menu)
    gtk_popover_present(GTK_POPOVER(term->menu));
  if (cols == term->cols && rows == term->rows)
    return;
  term->cols = cols;
  term->rows = rows;
  vterm_set_size(term->vt, rows, cols);
  if (term->pty && term->pty->pc)
    ResizePseudoConsole(term->pty->pc, (COORD){ (SHORT)cols, (SHORT)rows });
}

/* The program ----------------------------------------------------------------------------------------- */

static void close_console(Pty *pty)
{
  if (pty->pc) {
    ClosePseudoConsole(pty->pc);
    pty->pc = NULL;
  }
}

static void pty_clear(gpointer data)
{
  Pty *pty = data;

  close_console(pty);
  if (pty->in)
    CloseHandle(pty->in);
  if (pty->out)
    CloseHandle(pty->out);
  if (pty->process)
    CloseHandle(pty->process);
  g_byte_array_unref(pty->pending);
  g_mutex_clear(&pty->lock);
}

static void pty_unref(gpointer pty)
{
  g_atomic_rc_box_release_full(pty, pty_clear);
}

/* The program ended and the console said all it had to: the terminal is told. */
static void finish(Pty *pty)
{
  VteTerminal *term = pty->term;

  if (!pty->eof_seen || !pty->exited || !term || term->pty != pty)
    return;
  int status = pty->status;
  g_object_ref(term);
  term->pty = NULL;
  pty->term = NULL;
  pty_unref(pty); /* the caller holds another reference */
  g_signal_emit(term, signals[CHILD_EXITED], 0, status);
  g_object_unref(term);
}

static gboolean deliver(gpointer data)
{
  Pty *pty = data;

  g_mutex_lock(&pty->lock);
  GByteArray *bytes = pty->pending;
  gboolean eof = pty->eof;
  pty->pending = g_byte_array_new();
  pty->scheduled = FALSE;
  g_mutex_unlock(&pty->lock);
  if (pty->term && bytes->len)
    vterm_input_write(pty->term->vt, (const char *)bytes->data, bytes->len);
  g_byte_array_unref(bytes);
  if (eof && !pty->eof_seen) {
    pty->eof_seen = TRUE;
    finish(pty);
  }
  return G_SOURCE_REMOVE;
}

/* Under pty->lock: the main loop takes what was read, after the drawing and the keys. */
static void schedule(Pty *pty)
{
  if (!pty->scheduled) {
    pty->scheduled = TRUE;
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, deliver, g_atomic_rc_box_acquire(pty), pty_unref);
  }
}

static gpointer read_output(gpointer data)
{
  Pty *pty = data;
  char buf[16384];
  DWORD n;

  while (ReadFile(pty->out, buf, sizeof buf, &n, NULL) && n > 0) {
    g_mutex_lock(&pty->lock);
    g_byte_array_append(pty->pending, (const guint8 *)buf, n);
    schedule(pty);
    g_mutex_unlock(&pty->lock);
  }
  g_mutex_lock(&pty->lock);
  pty->eof = TRUE;
  schedule(pty);
  g_mutex_unlock(&pty->lock);
  pty_unref(pty);
  return NULL;
}

/* The program ended: its console is closed, which ends the output once it was all read. */
static void on_exit(GPid pid G_GNUC_UNUSED, int status, gpointer data)
{
  Pty *pty = data;

  pty->exited = TRUE;
  pty->status = status;
  close_console(pty);
  finish(pty);
}

/* The terminal lets go of its program: it is ended with what it started. */
static void detach(VteTerminal *term)
{
  Pty *pty = term->pty;

  if (!pty)
    return;
  term->pty = NULL;
  pty->term = NULL;
  if (!pty->exited)
    win32_kill_tree((int)pty->pid);
  close_console(pty);
  pty_unref(pty);
}

static void pty_write(VteTerminal *term, const char *data, gsize len)
{
  DWORD written;

  while (term->pty && term->pty->pc && len > 0) {
    if (!WriteFile(term->pty->in, data, (DWORD)MIN(len, 65536), &written, NULL))
      return;
    data += written;
    len -= written;
  }
}

/* An argument quoted for CommandLineToArgvW and the C runtimes. */
static void append_argument(GString *line, const char *arg)
{
  if (line->len)
    g_string_append_c(line, ' ');
  if (*arg && !strpbrk(arg, " \t\n\v\"")) {
    g_string_append(line, arg);
    return;
  }
  g_string_append_c(line, '"');
  for (const char *p = arg;; p++) {
    int slashes = 0;
    while (*p == '\\') {
      slashes++;
      p++;
    }
    if (!*p) {
      for (int i = 0; i < slashes * 2; i++)
        g_string_append_c(line, '\\');
      break;
    }
    for (int i = 0; i < (*p == '"' ? slashes * 2 + 1 : slashes); i++)
      g_string_append_c(line, '\\');
    g_string_append_c(line, *p);
  }
  g_string_append_c(line, '"');
}

/* A Unix shell's path ($SHELL from Git Bash or MSYS2: /usr/bin/bash) is looked up by its name, as
 * sh is when PATH has none (a plugin's "terminal-open Tab -- sh -c ..."). */
static char *program_path(const char *program)
{
  if (g_path_is_absolute(program) && program[0] != '/')
    return g_strdup(program);
  char *name = g_path_get_basename(program);
  char *found = g_find_program_in_path(name);
  if (!found)
    found = win32_find_program(name);
  g_free(name);
  return found ? found : g_strdup(program);
}

/* envv as CreateProcessW wants it; cmd's prompt also says its folder (OSC 9;9). */
static gunichar2 *environment_block(char **envv, gboolean cmd)
{
  char **env = envv ? g_strdupv(envv) : g_get_environ();
  GString *block = g_string_new(NULL);

  if (cmd) {
    const char *prompt = g_environ_getenv(env, "PROMPT");
    char *ours = g_strconcat("$E]9;9;$P$E\\", prompt && *prompt ? prompt : "$P$G", NULL);
    env = g_environ_setenv(env, "PROMPT", ours, TRUE);
    g_free(ours);
  }
  /* one at a time: g_utf8_to_utf16() stops at a NUL */
  for (int i = 0; env[i]; i++) {
    glong n = 0;
    gunichar2 *wide = g_utf8_to_utf16(env[i], -1, NULL, &n, NULL);
    if (wide)
      g_string_append_len(block, (const char *)wide, (gssize)(n + 1) * 2);
    g_free(wide);
  }
  g_string_append_len(block, "\0\0", 2);
  g_strfreev(env);
  return (gunichar2 *)g_string_free(block, FALSE);
}

/* PowerShell's prompt says its folder too (OSC 9;9), in front of the user's own, which the profile has set by
 * then. That one runs first: it may show how the last command ended ($?). */
static const char *const powershell_prompt =
    "$global:TCodePrompt = $function:prompt; "
    "function global:prompt { $shown = & $global:TCodePrompt; $at = $ExecutionContext.SessionState.Path.CurrentLocation; "
    "if ($at.Provider.Name -eq 'FileSystem') "
    "{ $shown = [char]27 + ']9;9;' + $at.ProviderPath + [char]27 + '\\' + $shown }; $shown }";

static gboolean is_powershell(const char *name)
{
  return g_ascii_strcasecmp(name, "powershell.exe") == 0 || g_ascii_strcasecmp(name, "pwsh.exe") == 0 ||
         g_ascii_strcasecmp(name, "powershell") == 0 || g_ascii_strcasecmp(name, "pwsh") == 0;
}

static gboolean start_program(VteTerminal *term, const char *dir, char **argv, char **envv, GError **error)
{
  HANDLE in_read = NULL, in_write = NULL, out_read = NULL, out_write = NULL;
  HPCON pc = NULL;
  char *path = program_path(argv[0]), *name = g_path_get_basename(path);
  GString *line = g_string_new(NULL);
  gboolean cmd = g_ascii_strcasecmp(name, "cmd.exe") == 0 || g_ascii_strcasecmp(name, "cmd") == 0;
  gunichar2 *wline = NULL, *wdir = NULL, *wenv = NULL;
  STARTUPINFOEXW si = { 0 };
  PROCESS_INFORMATION pi = { 0 };
  SIZE_T size = 0;
  gboolean ok = FALSE;

  /* Windows runs no "#!" line: the program it names runs the script (a plugin's tab can be one) */
  if (win32_is_script(path)) {
    char **interpreter = win32_script_argv(path);
    if (!interpreter) {
      g_set_error(error, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT, "%s: the program on its #! line is not installed", path);
      goto out;
    }
    for (int i = 0; interpreter[i]; i++)
      append_argument(line, interpreter[i]);
    g_strfreev(interpreter);
  }
  append_argument(line, path);
  for (int i = 1; argv[i]; i++)
    append_argument(line, argv[i]);
  if (cmd && !argv[1]) /* UTF-8 from the programs it runs too, like everything else t-code reads */
    g_string_append(line, " /K \"chcp 65001>nul\"");
  if (is_powershell(name) && !argv[1]) {
    append_argument(line, "-NoExit");
    append_argument(line, "-Command");
    append_argument(line, powershell_prompt);
  }

  if (!CreatePipe(&in_read, &in_write, NULL, 0) || !CreatePipe(&out_read, &out_write, NULL, 0)) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", g_win32_error_message((int)GetLastError()));
    goto out;
  }
  HRESULT hr = CreatePseudoConsole((COORD){ (SHORT)term->cols, (SHORT)term->rows }, in_read, out_write, 0, &pc);
  if (FAILED(hr)) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "No pseudo console: %s", g_win32_error_message((int)hr));
    goto out;
  }
  /* the console has its own copies of its ends */
  CloseHandle(in_read);
  CloseHandle(out_write);
  in_read = out_write = NULL;

  InitializeProcThreadAttributeList(NULL, 1, 0, &size);
  si.lpAttributeList = g_malloc(size);
  si.StartupInfo.cb = sizeof si;
  if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size) ||
      !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, pc, sizeof pc, NULL,
                                 NULL)) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s", g_win32_error_message((int)GetLastError()));
    goto out;
  }
  /* Ctrl+C ends the program: a parent that ignored it would pass that on (MSYS2's shells do) */
  SetConsoleCtrlHandler(NULL, FALSE);
  /* t-code's own standard handles (a log file) must not be the program's */
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  wline = g_utf8_to_utf16(line->str, -1, NULL, NULL, NULL);
  wdir = dir ? g_utf8_to_utf16(dir, -1, NULL, NULL, NULL) : NULL;
  wenv = environment_block(envv, cmd);
  if (!CreateProcessW(NULL, wline, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, wenv,
                      wdir, &si.StartupInfo, &pi)) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Failed to run %s: %s", path,
                g_win32_error_message((int)GetLastError()));
    goto out;
  }
  CloseHandle(pi.hThread);

  Pty *pty = g_atomic_rc_box_new0(Pty);
  g_mutex_init(&pty->lock);
  pty->pending = g_byte_array_new();
  pty->pc = pc;
  pty->in = in_write;
  pty->out = out_read;
  pty->process = pi.hProcess;
  pty->pid = pi.dwProcessId;
  pty->term = term;
  pc = NULL;
  in_write = out_read = NULL;
  detach(term);
  term->pty = pty; /* the terminal's reference */
  term->cmd = cmd;
  term->no_ctrl_u = cmd || is_powershell(name);
  g_thread_unref(g_thread_new("t-code-pty", read_output, g_atomic_rc_box_acquire(pty)));
  g_child_watch_add_full(G_PRIORITY_DEFAULT, pty->process, on_exit, g_atomic_rc_box_acquire(pty), pty_unref);
  ok = TRUE;

out:
  if (si.lpAttributeList) {
    DeleteProcThreadAttributeList(si.lpAttributeList);
    g_free(si.lpAttributeList);
  }
  if (pc)
    ClosePseudoConsole(pc);
  for (HANDLE *h = (HANDLE[]){ in_read, in_write, out_read, out_write }, *end = h + 4; h < end; h++)
    if (*h)
      CloseHandle(*h);
  g_free(wline);
  g_free(wdir);
  g_free(wenv);
  g_string_free(line, TRUE);
  g_free(name);
  g_free(path);
  return ok;
}

void vte_terminal_spawn_async(VteTerminal *term, VtePtyFlags pty_flags G_GNUC_UNUSED, const char *working_directory,
                              char **argv, char **envv, GSpawnFlags spawn_flags G_GNUC_UNUSED,
                              GSpawnChildSetupFunc child_setup G_GNUC_UNUSED, gpointer child_setup_data,
                              GDestroyNotify child_setup_data_destroy, int timeout G_GNUC_UNUSED,
                              GCancellable *cancellable G_GNUC_UNUSED, VteTerminalSpawnAsyncCallback callback,
                              gpointer user_data)
{
  GError *error = NULL;
  gboolean ok = start_program(term, working_directory, argv, envv, &error);

  if (callback)
    callback(term, ok ? (GPid)(intptr_t)term->pty->pid : 0, error, user_data);
  g_clear_error(&error);
  if (child_setup_data_destroy && child_setup_data)
    child_setup_data_destroy(child_setup_data);
}

/* Input ------------------------------------------------------------------------------------------------- */

static void scroll_to_bottom(VteTerminal *term)
{
  if (term->offset) {
    term->offset = 0;
    gtk_widget_queue_draw(GTK_WIDGET(term));
  }
}

/* The Escape key as Windows' console reads it (win32-input-mode, which ConPTY always understands): a
 * lone ESC byte would wait for the rest of a sequence. */
#define WIN32_ESCAPE_KEY "\x1b[27;1;27;1;0;1_\x1b[27;1;27;0;0;1_"

/* cmd at its prompt has no Ctrl+L or Ctrl+U: Escape empties the line and cls clears the screen.
 * PowerShell has Ctrl+L, and Escape for Ctrl+U too. */
static gboolean cmd_waits(VteTerminal *term)
{
  return term->cmd && term->pty && win32_first_child((int)term->pty->pid) == 0;
}

void vte_terminal_feed_child(VteTerminal *term, const char *text, gssize length)
{
  gsize len = length < 0 ? strlen(text) : (gsize)length;

  scroll_to_bottom(term);
  if (len == 1 && text[0] == '\x0c' && cmd_waits(term)) {
    pty_write(term, WIN32_ESCAPE_KEY "cls\r", strlen(WIN32_ESCAPE_KEY "cls\r"));
    return;
  }
  if (term->no_ctrl_u && memchr(text, 0x15, len)) { /* t-code sends Ctrl+U before a command */
    for (const char *p = text, *end = text + len; p < end;) {
      const char *u = memchr(p, 0x15, (gsize)(end - p));
      pty_write(term, p, (gsize)((u ? u : end) - p));
      if (!u)
        break;
      pty_write(term, WIN32_ESCAPE_KEY, strlen(WIN32_ESCAPE_KEY));
      p = u + 1;
    }
    return;
  }
  pty_write(term, text, len);
}

static char *selection_text(VteTerminal *term)
{
  if (!term->has_selection)
    return NULL;
  VTermPos a = term->sel_anchor, b = term->sel_end;
  if (pos_before(b, a)) {
    VTermPos swap = a;
    a = b;
    b = swap;
  }
  GString *s = g_string_new(NULL);
  int *offsets = g_new(int, term->cols + 1);
  for (int r = MAX(a.row, -term->len); r <= MIN(b.row, term->rows - 1); r++) {
    char *text = row_text(term, r, offsets);
    int from = r == a.row ? offsets[MIN(a.col, term->cols)] : 0;
    int to = r == b.row ? offsets[MIN(b.col, term->cols)] : (int)strlen(text);
    to = MIN(to, (int)strlen(text));
    if (to > from)
      g_string_append_len(s, text + from, to - from);
    if (r < b.row && !row_full(term, r)) /* a wrapped line is copied as one */
      g_string_append(s, "\r\n");
    g_free(text);
  }
  g_free(offsets);
  return g_string_free(s, FALSE);
}

/* The rows on the screen as text, a line each (a wrapped one as one), as VTE gives them. */
char *vte_terminal_get_text_format(VteTerminal *term, VteFormat format G_GNUC_UNUSED)
{
  GString *s = g_string_new(NULL);

  for (int i = 0; i < term->rows; i++) {
    int r = i - term->offset;
    char *text = row_text(term, r, NULL);
    g_string_append(s, text);
    if (!row_full(term, r))
      g_string_append_c(s, '\n');
    g_free(text);
  }
  return g_string_free(s, FALSE);
}

const PangoFontDescription *vte_terminal_get_font(VteTerminal *term)
{
  return term->font;
}

void vte_terminal_copy_clipboard_format(VteTerminal *term, VteFormat format G_GNUC_UNUSED)
{
  char *text = selection_text(term);

  if (text && *text)
    gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(term)), text);
  g_free(text);
}

static void paste_done(GObject *source, GAsyncResult *result, gpointer data)
{
  VteTerminal *term = data;
  char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, NULL);

  if (text && term->pty) {
    GString *s = g_string_new(text);
    g_string_replace(s, "\r\n", "\r", 0);
    g_string_replace(s, "\n", "\r", 0);
    scroll_to_bottom(term);
    vterm_keyboard_start_paste(term->vt);
    pty_write(term, s->str, s->len);
    vterm_keyboard_end_paste(term->vt);
    g_string_free(s, TRUE);
  }
  g_free(text);
  g_object_unref(term);
}

void vte_terminal_paste_clipboard(VteTerminal *term)
{
  gdk_clipboard_read_text_async(gtk_widget_get_clipboard(GTK_WIDGET(term)), NULL, paste_done, g_object_ref(term));
}

void vte_terminal_select_all(VteTerminal *term)
{
  term->sel_anchor = (VTermPos){ .row = -term->len, .col = 0 };
  term->sel_end = (VTermPos){ .row = term->rows - 1, .col = term->cols };
  term->has_selection = TRUE;
  gtk_widget_queue_draw(GTK_WIDGET(term));
}

static VTermModifier modifiers(GdkModifierType state)
{
  return (state & GDK_SHIFT_MASK ? VTERM_MOD_SHIFT : 0) | (state & GDK_ALT_MASK ? VTERM_MOD_ALT : 0) |
         (state & GDK_CONTROL_MASK ? VTERM_MOD_CTRL : 0);
}

static VTermKey vterm_key(guint keyval)
{
  switch (keyval) {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: return VTERM_KEY_ENTER;
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab: return VTERM_KEY_TAB;
    case GDK_KEY_BackSpace: return VTERM_KEY_BACKSPACE;
    case GDK_KEY_Escape: return VTERM_KEY_ESCAPE;
    case GDK_KEY_Up:
    case GDK_KEY_KP_Up: return VTERM_KEY_UP;
    case GDK_KEY_Down:
    case GDK_KEY_KP_Down: return VTERM_KEY_DOWN;
    case GDK_KEY_Left:
    case GDK_KEY_KP_Left: return VTERM_KEY_LEFT;
    case GDK_KEY_Right:
    case GDK_KEY_KP_Right: return VTERM_KEY_RIGHT;
    case GDK_KEY_Insert:
    case GDK_KEY_KP_Insert: return VTERM_KEY_INS;
    case GDK_KEY_Delete:
    case GDK_KEY_KP_Delete: return VTERM_KEY_DEL;
    case GDK_KEY_Home:
    case GDK_KEY_KP_Home: return VTERM_KEY_HOME;
    case GDK_KEY_End:
    case GDK_KEY_KP_End: return VTERM_KEY_END;
    case GDK_KEY_Page_Up:
    case GDK_KEY_KP_Page_Up: return VTERM_KEY_PAGEUP;
    case GDK_KEY_Page_Down:
    case GDK_KEY_KP_Page_Down: return VTERM_KEY_PAGEDOWN;
  }
  if (keyval >= GDK_KEY_F1 && keyval <= GDK_KEY_F12)
    return VTERM_KEY_FUNCTION((int)(keyval - GDK_KEY_F1 + 1));
  return VTERM_KEY_NONE;
}

static void scroll_lines(VteTerminal *term, int lines)
{
  int offset = CLAMP(term->offset + lines, 0, term->len);

  if (offset != term->offset) {
    term->offset = offset;
    gtk_widget_queue_draw(GTK_WIDGET(term));
  }
}

static gboolean on_key(GtkEventControllerKey *controller G_GNUC_UNUSED, guint keyval, guint keycode G_GNUC_UNUSED,
                       GdkModifierType state, VteTerminal *term)
{
  gboolean ctrl = (state & GDK_CONTROL_MASK) != 0, alt = (state & GDK_ALT_MASK) != 0;
  gboolean shift = (state & GDK_SHIFT_MASK) != 0;
  guint lower = gdk_keyval_to_lower(keyval);

  if (ctrl && !alt && lower == GDK_KEY_c && (shift || term->has_selection)) {
    vte_terminal_copy_clipboard_format(term, VTE_FORMAT_TEXT);
    term->has_selection = FALSE;
    gtk_widget_queue_draw(GTK_WIDGET(term));
    return TRUE;
  }
  if (ctrl && !alt && lower == GDK_KEY_v) {
    vte_terminal_paste_clipboard(term);
    return TRUE;
  }
  if (shift && !ctrl && (keyval == GDK_KEY_Page_Up || keyval == GDK_KEY_Page_Down)) {
    scroll_lines(term, (keyval == GDK_KEY_Page_Up ? 1 : -1) * MAX(1, term->rows - 1));
    return TRUE;
  }
  if (ctrl && !alt && !shift && lower == GDK_KEY_l && cmd_waits(term)) {
    vte_terminal_feed_child(term, "\x0c", 1);
    return TRUE;
  }
  if (keyval == GDK_KEY_Shift_L || keyval == GDK_KEY_Shift_R || keyval == GDK_KEY_Control_L ||
      keyval == GDK_KEY_Control_R || keyval == GDK_KEY_Alt_L || keyval == GDK_KEY_Alt_R ||
      keyval == GDK_KEY_ISO_Level3_Shift || keyval == GDK_KEY_Meta_L || keyval == GDK_KEY_Super_L)
    return FALSE;

  VTermModifier mod = modifiers(state);
  VTermKey key = vterm_key(keyval);
  if (key != VTERM_KEY_NONE) {
    scroll_to_bottom(term);
    if (key == VTERM_KEY_TAB && keyval == GDK_KEY_ISO_Left_Tab)
      mod |= VTERM_MOD_SHIFT;
    vterm_keyboard_key(term->vt, key, mod);
    return TRUE;
  }
  gunichar c = gdk_keyval_to_unicode(keyval);
  /* Ctrl+Alt is AltGr on Windows: the character it typed, as it is */
  if (c && (ctrl || alt) && !(ctrl && alt)) {
    scroll_to_bottom(term);
    vterm_keyboard_unichar(term->vt, c, mod & ~VTERM_MOD_SHIFT);
    return TRUE;
  }
  if (c >= 0x20 && c != 0x7f) {
    scroll_to_bottom(term);
    vterm_keyboard_unichar(term->vt, c, VTERM_MOD_NONE);
    return TRUE;
  }
  return FALSE;
}

static void on_commit(GtkIMContext *im G_GNUC_UNUSED, const char *text, VteTerminal *term)
{
  scroll_to_bottom(term);
  for (const char *p = text; *p; p = g_utf8_next_char(p))
    vterm_keyboard_unichar(term->vt, g_utf8_get_char(p), VTERM_MOD_NONE);
}

static void on_focus_enter(GtkEventControllerFocus *focus G_GNUC_UNUSED, VteTerminal *term)
{
  term->focused = TRUE;
  gtk_im_context_focus_in(term->im);
  vterm_state_focus_in(term->state);
  blink_restart(term);
  gtk_widget_queue_draw(GTK_WIDGET(term));
}

static void on_focus_leave(GtkEventControllerFocus *focus G_GNUC_UNUSED, VteTerminal *term)
{
  term->focused = FALSE;
  gtk_im_context_focus_out(term->im);
  vterm_state_focus_out(term->state);
  blink_restart(term); /* stops it: shown, as an outline */
  gtk_widget_queue_draw(GTK_WIDGET(term));
}

/* Mouse ------------------------------------------------------------------------------------------------- */

/* The cell under (x, y), in rows of the screen (negative: scrollback); col may be cols (past the end). */
static VTermPos cell_at(VteTerminal *term, double x, double y)
{
  int row = CLAMP((int)floor(y / term->ch), 0, term->rows - 1);
  int col = CLAMP((int)floor(x / term->cw + 0.5), 0, term->cols);
  return (VTermPos){ .row = row - term->offset, .col = col };
}

static gboolean mouse_to_program(VteTerminal *term, GdkModifierType state)
{
  return term->mouse_mode != VTERM_PROP_MOUSE_NONE && !(state & GDK_SHIFT_MASK) && term->offset == 0;
}

static gboolean word_char(gunichar c)
{
  return c && (g_unichar_isalnum(c) || strchr("_-./\\:~+@%", (int)c) != NULL);
}

static void select_word(VteTerminal *term, VTermPos at, gboolean line)
{
  Cell *cells = g_newa(Cell, term->cols);
  int from = 0, to = term->cols;

  get_row(term, at.row, cells);
  if (!line) {
    int col = MIN(at.col, term->cols - 1);
    from = to = col;
    if (word_char(cells[col].ch)) {
      while (from > 0 && word_char(cells[from - 1].ch))
        from--;
      while (to < term->cols && word_char(cells[to].ch))
        to++;
    } else
      to = col + 1;
  }
  term->sel_anchor = (VTermPos){ .row = at.row, .col = from };
  term->sel_end = (VTermPos){ .row = at.row, .col = to };
  term->has_selection = TRUE;
  gtk_widget_queue_draw(GTK_WIDGET(term));
}

/* The menu goes once it closed (after its item ran): the terminal has no popover of its own meanwhile. */
static gboolean drop_menu(gpointer data)
{
  VteTerminal *term = data;

  if (term->menu && !gtk_widget_get_visible(term->menu))
    g_clear_pointer(&term->menu, gtk_widget_unparent);
  g_object_unref(term);
  return G_SOURCE_REMOVE;
}

static void on_menu_closed(GtkPopover *menu G_GNUC_UNUSED, VteTerminal *term)
{
  g_idle_add(drop_menu, g_object_ref(term));
}

static void show_menu(VteTerminal *term)
{
  term->menu = gtk_popover_menu_new_from_model(term->menu_model);
  gtk_popover_set_has_arrow(GTK_POPOVER(term->menu), FALSE);
  gtk_widget_set_halign(term->menu, GTK_ALIGN_START);
  gtk_widget_set_parent(term->menu, GTK_WIDGET(term));
  g_signal_connect(term->menu, "closed", G_CALLBACK(on_menu_closed), term);
}

static void on_pressed(GtkGestureClick *click, int n_press, double x, double y, VteTerminal *term)
{
  guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(click));
  GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(click));

  gtk_widget_grab_focus(GTK_WIDGET(term));
  if (mouse_to_program(term, state) && button <= 3) {
    VTermPos at = cell_at(term, x, y);
    vterm_mouse_move(term->vt, at.row, MIN(at.col, term->cols - 1), modifiers(state));
    vterm_mouse_button(term->vt, (int)button, true, modifiers(state));
    return;
  }
  if (button == GDK_BUTTON_SECONDARY && term->menu_model) {
    if (!term->menu)
      show_menu(term);
    gtk_popover_set_pointing_to(GTK_POPOVER(term->menu), &(GdkRectangle){ (int)x, (int)y, 1, 1 });
    gtk_popover_popup(GTK_POPOVER(term->menu));
    return;
  }
  if (button != GDK_BUTTON_PRIMARY)
    return;
  if (n_press >= 2) {
    select_word(term, cell_at(term, x, y), n_press >= 3);
    return;
  }
  term->has_selection = FALSE; /* a new one starts when the mouse moves */
  gtk_widget_queue_draw(GTK_WIDGET(term));
  term->selecting = TRUE;
  term->press_x = x;
  term->press_y = y;
}

static void on_released(GtkGestureClick *click, int n_press G_GNUC_UNUSED, double x, double y, VteTerminal *term)
{
  guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(click));
  GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(click));

  if (mouse_to_program(term, state) && button <= 3) {
    VTermPos at = cell_at(term, x, y);
    vterm_mouse_move(term->vt, at.row, MIN(at.col, term->cols - 1), modifiers(state));
    vterm_mouse_button(term->vt, (int)button, false, modifiers(state));
  }
  term->selecting = FALSE;
}

static char *match_at(VteTerminal *term, double x, double y, int *tag);

static void on_motion(GtkEventControllerMotion *motion, double x, double y, VteTerminal *term)
{
  GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(motion));

  if (term->selecting && (state & GDK_BUTTON1_MASK)) {
    if (!term->has_selection) {
      if (fabs(x - term->press_x) < 3 && fabs(y - term->press_y) < 3)
        return;
      term->sel_anchor = cell_at(term, term->press_x, term->press_y);
      term->has_selection = TRUE;
    }
    if (y < 0)
      scroll_lines(term, 1);
    else if (y > gtk_widget_get_height(GTK_WIDGET(term)))
      scroll_lines(term, -1);
    term->sel_end = cell_at(term, x, y);
    gtk_widget_queue_draw(GTK_WIDGET(term));
    return;
  }
  if (mouse_to_program(term, state) && (term->mouse_mode == VTERM_PROP_MOUSE_MOVE ||
                                        (term->mouse_mode == VTERM_PROP_MOUSE_DRAG &&
                                         (state & (GDK_BUTTON1_MASK | GDK_BUTTON2_MASK | GDK_BUTTON3_MASK))))) {
    VTermPos at = cell_at(term, x, y);
    vterm_mouse_move(term->vt, at.row, MIN(at.col, term->cols - 1), modifiers(state));
    return;
  }
  int tag = -1;
  char *match = match_at(term, x, y, &tag);
  const char *cursor = match && tag >= 0 && tag < (int)term->cursor_names->len ? term->cursor_names->pdata[tag] : NULL;
  gtk_widget_set_cursor_from_name(GTK_WIDGET(term), cursor ? cursor : "text");
  g_free(match);
}

static gboolean on_scroll(GtkEventControllerScroll *scroll, double dx G_GNUC_UNUSED, double dy, VteTerminal *term)
{
  GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(scroll));
  GdkScrollUnit unit = gtk_event_controller_scroll_get_unit(scroll);

  if (state & GDK_CONTROL_MASK)
    return FALSE; /* the window zooms */
  term->scroll_rest += unit == GDK_SCROLL_UNIT_WHEEL ? dy * 3 : dy / term->ch;
  int lines = (int)term->scroll_rest;
  term->scroll_rest -= lines;
  if (!lines)
    return TRUE;
  if (mouse_to_program(term, state)) {
    for (int i = 0; i < ABS(lines); i++)
      vterm_mouse_button(term->vt, lines < 0 ? 4 : 5, true, modifiers(state));
  } else if (term->altscreen && term->offset == 0) { /* a full-screen program: the arrow keys */
    for (int i = 0; i < ABS(lines); i++)
      vterm_keyboard_key(term->vt, lines < 0 ? VTERM_KEY_UP : VTERM_KEY_DOWN, VTERM_MOD_NONE);
  } else
    scroll_lines(term, -lines);
  return TRUE;
}

void vte_terminal_set_context_menu_model(VteTerminal *term, GMenuModel *model)
{
  g_clear_pointer(&term->menu, gtk_widget_unparent);
  g_set_object(&term->menu_model, model);
}

/* Links ----------------------------------------------------------------------------------------------- */

VteRegex *vte_regex_new_for_match(const char *pattern, gssize pattern_length, guint32 flags G_GNUC_UNUSED,
                                  GError **error)
{
  char *p = g_strndup(pattern, pattern_length < 0 ? strlen(pattern) : (gsize)pattern_length);
  GRegex *regex = g_regex_new(p, G_REGEX_MULTILINE | G_REGEX_OPTIMIZE, 0, error);

  g_free(p);
  if (!regex)
    return NULL;
  VteRegex *r = g_new0(VteRegex, 1);
  r->regex = regex;
  r->refs = 1;
  return r;
}

void vte_regex_unref(VteRegex *regex)
{
  if (regex && --regex->refs == 0) {
    g_regex_unref(regex->regex);
    g_free(regex);
  }
}

int vte_terminal_match_add_regex(VteTerminal *term, VteRegex *regex, guint32 flags G_GNUC_UNUSED)
{
  regex->refs++;
  g_ptr_array_add(term->regexes, regex);
  g_ptr_array_add(term->cursor_names, NULL);
  return (int)term->regexes->len - 1;
}

void vte_terminal_match_set_cursor_name(VteTerminal *term, int tag, const char *cursor_name)
{
  if (tag < 0 || tag >= (int)term->cursor_names->len)
    return;
  g_free(term->cursor_names->pdata[tag]);
  term->cursor_names->pdata[tag] = g_strdup(cursor_name);
}

static char *match_at(VteTerminal *term, double x, double y, int *tag)
{
  if (!term->regexes->len || x < 0 || y < 0)
    return NULL;
  int row = (int)floor(y / term->ch), col = (int)floor(x / term->cw);
  if (row >= term->rows || col >= term->cols)
    return NULL;
  int *offsets = g_new(int, term->cols + 1);
  char *line = row_text(term, row - term->offset, offsets);
  int at = offsets[col];
  char *found = NULL;

  for (guint i = 0; !found && i < term->regexes->len && at < (int)strlen(line); i++) {
    VteRegex *r = term->regexes->pdata[i];
    GMatchInfo *info = NULL;
    g_regex_match(r->regex, line, 0, &info);
    while (!found && g_match_info_matches(info)) {
      int s, e;
      if (g_match_info_fetch_pos(info, 0, &s, &e) && s <= at && at < e) {
        found = g_match_info_fetch(info, 0);
        if (tag)
          *tag = (int)i;
      }
      g_match_info_next(info, NULL);
    }
    g_match_info_free(info);
  }
  g_free(offsets);
  g_free(line);
  return found;
}

char *vte_terminal_check_match_at(VteTerminal *term, double x, double y, int *tag)
{
  return match_at(term, x, y, tag);
}

GUri *vte_terminal_ref_termprop_uri(VteTerminal *term, const char *prop G_GNUC_UNUSED)
{
  if (!term->cwd)
    return NULL;
  char *uri = g_filename_to_uri(term->cwd, NULL, NULL);
  GUri *guri = uri ? g_uri_parse(uri, G_URI_FLAGS_NONE, NULL) : NULL;
  g_free(uri);
  return guri;
}

/* No pseudo terminal device ----------------------------------------------------------------------------- */

VtePty *vte_pty_new_sync(VtePtyFlags flags G_GNUC_UNUSED, GCancellable *cancellable G_GNUC_UNUSED, GError **error)
{
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "No pseudo terminal device on Windows");
  return NULL;
}

int vte_pty_get_fd(VtePty *pty G_GNUC_UNUSED)
{
  return -1;
}

VtePty *vte_terminal_get_pty(VteTerminal *term G_GNUC_UNUSED)
{
  return NULL;
}

void vte_terminal_set_pty(VteTerminal *term G_GNUC_UNUSED, VtePty *pty G_GNUC_UNUSED)
{
}

/* cmd.exe: it is on every Windows. */
char *vte_get_user_shell(void)
{
  const char *comspec = g_getenv("COMSPEC");
  return g_strdup(comspec && *comspec ? comspec : "cmd.exe");
}

guint vte_get_major_version(void)
{
  return 0;
}
guint vte_get_minor_version(void)
{
  return 0;
}
guint vte_get_micro_version(void)
{
  return 0;
}

/* The widget ---------------------------------------------------------------------------------------- */

static void vte_dispose(GObject *object)
{
  VteTerminal *term = VTE_TERMINAL(object);

  detach(term);
  g_clear_handle_id(&term->blink_id, g_source_remove);
  g_clear_pointer(&term->menu, gtk_widget_unparent);
  g_clear_object(&term->menu_model);
  if (term->im)
    gtk_im_context_set_client_widget(term->im, NULL);
  g_clear_object(&term->im);
  G_OBJECT_CLASS(vte_terminal_parent_class)->dispose(object);
}

static void vte_finalize(GObject *object)
{
  VteTerminal *term = VTE_TERMINAL(object);

  clear_scrollback(term);
  g_free(term->lines);
  vterm_free(term->vt);
  if (term->font)
    pango_font_description_free(term->font);
  for (int i = 0; i < 4; i++)
    if (term->fonts[i])
      pango_font_description_free(term->fonts[i]);
  g_free(term->cwd);
  g_string_free(term->osc, TRUE);
  g_ptr_array_unref(term->regexes);
  g_ptr_array_unref(term->cursor_names);
  G_OBJECT_CLASS(vte_terminal_parent_class)->finalize(object);
}

/* The text's scale changed (another screen): the cells are measured again. */
static void vte_system_setting_changed(GtkWidget *widget, GtkSystemSetting setting)
{
  GTK_WIDGET_CLASS(vte_terminal_parent_class)->system_setting_changed(widget, setting);
  if (setting == GTK_SYSTEM_SETTING_DPI || setting == GTK_SYSTEM_SETTING_FONT_CONFIG)
    update_fonts(VTE_TERMINAL(widget));
}

/* In a window: the text's scale may have changed since the terminal was made. */
static void vte_root(GtkWidget *widget)
{
  GTK_WIDGET_CLASS(vte_terminal_parent_class)->root(widget);
  update_fonts(VTE_TERMINAL(widget));
}

static void vte_terminal_class_init(VteTerminalClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS(klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

  object_class->dispose = vte_dispose;
  object_class->finalize = vte_finalize;
  widget_class->snapshot = vte_snapshot;
  widget_class->measure = vte_measure;
  widget_class->root = vte_root;
  widget_class->system_setting_changed = vte_system_setting_changed;
  widget_class->size_allocate = vte_size_allocate;
  gtk_widget_class_set_css_name(widget_class, "vte-terminal");
  signals[CHILD_EXITED] = g_signal_new("child-exited", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                       G_TYPE_NONE, 1, G_TYPE_INT);
}

static void vte_terminal_init(VteTerminal *term)
{
  static const guint8 xterm[16][3] = {
    { 0, 0, 0 },     { 205, 0, 0 },     { 0, 205, 0 },     { 205, 205, 0 },   { 0, 0, 238 }, { 205, 0, 205 },
    { 0, 205, 205 }, { 229, 229, 229 }, { 127, 127, 127 }, { 255, 0, 0 },     { 0, 255, 0 }, { 255, 255, 0 },
    { 92, 92, 255 }, { 255, 0, 255 },   { 0, 255, 255 },   { 255, 255, 255 },
  };

  term->rows = 24;
  term->cols = 80;
  term->cw = 8;
  term->ch = 16;
  term->scale = 1.0;
  term->max_lines = 10000;
  term->cursor_visible = TRUE;
  term->clear_background = TRUE;
  term->fg = (GdkRGBA){ 0.85f, 0.85f, 0.85f, 1 };
  term->bg = (GdkRGBA){ 0.1f, 0.1f, 0.1f, 1 };
  for (int i = 0; i < 16; i++)
    term->palette[i] = (GdkRGBA){ xterm[i][0] / 255.0f, xterm[i][1] / 255.0f, xterm[i][2] / 255.0f, 1 };
  term->osc = g_string_new(NULL);
  term->regexes = g_ptr_array_new_with_free_func((GDestroyNotify)vte_regex_unref);
  term->cursor_names = g_ptr_array_new_with_free_func(g_free);

  term->vt = vterm_new(term->rows, term->cols);
  vterm_set_utf8(term->vt, 1);
  vterm_output_set_callback(term->vt, on_output, term);
  term->state = vterm_obtain_state(term->vt);
  term->screen = vterm_obtain_screen(term->vt);
  vterm_screen_set_callbacks(term->screen, &screen_callbacks, term);
  vterm_screen_set_unrecognised_fallbacks(term->screen, &fallbacks, term);
  vterm_screen_enable_altscreen(term->screen, 1);
  vterm_screen_set_damage_merge(term->screen, VTERM_DAMAGE_SCROLL);
  vterm_screen_reset(term->screen, 1);
  apply_colors(term);

  gtk_widget_set_focusable(GTK_WIDGET(term), TRUE);
  gtk_widget_set_cursor_from_name(GTK_WIDGET(term), "text");

  term->im = gtk_im_multicontext_new();
  gtk_im_context_set_client_widget(term->im, GTK_WIDGET(term));
  g_signal_connect(term->im, "commit", G_CALLBACK(on_commit), term);
  GtkEventController *key = gtk_event_controller_key_new();
  gtk_event_controller_key_set_im_context(GTK_EVENT_CONTROLLER_KEY(key), term->im);
  g_signal_connect(key, "key-pressed", G_CALLBACK(on_key), term);
  gtk_widget_add_controller(GTK_WIDGET(term), key);

  GtkEventController *focus = gtk_event_controller_focus_new();
  g_signal_connect(focus, "enter", G_CALLBACK(on_focus_enter), term);
  g_signal_connect(focus, "leave", G_CALLBACK(on_focus_leave), term);
  gtk_widget_add_controller(GTK_WIDGET(term), focus);

  GtkGesture *click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
  g_signal_connect(click, "pressed", G_CALLBACK(on_pressed), term);
  g_signal_connect(click, "released", G_CALLBACK(on_released), term);
  gtk_widget_add_controller(GTK_WIDGET(term), GTK_EVENT_CONTROLLER(click));

  GtkEventController *motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "motion", G_CALLBACK(on_motion), term);
  gtk_widget_add_controller(GTK_WIDGET(term), motion);

  GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
  g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), term);
  gtk_widget_add_controller(GTK_WIDGET(term), scroll);

  update_fonts(term);
}

GtkWidget *vte_terminal_new(void)
{
  return g_object_new(VTE_TYPE_TERMINAL, NULL);
}

#endif /* G_OS_WIN32 */
