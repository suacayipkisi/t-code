/*
 * Markdown preview tabs (see preview.h): the file becomes text with tags in one read-only
 * GtkTextView (markdown.c, view.c), no browser engine, so a preview costs about what its text does.
 * Formulas are drawn by math.c. Links open (anchors scroll to their heading, Markdown files open as previews, other files in an
 * editor, the rest in the browser). The preview follows the file as it is saved, keeping its
 * scroll position.
 */
#include "editor/preview/state.h"

#include "application/i18n.h"
#include "editor/editor.h"
#include "editor/tabs.h"
#include "window/palette.h"
#include "window/statusbar.h"
#include "window/terminal.h"

#include <string.h>

static const char *const css =
    ".tcode-preview, .tcode-preview text { background: var(--tc-panel); color: var(--tc-fg); }"
    /* the selection is drawn below the text (view.c's draw_selection), as one band across the column */
    ".tcode-preview text selection { background: transparent; color: inherit; }"
    ".tcode-preview .tcode-copy-code { min-width: 24px; min-height: 24px; padding: 2px; border-radius: 6px;"
    "  background: var(--tc-raised); border: 1px solid var(--tc-border); }";

gboolean is_markdown(const char *path)
{
  static const char *const extensions[] = { ".md", ".markdown", ".mdown", ".mkd", NULL };
  const char *ext = strrchr(path, '.');

  for (int i = 0; ext && extensions[i]; i++)
    if (g_ascii_strcasecmp(ext, extensions[i]) == 0)
      return TRUE;
  return FALSE;
}

/* Whether path's extension is one of extensions (lower case, with their dots). */
static gboolean has_extension(const char *path, const char *const *extensions)
{
  const char *ext = strrchr(path, '.');

  for (int i = 0; ext && extensions[i]; i++)
    if (g_ascii_strcasecmp(ext, extensions[i]) == 0)
      return TRUE;
  return FALSE;
}

gboolean is_image(const char *path)
{
  static const char *const extensions[] = { ".png", ".jpg", ".jpeg", ".gif",  ".webp", ".bmp",
                                            ".ico", ".tif", ".tiff", ".avif", ".jxl",  NULL };

  return has_extension(path, extensions);
}

gboolean is_html(const char *path)
{
  static const char *const extensions[] = { ".html", ".htm", ".xhtml", NULL };

  return has_extension(path, extensions);
}

/* The browser answered: a failure says so in the status bar. */
static void on_browser_opened(GObject *launcher, GAsyncResult *result, gpointer data)
{
  GError *error = NULL;

  if (!gtk_file_launcher_launch_finish(GTK_FILE_LAUNCHER(launcher), result, &error) &&
      !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
    char *said = g_strdup_printf(_("No browser opened the file: %s"), error->message);
    g_warning("no browser opened the file: %s", error->message);
    status_say(data, said);
    g_free(said);
  }
  g_clear_error(&error);
}

void open_in_browser(App *t, const char *path)
{
  GFile *file;
  GtkFileLauncher *launcher;

  if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR))
    return;
  file = g_file_new_for_path(path);
  launcher = gtk_file_launcher_new(file);
  gtk_file_launcher_launch(launcher, t->window, NULL, on_browser_opened, t);
  g_object_unref(launcher);
  g_object_unref(file);
}

gboolean has_preview(const char *path)
{
  static const char *const svg[] = { ".svg", NULL };

  return is_markdown(path) || has_extension(path, svg) || (is_html(path) && preview_web_available());
}

/* Rendering ---------------------------------------------------------------------------------- */

static void clear_links(Preview *p)
{
  for (guint i = 0; i < p->links->len; i++) {
    g_free(g_array_index(p->links, Link, i).url);
    g_free(g_array_index(p->links, Link, i).title);
  }
  g_array_set_size(p->links, 0);
}

