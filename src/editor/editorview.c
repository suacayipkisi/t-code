/*
 * An editor tab's page (see editorview.h): the source view, the minimap next to it, the style
 * scheme, the font and the settings.
 */
#include "editor/editorview.h"

#include "application/i18n.h"

#include "application/identity.h"
#include "editor/text/detect.h"
#include "debug/debughover.h"
#include "editor/decor/blame.h"
#include "editor/decor/conflicts.h"
#include "editor/decor/breadcrumbs.h"
#include "editor/gutter/breakpoints.h"
#include "editor/gutter/diffgutter.h"
#include "editor/editing/editing.h"
#include "editor/editing/findbar.h"
#include "editor/gutter/folding.h"
#include "editor/decor/guides.h"
#include "editor/editing/multicursor.h"
#include "editor/decor/occurrences.h"
#include "editor/editing/snippets.h"
#include "editor/decor/sticky.h"
#include "editor/tabs.h"
#include "lsp/client/client.h"
#include "lsp/inline/completion.h"
#include "lsp/inline/diagnostics.h"
#include "lsp/inline/hover.h"
#include "lsp/inline/inlay.h"
#include "lsp/symbols/navigate.h"
#include "lsp/inline/semantic.h"
#include "lsp/symbols/symbols.h"
#include "lsp/inline/signature.h"
#include "testing/testing.h"
#include "window/commands.h"
#include "window/statusbar.h"
#include "window/terminal.h"
#include "window/palette.h"

#include <stdlib.h>
#include <string.h>

static const char *const css =
    ".tcode-editor scrollbar { background: none; border: none; }"
    ".tcode-editor scrollbar slider { border-radius: 6px; background: rgba(121, 121, 121, .4); }"
    ".tcode-editor scrollbar.vertical slider { min-width: 6px; min-height: 24px; }"
    /* Long lines without word wrap: a bar as easy to see and grab as the vertical one. */
    ".tcode-editor scrollbar.horizontal slider { min-height: 8px; min-width: 24px; }"
    ".tcode-editor scrollbar slider:hover { background: rgba(100, 100, 100, .7); }"
    ".tcode-editor textview, .tcode-editor textview text { background: var(--tc-panel); }"
    ".tcode-editor textview border.left gutter { background: var(--tc-panel); padding-right: 12px; }"
    ".tcode-conflict { background: var(--tc-warning-bg); color: var(--tc-fg); padding: 4px 8px; border-bottom: 1px solid var(--tc-warning-border); }"
    ".tcode-conflict button { padding: 2px 10px; min-height: 0; }"
    /* Completion: square and compact, not GtkSourceView's rounded
     * list of 28px rows. */
    "GtkSourceAssistant.completion { border-radius: 0; background: var(--tc-raised);"
    "  box-shadow: 0 0 0 1px var(--tc-border-strong), 0 2px 8px rgba(0, 0, 0, .36); outline: none; }"
    "GtkSourceAssistant.completion.above-line { box-shadow: 0 0 0 1px var(--tc-border-strong), 0 -2px 8px rgba(0, 0, 0, .36); }"
    "GtkSourceAssistant.completion list, GtkSourceAssistant.completion list row,"
    "GtkSourceAssistant.completion scrollbar.vertical, GtkSourceAssistant.completion box.details"
    "  { border-radius: 0; }"
    "GtkSourceAssistant.completion list row { min-height: 0; padding: 0; color: var(--tc-fg); }"
    "GtkSourceAssistant.completion list row:hover:not(:selected) { background: var(--tc-hover); }"
    "GtkSourceAssistant.completion list row:selected, GtkSourceAssistant.completion list row:selected:backdrop"
    "  { background: var(--tc-selection); color: var(--tc-fg-strong); box-shadow: inset 0 0 0 1px var(--tc-accent); }"
    "GtkSourceAssistant.completion list row cell.icon { padding: 2px 4px 2px 6px; min-width: 14px; min-height: 14px;"
    "  -gtk-icon-size: 14px; }"
    "GtkSourceAssistant.completion list row cell.typed-text { min-height: 20px; margin: 0 4px; }"
    "GtkSourceAssistant.completion list row cell.after { margin: 0 8px 0 24px; opacity: .6; }"
    "GtkSourceAssistant.completion box.details { background: var(--tc-raised); border-top: 1px solid var(--tc-border-strong); }";

#define OVERVIEW_WIDTH 8 /* pixels */

static GtkCssProvider *font_provider;      /* the editor font; editor_view_set_font() rewrites it */
static GtkCssProvider *selection_provider; /* editor_view_set_selection() rewrites it */

/* The first editor: the CSS all editors share, and where the style scheme is. */
static void init_look(App *t)
{
  GtkSourceStyleSchemeManager *schemes = gtk_source_style_scheme_manager_get_default();

  palette_add_css(css);
  font_provider = gtk_css_provider_new();
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(font_provider),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  editor_view_set_font(t);
  selection_provider = gtk_css_provider_new();
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(selection_provider),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  editor_view_set_selection(t);
  if (t->paths.styles)
    gtk_source_style_scheme_manager_prepend_search_path(schemes, t->paths.styles);
  char *mine = user_colors_file(), *dir = g_path_get_dirname(mine);
  gtk_source_style_scheme_manager_prepend_search_path(schemes, dir); /* the user's copy comes first */
  g_free(dir);
  g_free(mine);
}

char *user_colors_file(void)
{
  return g_build_filename(g_get_user_config_dir(), TCODE_NAME, "styles", "dark-classic.xml", NULL);
}

void editor_view_reload_colors(void)
{
  gtk_source_style_scheme_manager_force_rescan(gtk_source_style_scheme_manager_get_default());
}

void editor_view_set_font(App *t)
{
  PangoFontDescription *desc = pango_font_description_from_string(t->settings.font ? t->settings.font : DEFAULT_FONT);
  double size = pango_font_description_get_size(desc) / (double)PANGO_SCALE;
  char points[G_ASCII_DTOSTR_BUF_SIZE], *rule;

  if (!font_provider)
    return;
  if (size <= 0)
    size = 11;
  /* "11.5", also where the locale writes "11,5" (CSS would reject it) */
  g_ascii_formatd(points, sizeof points, "%.1f", size * t->settings.font_scale);
  rule = g_strdup_printf(
      ".tcode-editor textview.tcode-source { font-family: \"%s\", monospace; font-size: %spt;"
      " font-feature-settings: \"calt\" 0, \"liga\" 0; }", /* "->" stays two characters */
      pango_font_description_get_family(desc) ? pango_font_description_get_family(desc) : "monospace", points);
  gtk_css_provider_load_from_string(font_provider, rule);
  g_free(rule);
  pango_font_description_free(desc);
}

/* GtkTextView draws the selection over the text, so it must let the text through: GtkSourceView alone
 * draws its scheme's selection color at 30%, which hardly shows on dark themes. */
void editor_view_set_selection(App *t)
{
  int focused = CLAMP(t->settings.selection_opacity, 0, 100);
  char *rule;

  if (!selection_provider)
    return;
  rule = g_strdup_printf("textview.tcode-source text selection"
                         " { background-color: color-mix(in srgb, var(--tc-fg) %d%%, transparent); }"
                         "textview.tcode-source:focus text selection"
                         " { background-color: color-mix(in srgb, var(--tc-accent) %d%%, transparent); }",
                         focused / 2, focused);
  gtk_css_provider_load_from_string(selection_provider, rule);
  g_free(rule);
}

GtkSourceLanguage *editor_language(const char *path, const char *text)
{
  GtkSourceLanguageManager *languages = gtk_source_language_manager_get_default();
  char *type = g_content_type_guess(path, NULL, 0, NULL), *name = g_path_get_basename(path);
  /* The name alone: GtkSourceView 5.22 matches whole-name globs ("CMakeLists.txt", "Makefile") against
   * all of it, so a full path never matched them. */
  GtkSourceLanguage *language = gtk_source_language_manager_guess_language(languages, name, type);

  /* makefile.lang's "[Mm]akefile" glob is matched only through the MIME type, which Windows has not */
  if (!language && g_ascii_strcasecmp(name, "makefile") == 0)
    language = gtk_source_language_manager_get_language(languages, "makefile");
  if (language && g_strcmp0(gtk_source_language_get_id(language), "chdr") == 0 && text && is_cxx_text(text, -1))
    language = gtk_source_language_manager_get_language(languages, "cpphdr");
  else if (is_objc_m(path, text) || g_str_has_suffix(path, ".mm")) /* .m is MATLAB's too; .mm has no own */
    language = gtk_source_language_manager_get_language(languages, "objc");
  else if (g_str_has_suffix(path, ".m") && gtk_source_language_manager_get_language(languages, "matlab"))
    language = gtk_source_language_manager_get_language(languages, "matlab");
  g_free(name);
  g_free(type);
  return language;
}