/* Shows the file again from the top line it showed before. */
static void reload(Preview *p)
{
  GdkRectangle visible;
  GtkTextIter iter;
  int top_line = -1;

  if (p->webkit) {
    preview_web_reload(p);
    return;
  }
  if (gtk_text_buffer_get_char_count(p->buffer) > 0 && !p->from_top) {
    gtk_text_view_get_visible_rect(p->view, &visible);
    gtk_text_view_get_line_at_y(p->view, &iter, visible.y, NULL);
    top_line = gtk_text_iter_get_line(&iter);
  }
  p->from_top = FALSE;
  g_ptr_array_set_size(p->tables, 0);
  g_ptr_array_set_size(p->pictures, 0);
  g_array_set_size(p->code_spans, 0);
  g_array_set_size(p->blocks, 0);
  g_array_set_size(p->details, 0);
  clear_links(p);
  p->hovered = -1;
  g_hash_table_remove_all(p->anchors);
  gtk_text_buffer_set_text(p->buffer, "", 0);
  preview_render(p);
  gtk_text_buffer_get_start_iter(p->buffer, &iter);
  gtk_text_buffer_place_cursor(p->buffer, &iter);
  preview_update_layout(p, p->width); /* 0: the view's width, once it has one */
  if (top_line > 0) {
    gtk_text_buffer_get_iter_at_line(p->buffer, &iter, top_line);
    GtkTextMark *mark = gtk_text_buffer_get_mark(p->buffer, "t-code-top");
    if (mark)
      gtk_text_buffer_move_mark(p->buffer, mark, &iter);
    else
      mark = gtk_text_buffer_create_mark(p->buffer, "t-code-top", &iter, TRUE);
    gtk_text_view_scroll_to_mark(p->view, mark, 0, TRUE, 0, 0);
  }
}

/* on_file_changed()'s timeout. */
static gboolean reload_now(gpointer data)
{
  Preview *p = data;

  p->reload_id = 0;
  reload(p);
  return G_SOURCE_REMOVE;
}

void preview_sized(Preview *p)
{
  if (!p->render_pending)
    return;
  p->render_pending = FALSE;
  g_clear_handle_id(&p->reload_id, g_source_remove);
  p->reload_id = g_idle_add_full(G_PRIORITY_HIGH_IDLE, reload_now, p, NULL); /* not while it is being sized */
}

void preview_reload_later(Preview *p)
{
  g_clear_handle_id(&p->reload_id, g_source_remove);
  p->reload_id = g_timeout_add(150, reload_now, p);
}

/* The file was saved: show it again shortly, once for a burst of changes. */
static void on_file_changed(GFileMonitor *monitor G_GNUC_UNUSED, GFile *file G_GNUC_UNUSED, GFile *other G_GNUC_UNUSED,
                            GFileMonitorEvent event, Preview *p)
{
  if (event == G_FILE_MONITOR_EVENT_DELETED || event == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED)
    return;
  preview_reload_later(p);
}

/* Details -------------------------------------------------------------------------------------- */

void preview_show_details(Preview *p, Details *details)
{
  GtkTextIter from, to;

  if (details->summary < 0 || details->content < 0 || details->end < details->content)
    return; /* no summary to click: it stays open */
  gtk_text_buffer_get_iter_at_offset(p->buffer, &from, details->summary);
  GSList *tags = gtk_text_iter_get_tags(&from); /* the line's indent among them: the new arrow keeps them */
  to = from;
  gtk_text_iter_forward_char(&to);
  gtk_text_buffer_delete(p->buffer, &from, &to);
  gtk_text_buffer_insert(p->buffer, &from, details->open ? "▼" : "▶", -1);
  gtk_text_buffer_get_iter_at_offset(p->buffer, &from, details->summary);
  to = from;
  gtk_text_iter_forward_char(&to);
  for (GSList *tag = tags; tag; tag = tag->next)
    gtk_text_buffer_apply_tag(p->buffer, tag->data, &from, &to);
  g_slist_free(tags);
  gtk_text_buffer_apply_tag_by_name(p->buffer, "bold", &from, &to);
  gtk_text_buffer_apply_tag_by_name(p->buffer, "base", &from, &to);
  gtk_text_buffer_get_iter_at_offset(p->buffer, &from, details->content);
  gtk_text_buffer_get_iter_at_offset(p->buffer, &to, details->end);
  if (details->open)
    gtk_text_buffer_remove_tag_by_name(p->buffer, "hidden", &from, &to);
  else
    gtk_text_buffer_apply_tag_by_name(p->buffer, "hidden", &from, &to);
}

/* The <details> whose summary is at offset, or NULL. */
static Details *details_at(Preview *p, int offset)
{
  for (guint i = 0; i < p->details->len; i++) {
    Details *details = &g_array_index(p->details, Details, i);
    if (details->summary >= 0 && offset >= details->summary && offset < details->content)
      return details;
  }
  return NULL;
}