void editor_view_reveal_cursor(Tab *tab)
{
  GtkTextView *view = GTK_TEXT_VIEW(tab->source);
  GtkTextMark *insert = gtk_text_buffer_get_insert(GTK_TEXT_BUFFER(tab->buffer));
  GtkAdjustment *vertical = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
  GtkAdjustment *horizontal = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(view));
  double sideways = horizontal ? gtk_adjustment_get_value(horizontal) : 0;
  GdkRectangle visible, cursor;
  GtkTextIter iter;
  gboolean seen_sideways;

  gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(tab->buffer), &iter, insert);
  gtk_text_view_get_visible_rect(view, &visible);
  gtk_text_view_get_iter_location(view, &iter, &cursor);
  seen_sideways = cursor.x >= visible.x && cursor.x + MAX(cursor.width, 1) <= visible.x + visible.width;
  if (vertical && (cursor.y < visible.y || cursor.y + cursor.height > visible.y + visible.height))
    gtk_adjustment_set_value(vertical, cursor.y + cursor.height / 2.0 - gtk_adjustment_get_page_size(vertical) / 2);
  /* Far lines have estimated heights until laid out: this makes it exact. It also moved a cursor that
   * was in view sideways by a few pixels (cutting off the first letters): that is undone. */
  gtk_text_view_scroll_mark_onscreen(view, insert);
  if (horizontal && seen_sideways)
    gtk_adjustment_set_value(horizontal, sideways);
}

/* Insane Minimal mode without code coloring: comments are gray, to stand apart from the code. GtkSourceView
 * marks them with this tag (its "comment" context class) with its coloring off too. */
static void gray_comments(Tab *tab)
{
  static const char name[] = "gtksourceview:context-classes:comment";
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextTag *tag = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), name);
  gboolean gray = tab->app->settings.minimal && tab->app->settings.plain;

  if (!tag && gray)
    tag = gtk_text_buffer_create_tag(buffer, name, NULL); /* GtkSourceView uses the one there is */
  if (tag)
    g_object_set(tag, "foreground-rgba", gray ? palette_rgba(PAL_FG_FAINT) : NULL, NULL);
}

void editor_view_apply_settings(Tab *tab)
{
  App *t = tab->app;
  EditorView *v = tab->view;
  GtkSourceView *view = tab->source;
  GtkSourceLanguage *language = gtk_source_buffer_get_language(tab->buffer);

  /* The settings, then the file's own, the project's config files, the project's choice. */
  v->tabs = !t->settings.tabs_to_spaces;
  v->width = t->settings.tab_size;
  v->indent_from = N_("Settings");
  if (v->own_indent) {
    v->tabs = v->own_tabs;
    v->width = v->own_width;
    v->indent_from = N_("the file's own indentation");
  }
  if (v->config.tabs >= 0)
    v->tabs = v->config.tabs;
  if (v->config.width > 0)
    v->width = v->config.width;
  if (v->config_from)
    v->indent_from = v->config_from;
  if (t->project.indent.width > 0) {
    v->tabs = t->project.indent.tabs;
    v->width = t->project.indent.width;
    v->indent_from = N_("this project's choice");
  }
  if (language && strcmp(gtk_source_language_get_id(language), "makefile") == 0)
    v->tabs = TRUE; /* make's recipes start with a tab */

  gtk_source_view_set_tab_width(view, MAX(v->width, 1));
  gtk_source_view_set_indent_width(view, -1); /* the tab width */
  gtk_source_view_set_insert_spaces_instead_of_tabs(view, !v->tabs);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), t->settings.word_wrap ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
  guides_apply_settings(tab);
  gtk_source_buffer_set_highlight_syntax(tab->buffer, !t->settings.plain);
  gtk_source_buffer_set_style_scheme(tab->buffer, editor_style_scheme(t)); /* a new one after a rescan */
  gray_comments(tab);
  occurrences_recolor(tab);
  inlay_apply_setting(tab);
  completion_apply_setting(tab);
  blame_apply_setting(tab);
  breadcrumbs_update(tab);
  folding_apply_settings(tab);
  breakpoints_apply_settings(tab);
  gtk_widget_queue_draw(
      GTK_WIDGET(gtk_source_view_get_gutter(view, GTK_TEXT_WINDOW_LEFT))); /* the line numbers, arrows */
  gtk_widget_set_visible(v->map, t->settings.minimap && !v->large);
  if (v->overview) /* follows the minimap, or the whole file without it */
    gtk_widget_queue_draw(v->overview);
  if (lsp_has(tab))
    semantic_update(tab);                  /* code coloring may have been turned off or on */
  gtk_widget_queue_draw(GTK_WIDGET(view)); /* the indent guides and the ruler, turned off or on */
  if (tab->compare.old_side)               /* a comparison's right side is in no tab list */
    editor_view_apply_settings(tab->compare.old_side);
  if (tab->compare.folded) /* nor its folded view */
    editor_view_apply_settings(tab->compare.folded);
  sticky_apply_settings(tab);
  status_show_indent(t);
  status_show_large(t);
}

/* The problems strip ------------------------------------------------------------------------- */

#define MARK_HEIGHT 3.0

/* Whether the strip follows the minimap (shown and laid out); else it is the whole file. */
static gboolean strip_follows_map(EditorView *v)
{
  return v->map && gtk_widget_get_visible(v->map) && gtk_widget_get_mapped(v->map);
}

/* The top of line's mark on a strip height pixels high: beside the line in the minimap (a line
 * above or below the part it shows at its top or bottom edge); without the minimap, where the line
 * is in the whole file. The strip and the minimap are side by side, with the same top and height. */
static double strip_y(Tab *tab, int line, int height)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);

  if (strip_follows_map(tab->view)) {
    GtkTextView *map = GTK_TEXT_VIEW(tab->view->map);
    GtkTextIter iter;
    int y, h, top;
    gtk_text_buffer_get_iter_at_line(buffer, &iter, line);
    gtk_text_view_get_line_yrange(map, &iter, &y, &h);
    gtk_text_view_buffer_to_window_coords(map, GTK_TEXT_WINDOW_WIDGET, 0, y, NULL, &top);
    return CLAMP(top + (h - MARK_HEIGHT) / 2, 0, height - MARK_HEIGHT);
  }
  return MIN(line / (double)MAX(gtk_text_buffer_get_line_count(buffer), 1) * height, height - MARK_HEIGHT);
}

/* The line at y on the strip: the inverse of strip_y. */
static int strip_line(Tab *tab, double y, int height)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);

  if (strip_follows_map(tab->view)) {
    GtkTextView *map = GTK_TEXT_VIEW(tab->view->map);
    GtkTextIter iter;
    int buffer_y;
    gtk_text_view_window_to_buffer_coords(map, GTK_TEXT_WINDOW_WIDGET, 0, (int)y, NULL, &buffer_y);
    gtk_text_view_get_line_at_y(map, &iter, buffer_y, NULL);
    return gtk_text_iter_get_line(&iter);
  }
  return (int)(y / MAX(height, 1) * gtk_text_buffer_get_line_count(buffer));
}

#define GIT_WIDTH 3 /* the strip's left part: git's added, modified and deleted lines */

/* A mark per line with problems, beside that line in the minimap (see strip_y); errors over
 * warnings over the selected name's occurrences. Left of them, git's changes in their gutter colors,
 * a run of changed lines as one bar. */
static void draw_overview(GtkDrawingArea *area G_GNUC_UNUSED, cairo_t *cr, int width, int height, gpointer data)
{
  Tab *tab = data;
  int total = diff_gutter_line_total(tab);

  for (int line = 0; line < total; line++) {
    PalColor color, next;
    int last = line;
    if (!diff_gutter_mark(tab, line, &color))
      continue;
    while (last + 1 < total && diff_gutter_mark(tab, last + 1, &next) && next == color)
      last++;
    double top = strip_y(tab, line, height), bottom = strip_y(tab, last, height) + MARK_HEIGHT;
    gdk_cairo_set_source_rgba(cr, palette_rgba(color));
    cairo_rectangle(cr, 0, top, GIT_WIDTH, bottom - top);
    cairo_fill(cr);
    line = last;
  }
  GArray *lines[3] = { g_array_new(FALSE, FALSE, sizeof(int)), g_array_new(FALSE, FALSE, sizeof(int)),
                       g_array_new(FALSE, FALSE, sizeof(int)) };
  static const PalColor inks[3] = { PAL_FG_DIM, PAL_WARNING, PAL_ERROR };

  occurrences_lines(tab, lines[0]);
  diagnostics_lines(tab, lines[2], lines[1]);
  for (int k = 0; k < 3; k++) {
    gdk_cairo_set_source_rgba(cr, palette_rgba(inks[k]));
    for (guint i = 0; i < lines[k]->len; i++)
      cairo_rectangle(cr, GIT_WIDTH + 1, strip_y(tab, g_array_index(lines[k], int, i), height), width - GIT_WIDTH - 1,
                      MARK_HEIGHT);
    cairo_fill(cr);
    g_array_free(lines[k], TRUE);
  }
}

/* A click on the strip goes to that line (the one beside it in the minimap). */
static void on_overview_click(GtkGestureClick *click, int n G_GNUC_UNUSED, double x G_GNUC_UNUSED, double y, Tab *tab)
{
  GtkWidget *strip = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click));
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  int line = strip_line(tab, y, gtk_widget_get_height(strip));
  GtkTextIter iter;

  gtk_text_buffer_get_iter_at_line(buffer, &iter, line);
  gtk_text_buffer_place_cursor(buffer, &iter);
  editor_view_reveal_cursor(tab);
  gtk_widget_grab_focus(GTK_WIDGET(tab->source));
}

/* The strip is drawn again when the minimap scrolls (notify::vadjustment: when it gets a new one). */
static void watch_map_scroll(GObject *map, GParamSpec *spec G_GNUC_UNUSED, GtkWidget *strip)
{
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(map));

  if (adjustment)
    g_signal_connect_object(adjustment, "value-changed", G_CALLBACK(gtk_widget_queue_draw), strip, G_CONNECT_SWAPPED);
}