/* Links -------------------------------------------------------------------------------------- */

/* The link at a point of the view, or NULL. */
static const Link *link_at(Preview *p, double x, double y)
{
  GtkTextIter iter;
  int bx, by;

  gtk_text_view_window_to_buffer_coords(p->view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
  if (!gtk_text_view_get_iter_at_location(p->view, &iter, bx, by) ||
      !gtk_text_iter_has_tag(&iter, gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(p->buffer), "link")))
    return NULL;
  int offset = gtk_text_iter_get_offset(&iter);
  for (guint i = 0; i < p->links->len; i++) {
    const Link *link = &g_array_index(p->links, Link, i);
    if (offset >= link->start && offset < link->end)
      return link;
  }
  return NULL;
}

/* Web pages and mail only: a README's link to another scheme could start any program registered for it. */
gboolean preview_launchable(const char *url)
{
  const char *scheme = g_uri_peek_scheme(url); /* lowercase, GLib's own */

  return scheme && (strcmp(scheme, "http") == 0 || strcmp(scheme, "https") == 0 || strcmp(scheme, "mailto") == 0);
}

/* Anchors scroll to their heading, Markdown files open as previews, other local files in an
 * editor, web pages and mail addresses in the default app; other links are not followed. */
void preview_follow(Preview *p, const char *url)
{
  if (p->on_link && p->on_link(url, p->link_data))
    return;
  char *path = preview_local_path(p->dir, url);

  if (url[0] == '#') {
    char *slug = g_uri_unescape_string(url + 1, NULL);
    gpointer offset;
    if (slug && g_hash_table_lookup_extended(p->anchors, slug, NULL, &offset)) {
      GtkTextIter iter;
      gtk_text_buffer_get_iter_at_offset(p->buffer, &iter, GPOINTER_TO_INT(offset));
      gtk_text_view_scroll_to_iter(p->view, &iter, 0, TRUE, 0, 0);
    }
    g_free(slug);
  } else if (path && is_markdown(path) && g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
    open_preview(p->app, path);
  } else if (path && g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
    open_file(p->app, path);
  } else if (!path && !preview_launchable(url)) {
    status_say(p->app, _("Only web and mail links open from a preview"));
  } else if (!path) {
    GtkUriLauncher *launcher = gtk_uri_launcher_new(url);
    gtk_uri_launcher_launch(launcher, p->app->window, NULL, NULL, NULL);
    g_object_unref(launcher);
  }
  g_free(path);
}