void editor_view_show_problems(Tab *tab)
{
  if (!tab || !tab->view)
    return;
  if (tab->view->overview)
    gtk_widget_queue_draw(tab->view->overview);
  if (tab->view->map)
    gtk_widget_queue_draw(tab->view->map);
  if (tab->source)
    gtk_widget_queue_draw(GTK_WIDGET(tab->source));
}

/* The minimap -------------------------------------------------------------------------------- */

#define TCODE_TYPE_MAP (tcode_map_get_type())
G_DECLARE_FINAL_TYPE(TcodeMap, tcode_map, TCODE, MAP, GtkSourceMap)

struct _TcodeMap {
  GtkSourceMap parent;
  Tab *tab;
  GArray *lines[2]; /* int: the warnings' and errors' lines, kept between frames */
};

G_DEFINE_FINAL_TYPE(TcodeMap, tcode_map, GTK_SOURCE_TYPE_MAP)

static int compare_ints(gconstpointer a, gconstpointer b)
{
  return *(const int *)a - *(const int *)b;
}

static void tcode_map_snapshot_layer(GtkTextView *view, GtkTextViewLayer layer, GtkSnapshot *snapshot)
{
  TcodeMap *self = TCODE_MAP(view);

  GTK_TEXT_VIEW_CLASS(tcode_map_parent_class)->snapshot_layer(view, layer, snapshot);

  if (layer != GTK_TEXT_VIEW_LAYER_ABOVE_TEXT || !self->tab || !self->tab->view || self->tab->view->loading ||
      !self->tab->view->diagnostics || self->tab->view->diagnostics->len == 0)
    return;
  Tab *tab = self->tab;
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GArray **lines = self->lines; /* lines[0] = warnings, lines[1] = errors */
  for (int k = 0; k < 2; k++) {
    if (!lines[k])
      lines[k] = g_array_new(FALSE, FALSE, sizeof(int));
    g_array_set_size(lines[k], 0);
  }
  diagnostics_lines(tab, lines[1], lines[0]);
  g_array_sort(lines[0], compare_ints);
  g_array_sort(lines[1], compare_ints);

  int total_lines = gtk_text_buffer_get_line_count(buffer);
  float map_w = (float)gtk_widget_get_width(GTK_WIDGET(view));
  GdkRGBA edge_rgba[2] = { *palette_rgba(PAL_WARNING), *palette_rgba(PAL_ERROR) };
  GdkRGBA bg_rgba[2] = { edge_rgba[0], edge_rgba[1] };
  bg_rgba[0].alpha = 0.35f;
  bg_rgba[1].alpha = 0.40f;

  /* Errors first (k=1), then warnings on the lines without an error: the error's color wins. */
  for (int k = 1; k >= 0; k--) {
    for (guint i = 0; i < lines[k]->len; i++) {
      int line_idx = g_array_index(lines[k], int, i);
      if (line_idx < 0 || line_idx >= total_lines || (i > 0 && g_array_index(lines[k], int, i - 1) == line_idx))
        continue;
      if (k == 0 && lines[1]->len && bsearch(&line_idx, lines[1]->data, lines[1]->len, sizeof(int), compare_ints))
        continue;

      GtkTextIter iter;
      int y, h;
      gtk_text_buffer_get_iter_at_line(buffer, &iter, line_idx);
      gtk_text_view_get_line_yrange(view, &iter, &y, &h);
      int draw_h = MAX(h, 2);

      /* Highlight across the full minimap line */
      graphene_rect_t row_rect = GRAPHENE_RECT_INIT(0.0f, (float)y, map_w, (float)draw_h);
      gtk_snapshot_append_color(snapshot, &bg_rgba[k], &row_rect);

      /* Solid indicator on the right edge */
      graphene_rect_t edge_rect = GRAPHENE_RECT_INIT(map_w - 3.0f, (float)y, 3.0f, (float)draw_h);
      gtk_snapshot_append_color(snapshot, &edge_rgba[k], &edge_rect);
    }
  }
}

static void tcode_map_finalize(GObject *object)
{
  TcodeMap *self = TCODE_MAP(object);

  for (int k = 0; k < 2; k++)
    if (self->lines[k])
      g_array_free(self->lines[k], TRUE);
  G_OBJECT_CLASS(tcode_map_parent_class)->finalize(object);
}

/* The minimap's glyphs at their own, fractional width. Rounded to whole pixels (GTK does on Windows),
 * each of the 80 columns GtkSourceMap makes room for is a pixel at least: 84 px wide instead of 58.
 * GTK sets the rounding again when the style or the font settings change. */
static void unround_glyphs(GtkWidget *map)
{
  pango_context_set_round_glyph_positions(gtk_widget_get_pango_context(map), FALSE);
  pango_context_set_round_glyph_positions(gtk_text_view_get_ltr_context(GTK_TEXT_VIEW(map)), FALSE);
  pango_context_set_round_glyph_positions(gtk_text_view_get_rtl_context(GTK_TEXT_VIEW(map)), FALSE);
}

static void tcode_map_css_changed(GtkWidget *widget, GtkCssStyleChange *change)
{
  GTK_WIDGET_CLASS(tcode_map_parent_class)->css_changed(widget, change);
  unround_glyphs(widget);
}

static void tcode_map_system_setting_changed(GtkWidget *widget, GtkSystemSetting setting)
{
  GTK_WIDGET_CLASS(tcode_map_parent_class)->system_setting_changed(widget, setting);
  unround_glyphs(widget);
}

#ifdef G_OS_WIN32
/* GtkSourceView draws the minimap in its BuilderBlocks font, which it adds through fontconfig: Windows'
 * GTK has none, and draws the code in tiny letters instead. Its file is in GtkSourceView's share/
 * (MSYS2's, or the one packaging/windows/build.sh puts beside t-code). */
static void add_blocks_font(void)
{
  for (const char *const *dir = g_get_system_data_dirs(); *dir; dir++) {
    char *file = g_build_filename(*dir, "gtksourceview-5", "fonts", "BuilderBlocks.ttf", NULL);
    gboolean added = g_file_test(file, G_FILE_TEST_IS_REGULAR) &&
                     pango_font_map_add_font_file(pango_cairo_font_map_get_default(), file, NULL);
    g_free(file);
    if (added)
      return;
  }
}
#endif

static void tcode_map_class_init(TcodeMapClass *klass)
{
  G_OBJECT_CLASS(klass)->finalize = tcode_map_finalize;
  GTK_WIDGET_CLASS(klass)->css_changed = tcode_map_css_changed;
  GTK_WIDGET_CLASS(klass)->system_setting_changed = tcode_map_system_setting_changed;
  GTK_TEXT_VIEW_CLASS(klass)->snapshot_layer = tcode_map_snapshot_layer;
#ifdef G_OS_WIN32
  add_blocks_font(); /* once, before the first minimap */
#endif
}

static void tcode_map_init(TcodeMap *self)
{
  unround_glyphs(GTK_WIDGET(self));
}

static GtkWidget *tcode_map_new(Tab *tab)
{
  TcodeMap *map = g_object_new(TCODE_TYPE_MAP, NULL);
  map->tab = tab;
  return GTK_WIDGET(map);
}

/* The page ----------------------------------------------------------------------------------- */

GtkWidget *editor_page(void)
{
  GtkWidget *page = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

  gtk_widget_add_css_class(page, "tcode-editor");
  return page;
}

GtkSourceStyleScheme *editor_style_scheme(App *t)
{
  static gboolean styled;

  if (!styled) {
    init_look(t);
    styled = TRUE;
  }
  return palette_scheme(t);
}

/* The editor's right-click menu: after GTK's own (cut, copy, paste), commands of the command
 * palette for the code under the cursor. */
static const char *const menu_commands[][2] = {
  { "Quick Fix…", "Quick Fix…" },
  { NULL, NULL },
  { "Go to Definition", "Go to Definition" },
  { "Find All References", "Find All References" },
  { "Show Call Hierarchy", "Show Call Hierarchy" },
  { "Go to Symbol…", "Go to Symbol in File…" },
  { "Switch Source / Header", "Switch Source / Header" },
  { "Rename Symbol…", "Rename Symbol" },
  { "Format Document", "Format Document" },
  { NULL, NULL },
  { "Toggle Line Comment", "Toggle Line Comment" },
  { NULL, NULL },
  { "Toggle Breakpoint", "Debug: Toggle Breakpoint" },
  { "Add to Watch", "Debug: Add to Watch" },
  { NULL, NULL },
  { "Compare with HEAD", "Git: Compare with HEAD" },
  { "File History…", "Git: File History…" },
};

static void on_menu_command(GSimpleAction *action G_GNUC_UNUSED, GVariant *name, Tab *tab)
{
  select_tab(tab); /* the commands work on the current tab */
  run_command(tab->app, g_variant_get_string(name, NULL));
}

/* A right click outside the selection puts the cursor there first, so that the menu's commands
 * are about what was clicked (GtkTextView leaves it where it was). */