/* The offset of the text at a point of the view, or -1. */
static int offset_at(Preview *p, double x, double y)
{
  GtkTextIter iter;
  int bx, by;

  gtk_text_view_window_to_buffer_coords(p->view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
  return gtk_text_view_get_iter_at_location(p->view, &iter, bx, by) ? gtk_text_iter_get_offset(&iter) : -1;
}

static void on_click(GtkGestureClick *gesture G_GNUC_UNUSED, int n_press, double x, double y, Preview *p)
{
  gboolean plain = n_press == 1 && !gtk_text_buffer_get_has_selection(p->buffer);
  const Link *link = plain ? link_at(p, x, y) : NULL;
  Details *details = plain && !link ? details_at(p, offset_at(p, x, y)) : NULL;

  if (details) { /* a summary: its details open or close */
    details->open = !details->open;
    preview_show_details(p, details);
  } else if (link) {
    char *url = g_strdup(link->url); /* following it may show the file again */
    preview_follow(p, url);
    g_free(url);
  }
}

/* Underlines the link at index (-1: none) and only it: the one under the pointer. */
static void hover_link(Preview *p, int index)
{
  GtkTextIter from, to;

  if (index == p->hovered)
    return;
  if (p->hovered >= 0 && (guint)p->hovered < p->links->len) {
    const Link *old = &g_array_index(p->links, Link, p->hovered);
    gtk_text_buffer_get_iter_at_offset(p->buffer, &from, old->start);
    gtk_text_buffer_get_iter_at_offset(p->buffer, &to, old->end);
    gtk_text_buffer_remove_tag_by_name(p->buffer, "link-hover", &from, &to);
  }
  p->hovered = index;
  if (index >= 0) {
    const Link *link = &g_array_index(p->links, Link, index);
    gtk_text_buffer_get_iter_at_offset(p->buffer, &from, link->start);
    gtk_text_buffer_get_iter_at_offset(p->buffer, &to, link->end);
    gtk_text_buffer_apply_tag_by_name(p->buffer, "link-hover", &from, &to);
  }
}

/* The hand over links, and the link underlined. */
static void on_motion(GtkEventControllerMotion *motion G_GNUC_UNUSED, double x, double y, Preview *p)
{
  const Link *link = link_at(p, x, y);
  gboolean over = link != NULL;

  hover_link(p, link ? (int)(link - &g_array_index(p->links, Link, 0)) : -1);
  if (over != p->over_link) {
    p->over_link = over;
    gtk_widget_set_cursor_from_name(GTK_WIDGET(p->view), over ? "pointer" : "text");
  }
  preview_hover_code(p, x, y);
}

static void on_leave(GtkEventControllerMotion *motion G_GNUC_UNUSED, Preview *p)
{
  hover_link(p, -1);
  preview_hover_code(p, -1, -1);
}

/* Over a link: its title, else where it goes. */
static gboolean on_query_tooltip(GtkWidget *view G_GNUC_UNUSED, int x, int y, gboolean keyboard, GtkTooltip *tooltip,
                                 Preview *p)
{
  const Link *link = keyboard ? NULL : link_at(p, x, y);

  if (!link)
    return FALSE;
  gtk_tooltip_set_text(tooltip, link->title && *link->title ? link->title : link->url);
  return TRUE;
}

/* Tabs --------------------------------------------------------------------------------------- */

void preview_free(Preview *p)
{
  g_clear_handle_id(&p->reload_id, g_source_remove);
  g_clear_handle_id(&p->keep_id, g_source_remove);
  g_clear_handle_id(&p->end_id, g_source_remove);
  if (p->monitor) {
    g_file_monitor_cancel(p->monitor);
    g_object_unref(p->monitor);
  }
  if (!p->buffer) { /* an HTML preview: none of the text's fields */
    preview_web_free(p);
    g_free(p->path);
    g_free(p->dir);
    g_free(p);
    return;
  }
  g_cancellable_cancel(p->cancel); /* the background fetches: their answers find no preview */
  g_object_unref(p->cancel);
  clear_links(p);
  g_array_free(p->links, TRUE);
  g_array_free(p->code_spans, TRUE);
  g_array_free(p->blocks, TRUE);
  g_hash_table_destroy(p->anchors);
  g_hash_table_destroy(p->colors);
  g_clear_pointer(&p->code, g_hash_table_unref);
  g_clear_pointer(&p->widths, g_hash_table_unref);
  g_free(p->measured);
  g_ptr_array_free(p->tables, TRUE);
  g_ptr_array_free(p->pictures, TRUE);
  g_hash_table_destroy(p->rises);
  g_hash_table_destroy(p->spacers);
  g_hash_table_destroy(p->tab_tags);
  g_hash_table_destroy(p->remote);
  g_queue_clear_full(&p->web_waiting, g_free);
  g_array_free(p->details, TRUE);
  g_free(p->path);
  g_free(p->text);
  g_free(p->dir);
  g_free(p);
}

void preview_restyle(Tab *tab)
{
  if (!tab->preview || !tab->preview->buffer)
    return;                                         /* an HTML page keeps its own colors */
  g_clear_pointer(&tab->preview->measured, g_free); /* code gets the new theme's colors */
  preview_color_tags(tab->preview->buffer);
  reload(tab->preview); /* code blocks colored with the new scheme */
}

void preview_set_zoom(Tab *tab, double scale)
{
  if (tab->preview && !tab->preview->buffer) {
    tab->preview->scale = scale;
    preview_web_zoom(tab->preview);
  } else if (tab->preview) {
    tab->preview->scale = scale;
    reload(tab->preview); /* the tables' cells and columns are sized at the text size */
  }
}

gboolean preview_is_web(Tab *tab)
{
  return tab->preview && !tab->preview->buffer;
}

/* "Open as Text": the file the preview shows, in an editor. */
static void on_open_text(GSimpleAction *action G_GNUC_UNUSED, GVariant *parameter G_GNUC_UNUSED, gpointer data)
{
  Preview *p = data;

  if (p->path && g_file_test(p->path, G_FILE_TEST_IS_REGULAR))
    open_file(p->app, p->path);
}

GAction *preview_open_text_action(Preview *p, GtkWidget *widget)
{
  GSimpleActionGroup *group = g_simple_action_group_new();
  GSimpleAction *action = g_simple_action_new("open-text", NULL);

  g_signal_connect(action, "activate", G_CALLBACK(on_open_text), p);
  g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(action));
  g_object_unref(action); /* the group holds it, and the widget the group */
  gtk_widget_insert_action_group(widget, "preview", G_ACTION_GROUP(group));
  g_object_unref(group);
  return G_ACTION(action);
}