static void on_menu_press(GtkGestureClick *click, int n G_GNUC_UNUSED, double x, double y, Tab *tab)
{
  GtkTextView *view = GTK_TEXT_VIEW(tab->source);
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter at, start, end;
  int bx, by;

  gtk_text_view_window_to_buffer_coords(view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
  gtk_text_view_get_iter_at_location(view, &at, bx, by);
  if (!gtk_text_buffer_get_selection_bounds(buffer, &start, &end) || !gtk_text_iter_in_range(&at, &start, &end))
    gtk_text_buffer_place_cursor(buffer, &at);
  /* The click is ours and the menu is opened by hand: letting the click on to GTK's own handler
   * did not open it. */
  gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
  gtk_widget_activate_action(GTK_WIDGET(view), "menu.popup", NULL);
}

static void attach_menu(Tab *tab)
{
  GMenu *menu = g_menu_new(), *section = g_menu_new();
  GSimpleActionGroup *group = g_simple_action_group_new();
  GSimpleAction *action = g_simple_action_new("run", G_VARIANT_TYPE_STRING);
  GtkGesture *press = gtk_gesture_click_new();

  g_signal_connect(action, "activate", G_CALLBACK(on_menu_command), tab);
  g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(action));
  gtk_widget_insert_action_group(GTK_WIDGET(tab->source), "editor", G_ACTION_GROUP(group));
  for (size_t i = 0; i < G_N_ELEMENTS(menu_commands); i++) {
    if (!menu_commands[i][0]) {
      g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
      g_object_unref(section);
      section = g_menu_new();
      continue;
    }
    GMenuItem *item = g_menu_item_new(menu_commands[i][0], NULL);
    g_menu_item_set_action_and_target(item, "editor.run", "s", menu_commands[i][1]);
    g_menu_append_item(section, item);
    g_object_unref(item);
  }
  g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
  gtk_text_view_set_extra_menu(GTK_TEXT_VIEW(tab->source), G_MENU_MODEL(menu));
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(press), GDK_BUTTON_SECONDARY);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(press), GTK_PHASE_CAPTURE);
  g_signal_connect(press, "pressed", G_CALLBACK(on_menu_press), tab);
  gtk_widget_add_controller(GTK_WIDGET(tab->source), GTK_EVENT_CONTROLLER(press));
  g_object_unref(section);
  g_object_unref(menu);
  g_object_unref(action);
  g_object_unref(group);
}

Tab *editor_view_detached(Tab *like, const char *text)
{
  Tab *tab = detached_tab(like->app, TAB_EDITOR, g_object_ref_sink(editor_page()));
  GtkTextIter start;

  editor_view_init(tab, TRUE);
  tab->compare.with = g_strdup(like->compare.with ? like->compare.with : like->path);
  tab->view->own_indent = like->view->own_indent;
  tab->view->own_tabs = like->view->own_tabs;
  tab->view->own_width = like->view->own_width;
  tab->view->config = like->view->config;
  gtk_source_buffer_set_language(tab->buffer, gtk_source_buffer_get_language(like->buffer));
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer), text, -1);
  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(tab->buffer), &start);
  gtk_text_buffer_place_cursor(GTK_TEXT_BUFFER(tab->buffer), &start);
  editor_view_apply_settings(tab);
  return tab;
}

void editor_view_init(Tab *tab, gboolean readonly)
{
  App *t = tab->app;
  EditorView *v = g_new0(EditorView, 1);
  GtkWidget *page = tab->page;
  GtkWidget *scrolled = gtk_scrolled_window_new();
  GtkSourceBuffer *buffer;
  GtkSourceView *view;

  v->config = (IndentStyle){ -1, 0 }; /* until loaded */

  buffer = gtk_source_buffer_new(NULL);
  gtk_source_buffer_set_style_scheme(buffer, editor_style_scheme(t));
  gtk_source_buffer_set_highlight_matching_brackets(buffer, TRUE);
  /* The buffer holds the file exactly, its last line break too (shown as an empty last line):
   * what is saved, what clangd gets and what the diff gutter compares are the same text. */
  gtk_source_buffer_set_implicit_trailing_newline(buffer, FALSE);
  view = guides_view_new(tab, buffer); /* our reference to the buffer stays the tab's */

  tab->view = v;
  tab->source = view;
  tab->buffer = buffer;
  v->tab = tab;
  v->readonly = readonly;
  v->file = gtk_source_file_new();
  v->cancel = g_cancellable_new();
  v->next_waiters = g_array_new(FALSE, FALSE, sizeof(SaveWaiter));
  editing_attach(tab);
  multicursor_attach(tab);
  occurrences_attach(tab);
  diff_gutter_attach(tab);
  folding_attach(tab);
  breakpoints_attach(tab);
  testing_marks_attach(tab);
  hover_attach(tab);
  debug_hover_attach(tab);
  completion_attach(tab);
  inlay_attach(tab);
  blame_attach(tab);
  conflicts_attach(tab);
  symbols_attach(tab);
  snippets_attach(tab);
  navigate_attach(tab);
  attach_menu(tab);

  gtk_widget_add_css_class(GTK_WIDGET(view), "tcode-source");
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(view), !readonly);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 4);
  gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 200); /* the last line can come up from the bottom */
  gtk_source_view_set_show_line_numbers(view, FALSE);        /* folding.c's: they leave folded lines out */
  gtk_source_view_set_highlight_current_line(view, TRUE);
  gtk_source_view_set_auto_indent(view, TRUE);
  gtk_source_view_set_indent_on_tab(view, TRUE);
  /* Tab / Shift+Tab move between a completed function's parameters: GtkSourceView only does
   * that for pushed snippets with this on (it has no snippet files of its own to expand). */
  gtk_source_view_set_enable_snippets(view, TRUE);
  gtk_source_view_set_smart_backspace(view, TRUE);
  gtk_source_view_set_smart_home_end(view, GTK_SOURCE_SMART_HOME_END_BEFORE);

  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(view));
  v->overlay = gtk_overlay_new(); /* the find bar goes over the text */
  gtk_overlay_set_child(GTK_OVERLAY(v->overlay), scrolled);
  gtk_widget_set_vexpand(v->overlay, TRUE);
  v->column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_hexpand(v->column, TRUE);
  gtk_box_append(GTK_BOX(v->column), v->overlay);
  breadcrumbs_attach(tab);
  gtk_box_append(GTK_BOX(page), v->column);

  v->map = tcode_map_new(tab);
  gtk_source_map_set_view(GTK_SOURCE_MAP(v->map), view);
  gtk_widget_add_css_class(v->map, "tcode-minimap");
  gtk_box_append(GTK_BOX(page), v->map);

  GtkGesture *click = gtk_gesture_click_new();
  v->overview = gtk_drawing_area_new();
  gtk_widget_set_size_request(v->overview, OVERVIEW_WIDTH, -1);
  gtk_widget_add_css_class(v->overview, "tcode-overview");
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(v->overview), draw_overview, tab, NULL);
  g_signal_connect(click, "pressed", G_CALLBACK(on_overview_click), tab);
  gtk_widget_add_controller(v->overview, GTK_EVENT_CONTROLLER(click));
  gtk_box_append(GTK_BOX(page), v->overview);
  /* The marks move with the minimap: it scrolls with the view, and has its own adjustment. */
  g_signal_connect_object(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scrolled)), "value-changed",
                          G_CALLBACK(gtk_widget_queue_draw), v->overview, G_CONNECT_SWAPPED);
  g_signal_connect_object(v->map, "notify::vadjustment", G_CALLBACK(watch_map_scroll), v->overview, 0);
  watch_map_scroll(G_OBJECT(v->map), NULL, v->overview);
  g_signal_connect_object(buffer, "changed", G_CALLBACK(gtk_widget_queue_draw), v->overview, G_CONNECT_SWAPPED);
  sticky_attach(tab);    /* over the text's top */
  signature_attach(tab); /* in the overlay */
  editor_view_apply_settings(tab);
}

void editor_view_free(EditorView *v)
{
  if (!v)
    return;
  g_cancellable_cancel(v->cancel); /* loads and saves in flight drop their answer */
  signature_free(v->signature);
  semantic_free(v->semantic); /* cancel debounce before closing its LSP document */
  inlay_free(v->inlay);
  blame_free(v->blame);
  conflicts_free(v->conflicts);
  symbols_free(v->symbols);
  v->semantic = NULL;
  lsp_close(v->tab);
  diagnostics_clear(v->tab);
  occurrences_free(v->occurrences);
  multicursor_free(v->multi);
  findbar_free(v->find);
  diff_gutter_free(v->diff);
  folding_free(v->folding);
  breakpoints_free(v->breakpoints);
  testing_marks_free(v->test_marks);
  sticky_free(v->sticky);
  g_free(v->closers);
  for (guint i = 0; i < v->next_waiters->len; i++) {
    SaveWaiter *w = &g_array_index(v->next_waiters, SaveWaiter, i);
    w->func(w->data, FALSE);
  }
  g_array_free(v->next_waiters, TRUE);
  if (v->monitor) {
    g_file_monitor_cancel(v->monitor);
    g_object_unref(v->monitor);
  }
  g_clear_handle_id(&v->autosave_id, g_source_remove);
  g_clear_handle_id(&v->reload_id, g_source_remove);
  g_clear_handle_id(&v->scroll_id, g_source_remove);
  g_clear_handle_id(&v->recovery_id, g_source_remove);
  g_signal_handlers_disconnect_by_data(v->tab->buffer, v->tab);
  g_object_unref(v->tab->buffer); /* the page went first: the tab still holds it */
  g_object_unref(v->cancel);
  g_object_unref(v->file);
  g_free(v->etag);
  g_free(v->mark);
  g_free(v);
}