/* A preview's view in a scrolled window (returned), not yet showing anything. */
static GtkWidget *preview_new(App *t, Preview *p)
{
  GtkWidget *scrolled = gtk_scrolled_window_new();
  GtkGesture *click = gtk_gesture_click_new();
  GtkEventController *motion = gtk_event_controller_motion_new();

  palette_add_css(css);
  p->app = t;
  p->scale = t->settings.preview_scale;
  p->links = g_array_new(FALSE, FALSE, sizeof(Link));
  p->code_spans = g_array_new(FALSE, FALSE, sizeof(CodeSpan));
  p->blocks = g_array_new(FALSE, FALSE, sizeof(Block));
  p->hovered = -1;
  p->anchors = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  p->colors = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  p->tables = g_ptr_array_new_with_free_func(preview_table_free);
  p->pictures = g_ptr_array_new();
  p->rises = g_hash_table_new(NULL, NULL);
  p->spacers = g_hash_table_new(NULL, NULL);
  p->tab_tags = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  p->remote = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, preview_remote_free);
  p->cancel = g_cancellable_new();
  p->details = g_array_new(FALSE, FALSE, sizeof(Details));
  p->buffer = gtk_text_buffer_new(NULL);
  PangoFontDescription *font = pango_font_description_from_string(t->settings.font ? t->settings.font : DEFAULT_FONT);
  const char *family = pango_font_description_get_family(font);
  char *families = g_strconcat(family ? family : "monospace", ",monospace", NULL); /* when it is not installed */
  preview_create_tags(p->buffer, families);
  g_free(families);
  pango_font_description_free(font);
  p->view = preview_view_new(p);
  g_object_unref(p->buffer); /* the view holds it */
  gtk_text_view_set_editable(p->view, FALSE);
  gtk_text_view_set_cursor_visible(p->view, FALSE);
  gtk_text_view_set_wrap_mode(p->view, GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_pixels_inside_wrap(p->view, 5);
  gtk_text_view_set_left_margin(p->view, MARGIN);
  gtk_text_view_set_right_margin(p->view, MARGIN);
  gtk_text_view_set_top_margin(p->view, 24);
  gtk_text_view_set_bottom_margin(p->view, 48);
  gtk_widget_add_css_class(GTK_WIDGET(p->view), "tcode-preview");
  /* Nothing is wider than the view (code blocks wrap, images and tables are sized to it), but
   * GtkTextView measures lines with a hanging indent (list items) a few pixels too wide: no
   * horizontal scrollbar for those. EXTERNAL, not NEVER, which would make the view's width the
   * scrolled window's minimum. */
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), p->image ? GTK_POLICY_AUTOMATIC : GTK_POLICY_EXTERNAL,
                                 GTK_POLICY_AUTOMATIC); /* an image at its size may be wider than the view */
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(p->view));
  gtk_widget_set_hexpand(scrolled, TRUE);
  gtk_widget_set_vexpand(scrolled, TRUE);
  g_signal_connect(click, "released", G_CALLBACK(on_click), p);
  gtk_widget_add_controller(GTK_WIDGET(p->view), GTK_EVENT_CONTROLLER(click));
  g_signal_connect(motion, "motion", G_CALLBACK(on_motion), p);
  g_signal_connect(motion, "leave", G_CALLBACK(on_leave), p);
  gtk_widget_add_controller(GTK_WIDGET(p->view), motion);
  gtk_widget_set_has_tooltip(GTK_WIDGET(p->view), TRUE);
  g_signal_connect(p->view, "query-tooltip", G_CALLBACK(on_query_tooltip), p);
  /* rendered once the view has its width (preview_sized): rendering for a guessed one, then again for the real one,
   * doubled the time a big file took to show */
  p->render_pending = !p->image;
  return scrolled;
}

void preview_watch(Preview *p)
{
  GFile *file = g_file_new_for_path(p->path);

  if (p->monitor) {
    g_file_monitor_cancel(p->monitor);
    g_object_unref(p->monitor);
  }
  p->monitor = g_file_monitor_file(file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
  if (p->monitor)
    g_signal_connect(p->monitor, "changed", G_CALLBACK(on_file_changed), p);
  g_object_unref(file);
}

/* The Markdown preview tab another Markdown file's preview takes over (settings.markdown_single): one not opened
 * as a tab of its own. */
static Tab *shared_markdown_tab(App *t)
{
  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    Preview *p = tab->kind == TAB_PREVIEW ? tab->preview : NULL;
    if (p && !p->webkit && !p->image && !p->own_tab)
      return tab;
  }
  return NULL;
}

/* The shared Markdown preview shows path now, from its top. */
static void show_markdown(Preview *p, const char *path)
{
  g_set_str(&p->path, path);
  g_free(p->dir);
  p->dir = g_path_get_dirname(path);
  g_set_str(&p->tab->path, path);
  update_tab_label(p->tab);
  preview_watch(p);
  p->from_top = TRUE;
  if (p->render_pending) /* not rendered yet: preview_sized() renders the new file */
    return;
  g_clear_handle_id(&p->reload_id, g_source_remove);
  reload(p);
}

void preview_moved(Tab *tab, const char *path)
{
  Preview *p = tab->preview;

  g_set_str(&p->path, path);
  g_free(p->dir);
  p->dir = g_path_get_dirname(path);
  g_set_str(&tab->path, path);
  preview_watch(p);
}

gboolean preview_shares_tab(App *t, const char *path)
{
  return (is_html(path) && preview_web_available()) || (is_markdown(path) && t->settings.markdown_single);
}

void preview_follow_editor(App *t, Tab *tab)
{
  Tab *shared;

  if (!tab || tab->kind != TAB_EDITOR || !tab->path || tab->compare.with || find_tab(t, TAB_PREVIEW, tab->path))
    return;
  if (is_html(tab->path) && !t->settings.html_new_tabs)
    preview_web_follow(t, tab->path);
  else if (is_markdown(tab->path) && t->settings.markdown_single && (shared = shared_markdown_tab(t)))
    show_markdown(shared->preview, tab->path);
}

static void open_tab(App *t, const char *path, gboolean new_tab)
{
  Tab *open = find_tab(t, TAB_PREVIEW, path), *shared;

  if (open) {
    select_tab(open);
    return;
  }
  if (is_html(path)) {
    preview_web_open(t, path, new_tab);
    return;
  }
  if (!new_tab && is_markdown(path) && t->settings.markdown_single && (shared = shared_markdown_tab(t))) {
    show_markdown(shared->preview, path);
    select_tab(shared);
    return;
  }

  Preview *p = g_new0(Preview, 1);
  GtkWidget *scrolled;

  p->image = !is_markdown(path); /* an image, or an SVG drawn */
  p->own_tab = new_tab && !p->image;
  p->path = g_strdup(path);
  p->dir = g_path_get_dirname(path);
  scrolled = preview_new(t, p);
  gtk_widget_add_css_class(scrolled, "tcode-preview-tab"); /* Ctrl+W closes it (window/commands.c) */
  if (!is_image(path)) { /* Markdown or SVG: its right-click menu also opens it as text */
    preview_open_text_action(p, GTK_WIDGET(p->view));
    GMenu *menu = g_menu_new();
    g_menu_append(menu, _("Open as Text"), "preview.open-text");
    gtk_text_view_set_extra_menu(p->view, G_MENU_MODEL(menu));
    g_object_unref(menu);
  }
  p->tab = add_tab(t, TAB_PREVIEW, scrolled, path);
  p->tab->preview = p;
  preview_watch(p);

  if (p->image)
    reload(p);
  else if (gtk_widget_get_width(GTK_WIDGET(p->view)) > 0) /* sized already, as the tab was added */
    preview_sized(p);
  focus_current_tab(t);
}

void open_preview(App *t, const char *path)
{
  open_tab(t, path, FALSE);
}

void open_preview_in_new_tab(App *t, const char *path)
{
  open_tab(t, path, TRUE);
}

/* Texts -------------------------------------------------------------------------------------- */

static GPtrArray *texts; /* Preview *: the texts' previews, while their widgets are there */

static void on_text_destroy(GtkWidget *widget G_GNUC_UNUSED, Preview *p)
{
  g_ptr_array_remove(texts, p);
  preview_free(p);
}

/* The text's layout stopped growing: the place it was scrolled to is back for good. */
static gboolean keep_settled(gpointer data)
{
  Preview *p = data;

  p->keep_id = 0;
  p->keep_value = -1;
  return G_SOURCE_REMOVE;
}

/* A text's view got longer (laid out after it was shown again): its end stays in view when it followed, else
 * the place the user scrolled to comes back as soon as the layout reaches it, and again each time it grows
 * until it settles (GTK may move the view while it lays out the lines above). */
static void on_text_grown(GtkAdjustment *adjustment, Preview *p)
{
  double bottom = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);

  if (p->follow) {
    gtk_adjustment_set_value(adjustment, bottom);
  } else if (p->keep_value >= 0) {
    gtk_adjustment_set_value(adjustment, MIN(p->keep_value, bottom));
    g_clear_handle_id(&p->keep_id, g_source_remove);
    if (bottom >= p->keep_value)
      p->keep_id = g_timeout_add(250, keep_settled, p);
  }
}

/* Whether the view shows its end (or cannot scroll): new text keeps it there. */
static gboolean at_end(Preview *p)
{
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(p->view));

  return !adjustment || gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment) >=
                            gtk_adjustment_get_upper(adjustment) - 8;
}

/* How long after a scroll or a key the view's moves count as the user's (keys and some scrolls glide there). */
enum { USER_MOVE_US = 500 * 1000 };

/* Whether the view's move now is the user's: a scroll or a key just now, or a button held (the scroll bar). */
static gboolean user_moving(Preview *p)
{
  return p->pointer_down || g_get_monotonic_time() < p->user_until;
}

static gboolean on_text_wheel(GtkEventControllerScroll *scroll G_GNUC_UNUSED, double dx G_GNUC_UNUSED,
                              double dy G_GNUC_UNUSED, Preview *p)
{
  p->user_until = g_get_monotonic_time() + USER_MOVE_US;
  return FALSE; /* the scrolled window still scrolls */
}

/* Buttons, fingers and keys on the view and its scroll bars: what the user does, not the layout. */
static gboolean on_text_input(GtkEventControllerLegacy *legacy G_GNUC_UNUSED, GdkEvent *event, Preview *p)
{
  switch (gdk_event_get_event_type(event)) {
    case GDK_BUTTON_PRESS:
    case GDK_TOUCH_BEGIN: p->pointer_down = TRUE; break;
    case GDK_BUTTON_RELEASE:
    case GDK_TOUCH_END:
    case GDK_TOUCH_CANCEL:
      p->pointer_down = FALSE;
      p->user_until = g_get_monotonic_time() + USER_MOVE_US;
      break;
    case GDK_KEY_PRESS: p->user_until = g_get_monotonic_time() + USER_MOVE_US; break;
    default: break;
  }
  return FALSE;
}

/* GTK moved a following view away from the end (laying out the lines above, GTK 4.25 puts back a line that
 * was on top earlier): back to the end. */
static gboolean back_to_end(gpointer data)
{
  Preview *p = data;
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(p->view));

  p->end_id = 0;
  if (p->follow && adjustment)
    gtk_adjustment_set_value(adjustment,
                             gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment));
  return G_SOURCE_REMOVE;
}

/* The view was scrolled. The user's moves decide whether it follows the text: only while it shows its end.
 * Without this a finished answer kept following, and the lines above, measured again as the user scrolled up,
 * sent the view back to the end. The other moves are the layout's: one that leaves the end of a following
 * view is undone (before the next frame), the place the user scrolled to is left alone, and so are the moves
 * while that place is being put back (keep_value). */
static void on_text_scrolled(GtkAdjustment *adjustment G_GNUC_UNUSED, Preview *p)
{
  if (p->keep_value >= 0) /* a place being put back: the layout's moves */
    return;
  if (user_moving(p) || at_end(p))
    p->follow = at_end(p);
  else if (p->follow && !p->end_id)
    p->end_id = g_idle_add_full(G_PRIORITY_HIGH_IDLE, back_to_end, p, NULL);
}

Preview *preview_text_new(App *t, const char *dir, GtkWidget **widget)
{
  Preview *p = g_new0(Preview, 1);

  p->dir = g_strdup(dir);
  p->text = g_strdup("");
  *widget = preview_new(t, p);
  gtk_text_view_set_top_margin(p->view, 12);
  gtk_text_view_set_bottom_margin(p->view, 12);
  g_signal_connect(*widget, "destroy", G_CALLBACK(on_text_destroy), p);
  p->follow = TRUE;
  p->keep_value = -1;
  g_signal_connect(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(*widget)), "changed",
                   G_CALLBACK(on_text_grown), p);
  g_signal_connect(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(*widget)), "value-changed",
                   G_CALLBACK(on_text_scrolled), p);
  GtkEventController *wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
  gtk_event_controller_set_propagation_phase(wheel, GTK_PHASE_CAPTURE);
  g_signal_connect(wheel, "scroll", G_CALLBACK(on_text_wheel), p);
  gtk_widget_add_controller(*widget, wheel);
  GtkEventController *input = gtk_event_controller_legacy_new();
  gtk_event_controller_set_propagation_phase(input, GTK_PHASE_CAPTURE);
  g_signal_connect(input, "event", G_CALLBACK(on_text_input), p);
  gtk_widget_add_controller(*widget, input);
  if (!texts)
    texts = g_ptr_array_new();
  g_ptr_array_add(texts, p);
  return p;
}

/* Shows the text again, its end in view when it was before. */
static gboolean show_text_now(gpointer data)
{
  Preview *p = data;
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(p->view));

  /* while a place is still to come back, the layout is short of it: not the end */
  p->follow = p->keep_value < 0 && (p->follow || at_end(p));
  p->user_until = 0; /* the moves from here on are the new layout's (a button still down is the user's) */
  if (!p->follow && p->keep_value < 0 && adjustment) /* the user scrolled up: emptying the buffer would lose it */
    p->keep_value = gtk_adjustment_get_value(adjustment);
  g_clear_handle_id(&p->keep_id, g_source_remove); /* this layout puts it back until it settles */
  p->reload_id = 0;
  g_ptr_array_set_size(p->tables, 0);
  g_ptr_array_set_size(p->pictures, 0);
  g_array_set_size(p->code_spans, 0);
  g_array_set_size(p->blocks, 0);
  g_array_set_size(p->details, 0);
  clear_links(p);
  p->hovered = -1;
  g_hash_table_remove_all(p->anchors);
  gtk_text_buffer_set_text(p->buffer, "", 0);
  preview_render(p);
  preview_update_layout(p, p->width); /* laid out later: on_text_grown keeps its end in view */
  return G_SOURCE_REMOVE;
}

void preview_text_set(Preview *p, const char *markdown, gboolean append)
{
  char *text = append ? g_strconcat(p->text, markdown, NULL) : g_strdup(markdown ? markdown : "");

  g_free(p->text);
  p->text = text;
  if (!append) { /* another text: no place in the old one to go back to */
    p->keep_value = -1;
    g_clear_handle_id(&p->keep_id, g_source_remove);
  }
  if (p->render_pending)
    return;          /* rendered once it has its width (preview_sized) */
  if (!p->reload_id) /* a burst of appends (streamed text): shown once per 80 ms */
    p->reload_id = g_timeout_add(80, show_text_now, p);
}

const char *preview_text(Preview *p)
{
  return p->text;
}

void preview_text_follow(Preview *p)
{
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(p->view));

  p->follow = TRUE;
  p->keep_value = -1;
  g_clear_handle_id(&p->keep_id, g_source_remove);
  if (adjustment)
    gtk_adjustment_set_value(adjustment,
                             gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment));
}

void preview_text_on_link(Preview *p, PreviewLinkFunc func, gpointer data)
{
  p->on_link = func;
  p->link_data = data;
}

void preview_restyle_texts(void)
{
  for (guint i = 0; texts && i < texts->len; i++) {
    Preview *p = g_ptr_array_index(texts, i);
    g_clear_pointer(&p->measured, g_free);
    preview_color_tags(p->buffer);
    if (!p->render_pending && !p->reload_id)
      p->reload_id = g_idle_add(show_text_now, p);
  }
}
