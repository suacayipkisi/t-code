#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: the settings: the first run, settings.ini and keybindings.ini edited by hand, the Settings window's pages, fonts,
 * the color themes, Insane Minimal mode with its key hints
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

/* The picker's entry key controller (the arrows go through it). */
static GtkEventController *picker_keys(GtkWidget *entry)
{
  GListModel *controllers = gtk_widget_observe_controllers(entry);
  GtkEventController *keys = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !keys; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
      keys = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  return keys;
}

/* "Preferences: Color Theme": the arrows show each theme at once, unsaved; Escape goes back to the
 * saved one, Enter keeps the one shown. */
static void test_theme_preview(void)
{
  char *saved = g_strdup(app.settings.color_theme);
  gboolean handled = FALSE;
  GtkWidget *entry;

  color_theme_pick(&app);
  run_until(entry_focused, NULL); /* the first window takes a moment to have the focus */
  entry = focused_entry();
  g_assert_nonnull(entry);
  g_signal_emit_by_name(picker_keys(entry), "key-pressed", GDK_KEY_Down, 0, 0, &handled);
  settle();
  g_assert_true(handled);
  g_assert_cmpstr(palette_id(), !=, saved);             /* the second theme, shown */
  g_assert_cmpstr(app.settings.color_theme, ==, saved); /* not saved */
  g_signal_emit_by_name(entry, "stop-search");          /* Escape */
  settle();
  g_assert_cmpstr(palette_id(), ==, saved);

  color_theme_pick(&app);
  settle();
  entry = focused_entry();
  g_signal_emit_by_name(picker_keys(entry), "key-pressed", GDK_KEY_Down, 0, 0, &handled);
  g_signal_emit_by_name(entry, "activate"); /* Enter */
  settle();
  g_assert_cmpstr(app.settings.color_theme, ==, palette_id());
  g_assert_cmpstr(palette_id(), !=, saved);

  g_set_str(&app.settings.color_theme, saved); /* back, for the other tests */
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* A renamed theme's old id (in a settings.ini from before) gives its new one. */
static void test_theme_renamed(void)
{
  g_assert_cmpstr(palette_known_id("barbie"), ==, "pink");
  g_assert_cmpstr(palette_known_id("windows-95"), ==, "retro-gray");
  g_assert_cmpstr(palette_known_id("hotdog-stand"), ==, "hot-red");
  g_assert_cmpstr(palette_known_id("game-boy"), ==, "handheld-green");
  g_assert_cmpstr(palette_known_id("commodore-64"), ==, "8-bit-blue");
  g_assert_cmpstr(palette_known_id("matrix"), ==, "green-rain");
  g_assert_cmpstr(palette_known_id("dark-modern"), ==, "dark-classic");
  g_assert_cmpstr(palette_known_id("dracula"), ==, "dracula");
  g_assert_cmpstr(palette_known_id("no-such-theme"), ==, "dark-classic");
}

/* Insane Dark: pure black panels and frame, with its own cursor color in the editor's scheme. */
static void test_theme_insane_dark(void)
{
  char *saved = g_strdup(app.settings.color_theme);
  GtkSourceStyle *style;
  char *foreground = NULL;

  color_theme_apply(&app, "insane-dark");
  g_assert_cmpstr(palette_id(), ==, "insane-dark");
  g_assert_cmpstr(palette_hex(PAL_PANEL), ==, "#000000");
  g_assert_cmpstr(palette_hex(PAL_FRAME), ==, "#000000");
  style = gtk_source_style_scheme_get_style(palette_scheme(&app), "cursor");
  g_assert_nonnull(style);
  g_object_get(style, "foreground", &foreground, NULL);
  g_assert_cmpint(g_ascii_strcasecmp(foreground, "#ff9f1c"), ==, 0);
  g_free(foreground);
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* The color drawn in the middle of widget with the card it is on: the card is drawn here, as Broadway draws no
 * frames without a browser. Its alpha is 0 when nothing is drawn there. */
static GdkRGBA drawn_color(GtkWidget *widget)
{
  GtkWidget *card = widget, *window = GTK_WIDGET(app.window);
  graphene_point_t at;
  GdkRGBA color = { 0 };

  gtk_widget_measure(window, GTK_ORIENTATION_HORIZONTAL, -1, NULL, NULL, NULL, NULL);
  gtk_widget_allocate(window, 1400, 900, -1, NULL); /* nor does it lay anything out */
  graphene_point_t middle = { gtk_widget_get_width(widget) / 2.0f, gtk_widget_get_height(widget) / 2.0f };
  while (card && !gtk_widget_has_css_class(card, "tcode-card"))
    card = gtk_widget_get_parent(card);
  g_assert_nonnull(card);
  GtkWidget *parent = gtk_widget_get_parent(card);
  g_assert_true(gtk_widget_compute_point(widget, parent, &middle, &at));
  GtkSnapshot *snapshot = gtk_snapshot_new();
  gtk_widget_snapshot_child(parent, card, snapshot);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  if (node) {
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(surface);
    cairo_translate(cr, -(int)at.x, -(int)at.y);
    gsk_render_node_draw(node, cr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    const guchar *px = cairo_image_surface_get_data(surface); /* B, G, R, A */
    color = (GdkRGBA){ px[2] / 255.0f, px[1] / 255.0f, px[0] / 255.0f, px[3] / 255.0f };
    cairo_surface_destroy(surface);
    gsk_render_node_unref(node);
  }
  return color;
}

/* The terminal's background is the theme's panel color, not the one in VTE's own CSS (#1e1e1e). */
static void test_theme_terminal_background(void)
{
  char *saved = g_strdup(app.settings.color_theme);
  gboolean shown = gtk_widget_get_visible(app.shell.panel);

  set_pane_visible(&app, app.shell.panel, TRUE);
  color_theme_apply(&app, "ayu-dark");
  run_for(300);
  GdkRGBA drawn = drawn_color(GTK_WIDGET(app.shell.term));
  const GdkRGBA *panel = palette_rgba(PAL_PANEL);
  g_assert_cmpfloat_with_epsilon(drawn.alpha, 1, 0.01);
  g_assert_cmpfloat_with_epsilon(drawn.red, panel->red, 0.01);
  g_assert_cmpfloat_with_epsilon(drawn.green, panel->green, 0.01);
  g_assert_cmpfloat_with_epsilon(drawn.blue, panel->blue, 0.01);
  color_theme_apply(&app, saved);
  set_pane_visible(&app, app.shell.panel, shown);
  g_free(saved);
}

/* The black and white themes after Insane Dark: each one applies with its own panel color and cursor. */
static void test_theme_extreme_family(void)
{
  static const char *const themes[][3] = { { "insane-light", "#ffffff", "#ff3d00" },
                                           { "ember-black", "#000000", "#ff6a00" },
                                           { "ultraviolet", "#05000a", "#ff2fd6" },
                                           { "abyss-blue", "#000510", "#00e0ff" } };
  char *saved = g_strdup(app.settings.color_theme);

  for (size_t i = 0; i < G_N_ELEMENTS(themes); i++) {
    GtkSourceStyle *style;
    char *foreground = NULL;

    color_theme_apply(&app, themes[i][0]);
    g_assert_cmpstr(palette_id(), ==, themes[i][0]);
    g_assert_cmpstr(palette_hex(PAL_PANEL), ==, themes[i][1]);
    style = gtk_source_style_scheme_get_style(palette_scheme(&app), "cursor");
    g_assert_nonnull(style);
    g_object_get(style, "foreground", &foreground, NULL);
    g_assert_cmpint(g_ascii_strcasecmp(foreground, themes[i][2]), ==, 0);
    g_free(foreground);
  }
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* The selection's color at the given point of a view, drawn as the screen would show it. */
static void view_pixel(GtkWidget *view, int x, int y, guchar pixel[4])
{
  int width = gtk_widget_get_width(view), height = gtk_widget_get_height(view);
  GdkPaintable *paintable = gtk_widget_paintable_new(view);
  GtkSnapshot *snapshot = gtk_snapshot_new();
  gdk_paintable_snapshot(paintable, snapshot, width, height);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  GskRenderer *renderer = gtk_native_get_renderer(gtk_widget_get_native(view));
  GdkTexture *texture = gsk_renderer_render_texture(renderer, node, &GRAPHENE_RECT_INIT(0, 0, width, height));
  GdkTextureDownloader *downloader = gdk_texture_downloader_new(texture);
  gsize stride;

  gdk_texture_downloader_set_format(downloader, GDK_MEMORY_R8G8B8A8);
  GBytes *bytes = gdk_texture_downloader_download_bytes(downloader, &stride);
  memcpy(pixel, (const guchar *)g_bytes_get_data(bytes, NULL) + y * stride + x * 4, 4);
  g_bytes_unref(bytes);
  gdk_texture_downloader_free(downloader);
  g_object_unref(texture);
  gsk_render_node_unref(node);
  g_object_unref(paintable);
}

/* The view is shown with its size and the focus: view_pixel has something to render. */
static gboolean view_drawn(gconstpointer view)
{
  GtkWidget *widget = (GtkWidget *)view;

  return gtk_widget_get_mapped(widget) && gtk_widget_has_focus(widget) && gtk_widget_get_width(widget) > 0 &&
         gtk_widget_get_height(widget) > 0;
}

static void assert_pixel_near(const guchar pixel[4], GdkRGBA want)
{
  g_assert_cmpint(ABS(pixel[0] - (int)(want.red * 255 + .5)), <=, 3);
  g_assert_cmpint(ABS(pixel[1] - (int)(want.green * 255 + .5)), <=, 3);
  g_assert_cmpint(ABS(pixel[2] - (int)(want.blue * 255 + .5)), <=, 3);
}

static gboolean view_focused(gconstpointer view)
{
  return gtk_widget_has_focus((GtkWidget *)view);
}

/* An editor's selection drawn in a window of its own (the main window is not drawn here): the pixel at
 * the top of eight selected spaces, between two of them (no letter or space mark there), and the
 * unselected background under it. */
static void selection_pixel(guchar pixel[4], guchar background[4])
{
  GtkWidget *window = gtk_window_new();
  GtkTextView *view = GTK_TEXT_VIEW(gtk_source_view_new());
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkTextIter start, end;
  GdkRectangle at;

  gtk_widget_add_css_class(GTK_WIDGET(view), "tcode-source");
  gtk_source_buffer_set_style_scheme(GTK_SOURCE_BUFFER(buffer), palette_scheme(&app));
  gtk_text_buffer_set_text(buffer, "        x\ntwo\n", -1);
  gtk_window_set_default_size(GTK_WINDOW(window), 200, 100);
  gtk_window_set_child(GTK_WINDOW(window), GTK_WIDGET(view));
  gtk_window_present(GTK_WINDOW(window));
  gtk_text_buffer_get_start_iter(buffer, &start);
  end = start;
  gtk_text_iter_forward_chars(&end, 8);
  gtk_text_buffer_select_range(buffer, &start, &end);
  gtk_widget_grab_focus(GTK_WIDGET(view));
  settle();
  run_until(view_drawn, view); /* a slow run (ASan) may need longer before there is anything to render */
  assert_soon(view_focused, view);
  gtk_text_view_get_iter_location(view, &end, &at);
  gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, at.x / 2, at.y + 2, &at.x, &at.y);
  view_pixel(GTK_WIDGET(view), at.x, at.y, pixel);
  view_pixel(GTK_WIDGET(view), at.x, at.y + at.height, background); /* after "two", unselected */
  gtk_window_destroy(GTK_WINDOW(window)); /* no main loop turn here: the caller reads the theme's colors */
}

/* The editor's selection is the theme's accent color at the "Selection opacity" setting, over the text
 * (GtkSourceView alone draws its scheme's selection at 30%, too faint on dark themes). */
static void test_selection_opacity(void)
{
  static const int levels[] = { 100, 50, 0 };
  int opacity = app.settings.selection_opacity;
  guchar pixel[4], background[4];

  /* The theme stays: settings.ini, which earlier tests wrote, may set it back meanwhile. */
  open_kept("selected.txt"); /* the editors' CSS is there once one has opened */
  remove_tab(current_tab(&app));
  for (size_t i = 0; i < G_N_ELEMENTS(levels); i++) {
    double share = levels[i] / 100.0;
    /* drawn again when the theme changed meanwhile (settings.ini, which earlier tests wrote, sets it back,
     * and the opacity with it: set again on every try) */
    for (int tries = 0; tries < 5; tries++) {
      const char *theme = palette_id();
      app.settings.selection_opacity = levels[i];
      editor_view_set_selection(&app);
      selection_pixel(pixel, background);
      if (g_strcmp0(theme, palette_id()) == 0)
        break;
    }
    /* the accent as drawn: read after drawing, with no main loop turn between; the editor's background
     * as drawn too (a theme set back from settings.ini meanwhile changes it) */
    GdkRGBA accent = *palette_rgba(PAL_ACCENT);
    GdkRGBA panel = { background[0] / 255.0f, background[1] / 255.0f, background[2] / 255.0f, 1 };
    assert_pixel_near(pixel, (GdkRGBA){ panel.red + (accent.red - panel.red) * share,
                                        panel.green + (accent.green - panel.green) * share,
                                        panel.blue + (accent.blue - panel.blue) * share, 1 });
  }
  app.settings.selection_opacity = opacity;
  editor_view_set_selection(&app);
}

/* Every theme's editor scheme gets the theme's current line color (its key was misspelled once, so
 * every theme but Dark Classic kept Dark Classic's). */
static void test_theme_current_line(void)
{
  char *saved = g_strdup(app.settings.color_theme);

  for (int n = 1; n < palette_count(); n++) {
    GtkSourceStyle *style;
    char *background = NULL;

    color_theme_apply(&app, palette_nth_id(n));
    style = gtk_source_style_scheme_get_style(palette_scheme(&app), "current-line");
    g_assert_nonnull(style);
    g_object_get(style, "background", &background, NULL);
    g_assert_cmpint(g_ascii_strcasecmp(background, palette_hex(PAL_CURRENT_LINE)), ==, 0);
    g_free(background);
  }
  color_theme_apply(&app, saved);
  g_free(saved);
}

/* The first run (no session.ini yet): Files shows on the left, the shell below the editors, Outline,
 * Hierarchy and Testing on the right. The bottom and the right side get their own size once their
 * paned has one (a position from the top squeezed the shell to nothing in a low window). */
static void test_first_run_layout(void)
{
  int max = 0;

  g_assert_cmpuint(app.layout.placed, ==, 7);
  g_object_get(app.layout.vpaned, "max-position", &max, NULL);
  g_assert_cmpint(max, >, 440);
  g_assert_cmpint(gtk_widget_get_height(app.layout.bottom), ==, 240);
  g_assert_cmpint(gtk_widget_get_width(app.layout.right), ==, 280);
  g_assert_true(panel_dock(&app, "files") == side_first_dock(&app, 0));
  g_assert_cmpstr(gtk_stack_get_visible_child_name(panel_stack(&app, "files")), ==, "files");
  g_assert_true(panel_dock(&app, "shell") == side_first_dock(&app, 1));
  g_assert_true(panel_dock(&app, "outline") == side_first_dock(&app, 2));
  g_assert_true(panel_dock(&app, "hierarchy") == side_first_dock(&app, 2));
  g_assert_true(panel_dock(&app, "testing") == side_first_dock(&app, 2));
  g_assert_true(gtk_widget_get_visible(app.layout.right));
}

/* A long path or command that holds the query is a match (score 0 or more), whatever its length. */
static void test_fuzzy_long(void)
{
  const char *path = "src/very/long/directory/names/that/go/on/and/on/for/a/while/x.c";

  g_assert_cmpint(fuzzy_score("y", path), >=, 0); /* one letter inside a word: 16 points, 63 characters */
  g_assert_cmpint(fuzzy_score("snip", "Preferences: Open User Snippets"), >=, 0);
  g_assert_cmpint(fuzzy_score("zq", path), ==, -1);
  g_assert_cmpint(fuzzy_score("xc", "x.c"), >, fuzzy_score("xc", path)); /* shorter still ranks first */
}

/* A font that is not installed falls back to monospace, not to a proportional one. */
static void test_font_fallback(void)
{
  const PangoFontDescription *font = vte_terminal_get_font(app.shell.term);

  g_assert_cmpstr(pango_font_description_get_family(font), ==, "Cascadia Code,monospace");
}

/* The settings session.ini kept before 0.3 moved into settings.ini, each with its comment. */
static void test_settings_moved(void)
{
  char *path = settings_file(), *text = NULL;
  char *session = g_build_filename(g_get_user_config_dir(), "t-code", "session.ini", NULL), *old = NULL;

  g_assert_false(app.settings.minimap); /* main() wrote it to session.ini first */
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "minimap=false"));
  g_assert_nonnull(strstr(text, "# A small picture of the file next to the scrollbar\nminimap=false"));
  g_assert_nonnull(strstr(text, "theme=rounded"));
  g_assert_true(g_file_get_contents(session, &old, NULL, NULL));
  g_assert_null(strstr(old, "[settings]"));
  g_free(old);
  g_free(session);
  g_free(text);
  g_free(path);
}

/* settings.ini edited by another program applies at once; t-code's own saves change nothing. */
static void test_settings_edited(void)
{
  char *path = settings_file(), *text = NULL;

  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  char **parts = g_strsplit(text, "theme=rounded", -1);
  char *square = g_strjoinv("theme=square", parts);
  g_assert_true(g_file_set_contents(path, square, -1, NULL));
  for (int i = 0; i < 100 && !app.settings.square; i++)
    run_for(20);
  g_assert_true(app.settings.square);
  g_assert_true(app.settings.minimap == FALSE); /* the rest stays */

  app.settings.square = FALSE;
  session_save_settings(&app);
  run_for(400);
  g_assert_false(app.settings.square);
  g_strfreev(parts);
  g_free(square);
  g_free(text);
  g_free(path);
}

/* A typo in settings.ini changes nothing (the settings stay, none goes back to its default); the next save
 * keeps the typed text as settings.ini.bad before writing a good one. */
static void test_settings_typo(void)
{
  char *path = settings_file(), *bad = g_strconcat(path, ".bad", NULL), *text = NULL, *saved = NULL;

  g_assert_false(app.settings.square);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  char **parts = g_strsplit(text, "theme=rounded", -1);
  char *square = g_strjoinv("theme=square", parts);
  char *broken = g_strconcat(square, "\n[unclosed group\nfont=x\n", NULL);
  g_assert_true(g_file_set_contents(path, broken, -1, NULL));
  run_for(800); /* the reload after the change */
  g_assert_false(app.settings.square);

  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*settings.ini does not parse*");
  session_save_settings(&app);
  g_test_assert_expected_messages();
  g_assert_true(g_file_get_contents(bad, &saved, NULL, NULL));
  g_assert_cmpstr(saved, ==, broken);
  g_free(saved);
  char *problem = session_settings_problem();
  g_assert_null(problem);
  run_for(400);
  g_unlink(bad);
  g_free(broken);
  g_free(square);
  g_strfreev(parts);
  g_free(text);
  g_free(bad);
  g_free(path);
}

static int place_of(const char *name)
{
  return tab_position(named_tab(name));
}

/* Tabs without the mouse: moving one along its group and to the next, and going back to the last used. */
static void test_tab_keys(void)
{
  open_kept("k1.txt");
  open_kept("k2.txt");
  open_kept("k3.txt");
  int at = place_of("k3.txt");
  run_command(&app, "Move Tab Right"); /* the last one stays */
  g_assert_cmpint(place_of("k3.txt"), ==, at);
  run_command(&app, "Move Tab Left");
  g_assert_cmpint(place_of("k3.txt"), ==, at - 1);
  g_assert_cmpint(place_of("k2.txt"), ==, at);
  g_assert_true(current_tab(&app) == named_tab("k3.txt"));

  select_tab(named_tab("k1.txt"));
  run_command(&app, "Last Used Tab");
  g_assert_true(current_tab(&app) == named_tab("k3.txt"));
  run_command(&app, "Last Used Tab");
  g_assert_true(current_tab(&app) == named_tab("k1.txt"));

  g_assert_cmpint(group_count(&app), ==, 1);
  run_command(&app, "Move Tab to Next Group"); /* a new one */
  g_assert_cmpint(group_count(&app), ==, 2);
  g_assert_cmpint(group_of("k1.txt"), ==, 1);
  g_assert_true(current_tab(&app) == named_tab("k1.txt"));
  run_command(&app, "Last Used Tab"); /* in the other group */
  g_assert_true(current_tab(&app) == named_tab("k3.txt"));
  select_tab(named_tab("k1.txt"));
  run_command(&app, "Move Tab to Next Group"); /* back to the first; the empty one goes */
  run_until(groups_are, GINT_TO_POINTER(1));
  g_assert_cmpint(group_of("k1.txt"), ==, 0);
  close_everything();
}

static gboolean hints_have(gconstpointer text)
{
  return strstr(gtk_label_get_text(app.status.hints), text) != NULL;
}

/* Insane Minimal mode's key hints follow the keyboard, and Escape or q leaves Files and hides it. */
static void test_key_hints(void)
{
  gboolean handled = FALSE;

  settings_set_minimal(&app, TRUE);
  open_kept("k1.txt");
  open_kept("k2.txt");
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.hints))));
  run_until(hints_have, "Last File");
  g_assert_true(hints_have("Alt+1 Files"));
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), "word word", -1);
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), &start, &end);
  gtk_text_buffer_select_range(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), &start, &end);
  run_until(hints_have, "Ctrl+D");
  g_assert_false(hints_have("Last File"));

  show_sidebar_page(&app, "files");
  run_until(hints_have, "Back to Code");
  GtkWidget *focus = gtk_window_get_focus(app.window);
  g_assert_true(gtk_widget_is_ancestor(focus, app.files));
  files_on_key(NULL, GDK_KEY_q, 0, 0, NULL);
  g_assert_false(panel_shown(&app, "files"));
  run_until(hints_have, "Ctrl+D"); /* the code again */

  settings_set_minimal(&app, FALSE);
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.hints))));
  show_sidebar_page(&app, "files"); /* in the usual window the panel stays */
  handled = files_on_key(NULL, GDK_KEY_Escape, 0, 0, NULL);
  g_assert_true(handled && panel_shown(&app, "files"));
  g_assert_false(gtk_widget_is_ancestor(gtk_window_get_focus(app.window), app.files));
  gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(named_tab("k2.txt")->buffer), FALSE);
  close_everything();
}

/* A completion provider with one proposal, whatever is typed: the list opens without a language server. */
typedef GObject OneWord;

typedef GObjectClass OneWordClass;

static void one_word_populate(GtkSourceCompletionProvider *self, GtkSourceCompletionContext *context G_GNUC_UNUSED,
                              GCancellable *cancellable, GAsyncReadyCallback done, gpointer data)
{
  GTask *task = g_task_new(self, cancellable, done, data);
  GListStore *list = g_list_store_new(GTK_SOURCE_TYPE_COMPLETION_PROPOSAL);

  g_list_store_append(list, self); /* it is its proposal, too */
  g_task_return_pointer(task, list, g_object_unref);
  g_object_unref(task);
}

static GListModel *one_word_populated(GtkSourceCompletionProvider *self G_GNUC_UNUSED, GAsyncResult *result,
                                      GError **error)
{
  return g_task_propagate_pointer(G_TASK(result), error);
}

static void one_word_display(GtkSourceCompletionProvider *self G_GNUC_UNUSED,
                             GtkSourceCompletionContext *context G_GNUC_UNUSED,
                             GtkSourceCompletionProposal *proposal G_GNUC_UNUSED, GtkSourceCompletionCell *cell)
{
  if (gtk_source_completion_cell_get_column(cell) == GTK_SOURCE_COMPLETION_COLUMN_TYPED_TEXT)
    gtk_source_completion_cell_set_text(cell, "wordy");
}

static void one_word_provider(GtkSourceCompletionProviderInterface *iface)
{
  iface->populate_async = one_word_populate;
  iface->populate_finish = one_word_populated;
  iface->display = one_word_display;
}

static GType one_word_get_type(void);

G_DEFINE_TYPE_WITH_CODE(OneWord, one_word, G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(GTK_SOURCE_TYPE_COMPLETION_PROPOSAL, NULL)
                            G_IMPLEMENT_INTERFACE(GTK_SOURCE_TYPE_COMPLETION_PROVIDER, one_word_provider))

static void one_word_class_init(OneWordClass *klass G_GNUC_UNUSED)
{
}

static void one_word_init(OneWord *self G_GNUC_UNUSED)
{
}

static gboolean list_is_open(gconstpointer tab)
{
  return completion_list_open((Tab *)tab);
}

static gboolean list_hinted_or_closed(gconstpointer tab)
{
  return hints_have("Tab Insert") || !list_is_open(tab);
}

/* The completion list closed with Escape: Tab is a tab again, not the proposal, and the hints are the editor's.
 * GtkSourceView hides the list then without saying so. */
static void test_completion_closed(void)
{
  gboolean handled = TRUE;

  settings_set_minimal(&app, TRUE);
  open_kept("k1.txt");
  Tab *tab = named_tab("k1.txt");
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  gtk_text_buffer_set_text(buffer, "wordy ", -1);
  run_until(hints_have, "Alt+1 Files");
  gtk_text_buffer_insert_at_cursor(buffer, "wor", -1);
  GObject *provider = g_object_new(one_word_get_type(), NULL);
  gtk_source_completion_add_provider(gtk_source_view_get_completion(tab->source),
                                     GTK_SOURCE_COMPLETION_PROVIDER(provider));
  g_object_unref(provider);
  completion_show(tab);
  run_until(list_is_open, tab);
  g_assert_true(completion_list_open(tab));
  run_until(list_hinted_or_closed, tab); /* GtkSourceView 5.18 closes it again at once here */
  g_assert_true(list_hinted_or_closed(tab));

  gtk_widget_set_visible(completion_list(tab), FALSE);
  g_assert_false(completion_list_open(tab));
  run_until(hints_have, "Alt+1 Files");
  g_assert_true(hints_have("Alt+1 Files"));
  g_assert_false(hints_have("Tab Insert"));
  GtkEventController *keys =
      g_object_get_data(G_OBJECT(gtk_widget_get_parent(GTK_WIDGET(tab->source))), "t-code-enter");
  g_assert_nonnull(keys);
  g_signal_emit_by_name(keys, "key-pressed", GDK_KEY_Tab, 0, 0, &handled); /* to the list: a critical */
  g_assert_false(handled);

  settings_set_minimal(&app, FALSE);
  gtk_text_buffer_set_modified(buffer, FALSE);
  close_everything();
}

/* Insane Minimal mode hides the panels and parts of the window with values of its own: what is changed in it
 * stays in it, and turning it off gives the usual ones back. */
static void test_minimal_mode(void)
{
  gboolean minimap = app.settings.minimap, menu_bar = app.settings.menu_bar, plain = app.settings.plain;
  gboolean square = app.settings.square, search_bar = app.settings.search_bar;
  char *path = settings_file(), *text = NULL;

  gtk_widget_set_visible(app.layout.left, TRUE);
  gtk_widget_set_visible(app.layout.bottom, TRUE);
  settings_set_minimal(&app, TRUE);
  g_assert_true(app.settings.minimal && !app.settings.plain && app.settings.square);
  app.settings.plain = TRUE; /* F7 in the mode: the usual value stays */
  g_assert_false(app.settings.indent_dots);
  app.settings.indent_dots = TRUE; /* the mode's own value: the usual one stays off */
  g_assert_false(app.settings.minimap || app.settings.menu_bar || app.settings.search_bar);
  g_assert_true(app.settings.status_bar);
  g_assert_true(status_item_off(&app, "branch"));
  g_assert_false(gtk_widget_get_visible(app.layout.menu_bar));
  GtkHeaderBar *header = GTK_HEADER_BAR(gtk_window_get_titlebar(app.window));
  g_assert_true(gtk_header_bar_get_title_widget(header) == app.layout.project_title); /* where the search was */
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(app.layout.project_title)), ==, "project");
  g_assert_cmpstr(gtk_widget_get_tooltip_text(app.layout.project_title), ==, app.project.root);
  for (int side = 0; side < 3; side++) /* the title bar's buttons still show the sides */
    g_assert_true(gtk_widget_get_visible(app.layout.side_buttons[side]));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));
  g_assert_false(gtk_widget_get_visible(app.layout.right));
  run_command(&app, "Toggle Right Sidebar"); /* Ctrl+Alt+B */
  g_assert_true(gtk_widget_get_visible(app.layout.right));
  run_command(&app, "Toggle Right Sidebar");
  g_assert_false(gtk_widget_get_visible(app.layout.right));

  app.settings.minimap = TRUE; /* turned on again in the mode, and a panel shown */
  session_save_settings(&app);
  gtk_widget_set_visible(app.layout.left, TRUE);
  session_save(&app);
  session_apply_window(&app); /* as after a restart */
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));

  settings_set_minimal(&app, FALSE);
  g_assert_true(gtk_header_bar_get_title_widget(header) == app.layout.search_bar);
  g_assert_false(app.settings.indent_dots);
  g_assert_cmpint(app.settings.minimap, ==, minimap);
  g_assert_cmpint(app.settings.menu_bar, ==, menu_bar);
  g_assert_cmpint(app.settings.search_bar, ==, search_bar);
  g_assert_cmpint(app.settings.plain, ==, plain);
  g_assert_cmpint(app.settings.square, ==, square);
  g_assert_false(status_item_off(&app, "branch"));
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));

  /* another t-code turned it on: settings.ini changed */
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  char **parts = g_strsplit(text, "insane-minimal=false", -1);
  char *on = g_strjoinv("insane-minimal=true", parts);
  g_assert_true(g_file_set_contents(path, on, -1, NULL));
  for (int i = 0; i < 100 && !app.settings.minimal; i++)
    run_for(20);
  g_assert_true(app.settings.minimal && app.settings.minimap);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));
  settings_set_minimal(&app, FALSE);
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));
  run_for(400); /* the file's own change is read */
  g_assert_false(app.settings.minimal);
  g_free(on);
  g_strfreev(parts);
  g_free(text);
  g_free(path);
}

/* The files to edit by hand open in tabs: theme.css made with its examples, a copy of the colors. */
static void test_open_user_files(void)
{
  char *theme = g_build_filename(g_get_user_config_dir(), "t-code", "theme.css", NULL), *text = NULL;
  char *colors = g_build_filename(g_get_user_config_dir(), "t-code", "styles", "dark-classic.xml", NULL);

  open_settings_file(&app);
  open_user_theme(&app);
  open_editor_colors(&app);
  settle();
  assert_tabs("settings.ini theme.css dark-classic.xml");
  g_assert_true(g_file_get_contents(theme, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "Saving this file applies it at once"));
  g_free(text);
  g_assert_true(g_file_get_contents(colors, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "Your copy of t-code's editor colors"));
  g_assert_nonnull(strstr(text, "id=\"t-code-dark-classic\""));
  g_free(text);
  close_everything();
  g_free(colors);
  g_free(theme);
}

/* The open Settings window, or NULL. */
static GtkWindow *find_settings(void)
{
  GtkWindow *settings = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(gtk_window_get_toplevels()); i++) {
    GtkWindow *window = g_list_model_get_item(gtk_window_get_toplevels(), i);
    if (g_strcmp0(gtk_window_get_title(window), "Settings") == 0)
      settings = window;
    g_object_unref(window);
  }
  return settings;
}

static gboolean settings_shown(gconstpointer data G_GNUC_UNUSED)
{
  return find_settings() != NULL;
}

/* The Settings window, once it shows (it opens again after a preset: slower drawing takes longer). */
static GtkWindow *settings_window(void)
{
  run_until(settings_shown, NULL);
  return find_settings();
}

static GtkStack *settings_stack(GtkWindow *settings)
{
  for (GtkWidget *child = gtk_widget_get_first_child(gtk_window_get_child(settings)); child;
       child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_STACK(child))
      return GTK_STACK(child);
  return NULL;
}

/* The font buttons under widget, in order. */
static void font_buttons(GtkWidget *widget, GPtrArray *found)
{
  if (GTK_IS_FONT_DIALOG_BUTTON(widget))
    g_ptr_array_add(found, widget);
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    font_buttons(child, found);
}

/* The Settings window lists its pages on the left, each scrolling when the window is smaller; every
 * setting is still there, and it opens again on the page it closed on. */
static void test_settings_pages(void)
{
  static const char *const pages[] = { "general", "editor", "indentation", "appearance", "c",
                                       "servers", "keys",   "files",       NULL };
  GtkWindow *settings;
  GtkStack *stack;
  int switches = 0;

  show_settings(&app);
  settle();
  settings = settings_window();
  g_assert_nonnull(settings);
  g_assert_true(gtk_window_get_resizable(settings));
  stack = settings_stack(settings);
  g_assert_nonnull(stack);
  g_assert_cmpstr(gtk_stack_get_visible_child_name(stack), ==, "general");
  g_assert_cmpint(count_of(gtk_window_get_child(settings), GTK_TYPE_STACK_SIDEBAR), ==, 1);
  for (int i = 0; pages[i]; i++) {
    GtkWidget *page = gtk_stack_get_child_by_name(stack, pages[i]);
    g_assert_nonnull(page);
    g_assert_true(GTK_IS_SCROLLED_WINDOW(page));
    if (i) /* its rows come when it is shown */
      g_assert_cmpint(count_of(page, GTK_TYPE_SWITCH), ==, 0);
    gtk_stack_set_visible_child_name(stack, pages[i]);
    switches += count_of(page, GTK_TYPE_SWITCH);
  }
  /* none lost on the way; one per built-in server; HTML previews' tabs when built with WebKitGTK */
  g_assert_cmpint(switches, ==, 32 + SERVER_NONE + has_preview("index.html"));
  /* the editor's font: fixed width ones only; the Files panel's and the interface's: any */
  GPtrArray *fonts = g_ptr_array_new();
  font_buttons(gtk_stack_get_child_by_name(stack, "appearance"), fonts);
  g_assert_cmpuint(fonts->len, ==, 3);
  g_assert_nonnull(gtk_font_dialog_get_filter(gtk_font_dialog_button_get_dialog(fonts->pdata[0])));
  g_assert_null(gtk_font_dialog_get_filter(gtk_font_dialog_button_get_dialog(fonts->pdata[1])));
  g_assert_null(gtk_font_dialog_get_filter(gtk_font_dialog_button_get_dialog(fonts->pdata[2])));
  g_ptr_array_free(fonts, TRUE);
  gtk_stack_set_visible_child_name(stack, "appearance");
  gtk_window_destroy(settings);
  settle();
  show_settings(&app);
  settle();
  settings = settings_window();
  g_assert_cmpstr(gtk_stack_get_visible_child_name(settings_stack(settings)), ==, "appearance");
  GtkSelectionModel *rows = gtk_stack_get_pages(settings_stack(settings)); /* what the list on the left shows */
  g_assert_true(gtk_selection_model_is_selected(rows, 3));
  g_assert_false(gtk_selection_model_is_selected(rows, 0));
  g_object_unref(rows);
  gtk_stack_set_visible_child_name(settings_stack(settings), "general"); /* as it was, for the other tests */
  gtk_window_destroy(settings);
  settle();
}

/* The clangd presets on the C / C++ page: "Plain clangd" sets clangd's and glibc's own values,
 * "t-code defaults" the measured ones; each time the window opens again on the same page. */
static void test_settings_clangd_presets(void)
{
  GtkWindow *settings;

  show_settings(&app);
  settle();
  settings = settings_window();
  gtk_stack_set_visible_child_name(settings_stack(settings), "c");
  g_signal_emit_by_name(button_labeled(GTK_WIDGET(settings), "Plain clangd"), "clicked");
  settle();
  g_assert_cmpint(app.settings.clangd.threads, ==, 0);
  g_assert_cmpint(app.settings.clangd.arenas, ==, 0);
  g_assert_cmpint(app.settings.clangd.mmap_threshold_kb, ==, 0);
  g_assert_false(app.settings.clangd.pch_on_disk);
  settings = settings_window();
  g_assert_nonnull(settings);
  g_assert_cmpstr(gtk_stack_get_visible_child_name(settings_stack(settings)), ==, "c");

  g_signal_emit_by_name(button_labeled(GTK_WIDGET(settings), "t-code defaults"), "clicked");
  settle();
  g_assert_cmpint(app.settings.clangd.threads, ==, 2);
  g_assert_cmpint(app.settings.clangd.arenas, ==, 1);
  g_assert_cmpint(app.settings.clangd.mmap_threshold_kb, ==, 64);
  g_assert_true(app.settings.clangd.pch_on_disk && app.settings.clangd.preamble_dir);
  settings = settings_window();
  g_assert_nonnull(settings);
  gtk_stack_set_visible_child_name(settings_stack(settings), "general"); /* as it was, for the other tests */
  gtk_window_destroy(settings);
  settle();
}

/* "Help: Having a Problem?": the new issue's address carries the version; the clangd button switches
 * between the presets, saying which one runs. */
static void test_problem_window(void)
{
  g_autofree char *url = problem_issue_url();
  GtkWindow *window = NULL;
  GtkWidget *button;

  g_assert_true(g_str_has_prefix(url, "https://github.com/suacayipkisi/t-code/issues/new?body=t-code%20"));
  g_assert_nonnull(strstr(url, TCODE_VERSION));
  g_assert_null(strchr(url, ' '));
  g_assert_null(strchr(url, '\n'));

  run_command(&app, "Help: Having a Problem?");
  settle();
  GList *all = gtk_window_list_toplevels();
  for (GList *l = all; l; l = l->next)
    if (gtk_widget_has_css_class(l->data, "tcode-problem"))
      window = l->data;
  g_list_free(all);
  g_assert_nonnull(window);
  g_assert_nonnull(button_labeled(GTK_WIDGET(window), "Open a New Issue on GitHub"));

  g_assert_cmpint(app.settings.clangd.threads, ==, 2);
  button = button_labeled(GTK_WIDGET(window), "Use Plain clangd");
  g_assert_nonnull(button);
  g_signal_emit_by_name(button, "clicked");
  settle();
  g_assert_cmpint(app.settings.clangd.threads, ==, 0);
  g_assert_false(app.settings.clangd.pch_on_disk);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Back to t-code Defaults");

  g_signal_emit_by_name(button, "clicked");
  settle();
  g_assert_cmpint(app.settings.clangd.threads, ==, 2);
  g_assert_true(app.settings.clangd.pch_on_disk);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Use Plain clangd");
  gtk_window_destroy(window);
  settle();
}

/* The interface font: GTK's font for everything without one of its own; t-code's own (Inter, built in)
 * unless one is set; "System" on the Appearance page gives the desktop's, "Default" t-code's back;
 * settings.ini keeps it (empty: t-code's, "system": the desktop's). */
static void test_interface_font(void)
{
  GtkSettings *settings = gtk_settings_get_default();
  char *now = NULL;
  GtkWindow *window;

  g_set_str(&app.settings.ui_font, "Serif 13");
  apply_theme(&app);
  g_object_get(settings, "gtk-font-name", &now, NULL);
#ifdef G_OS_WIN32 /* and a font with the symbols it may not have */
  g_assert_cmpstr(now, ==, "Serif,Segoe UI 13");
#else
  g_assert_cmpstr(now, ==, "Serif 13");
#endif
  g_free(now);

  session_save_settings(&app);
  g_clear_pointer(&app.settings.ui_font, g_free);
  session_load_settings(&app);
  g_assert_cmpstr(app.settings.ui_font, ==, "Serif 13");

  show_settings(&app);
  settle();
  window = settings_window();
  g_assert_nonnull(window);
  gtk_stack_set_visible_child_name(settings_stack(window), "appearance");
  GtkWidget *system = button_labeled(GTK_WIDGET(window), "System");
  GtkWidget *standard = button_labeled(GTK_WIDGET(window), "Default");
  g_assert_nonnull(system);
  g_assert_nonnull(standard);
  g_assert_true(gtk_widget_get_sensitive(system));
  g_assert_true(gtk_widget_get_sensitive(standard));

  g_signal_emit_by_name(system, "clicked"); /* the desktop's */
  g_assert_cmpstr(app.settings.ui_font, ==, "system");
  g_assert_false(gtk_widget_get_sensitive(system));
  g_assert_true(gtk_widget_get_sensitive(standard));
  g_object_get(settings, "gtk-font-name", &now, NULL);
  g_assert_false(g_str_has_prefix(now, "Inter"));
  g_free(now);
  session_load_settings(&app);
  g_assert_cmpstr(app.settings.ui_font, ==, "system");

  g_signal_emit_by_name(standard, "clicked"); /* t-code's own: added from its resources */
  g_assert_null(app.settings.ui_font);
  g_assert_false(gtk_widget_get_sensitive(standard));
  g_assert_true(gtk_widget_get_sensitive(system));
  g_object_get(settings, "gtk-font-name", &now, NULL);
  g_assert_true(g_str_has_prefix(now, "Inter Variable") && g_str_has_suffix(now, " 10.5"));
  char *family = g_strndup(now, strlen(now) - strlen(" 10.5"));
  g_strdelimit(family, ",", '\0'); /* the first: the one after it only fills in symbols */
  g_assert_nonnull(pango_font_map_get_family(pango_cairo_font_map_get_default(), family));
  g_free(family);
  g_free(now);
#ifdef G_OS_WIN32 /* symbols Inter does not have; elsewhere it depends on the fonts installed */
  settle();
  PangoLayout *symbols = gtk_widget_create_pango_layout(app.status.bar, "\u23f8 \u26a0 \u27f6 \u2387");
  g_assert_cmpint(pango_layout_get_unknown_glyphs_count(symbols), ==, 0);
  g_object_unref(symbols);
#endif
  GtkWidget *shown = gtk_widget_get_first_child(gtk_widget_get_parent(system));
  g_assert_null(strchr(
      pango_font_description_get_family(gtk_font_dialog_button_get_font_desc(GTK_FONT_DIALOG_BUTTON(shown))), ','));
  session_load_settings(&app); /* saved empty: still t-code's */
  g_assert_null(app.settings.ui_font);
  gtk_stack_set_visible_child_name(settings_stack(window), "general"); /* as it was, for the other tests */
  gtk_window_destroy(window);
  settle();
}

/* The Settings window's language drop-down: the one whose second name is English. */
static GtkDropDown *language_choice(GtkWidget *root)
{
  if (GTK_IS_DROP_DOWN(root)) {
    GListModel *names = gtk_drop_down_get_model(GTK_DROP_DOWN(root));
    if (GTK_IS_STRING_LIST(names) && g_list_model_get_n_items(names) >= 2 &&
        g_strcmp0(gtk_string_list_get_string(GTK_STRING_LIST(names), 1), "English") == 0)
      return GTK_DROP_DOWN(root);
  }
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
    GtkDropDown *found = language_choice(child);
    if (found)
      return found;
  }
  return NULL;
}

/* The desktop's by default (no value; "system", which 0.5.7 wrote, is the same), English saved as "en". */
static void test_language_setting(void)
{
  GtkWindow *window;
  GtkDropDown *choice;

  g_clear_pointer(&app.settings.language, g_free);
  show_settings(&app);
  settle();
  window = settings_window();
  g_assert_nonnull(window);
  choice = language_choice(GTK_WIDGET(window));
  g_assert_nonnull(choice);
  g_assert_cmpuint(gtk_drop_down_get_selected(choice), ==, 0);
  gtk_drop_down_set_selected(choice, 1);
  g_assert_cmpstr(app.settings.language, ==, "en");
  session_load_settings(&app);
  g_assert_cmpstr(app.settings.language, ==, "en");
  gtk_drop_down_set_selected(choice, 0);
  g_assert_null(app.settings.language);
  session_load_settings(&app);
  g_assert_null(app.settings.language);
  g_set_str(&app.settings.language, "system");
  session_save_settings(&app);
  session_load_settings(&app);
  g_assert_null(app.settings.language);
  session_save_settings(&app);
  gtk_window_destroy(window);
  settle();
}

static int command_named(const char *name)
{
  for (int i = 0; i < command_count(); i++)
    if (strcmp(command_name(i), name) == 0)
      return i;
  g_assert_not_reached();
}

/* Settings > Keyboard Shortcuts: a key given to one command leaves the one that had it, goes into
 * keybindings.ini and shows on the page; the defaults come back and the file goes. */
static void test_user_shortcuts(void)
{
  int line = command_named("Toggle Line Comment"), block = command_named("Toggle Block Comment");
  char *path = g_build_filename(g_get_user_config_dir(), "t-code", "keybindings.ini", NULL), *text = NULL;
  GtkWindow *settings;
  GtkWidget *page;

  g_assert_cmpstr(command_shortcut(block), ==, "Alt+C");
  g_assert_false(command_shortcut_changed(block));
  g_assert_cmpstr(command_shortcut(command_named("Show Hover")), ==, "Alt+K");
  g_assert_cmpint(command_set_shortcut(&app, line, GDK_KEY_C, GDK_ALT_MASK), ==, block);
  g_assert_cmpstr(command_shortcut(line), ==, "Alt+C");
  g_assert_null(command_shortcut(block));
  g_assert_true(command_shortcut_changed(block));
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "Toggle Line Comment=<Alt>c"));
  g_assert_nonnull(strstr(text, "Toggle Block Comment="));
  g_free(text);

  show_settings(&app);
  settle();
  settings = settings_window();
  gtk_stack_set_visible_child_name(settings_stack(settings), "keys");
  page = gtk_stack_get_child_by_name(settings_stack(settings), "keys");
  g_assert_nonnull(page);
  g_assert_cmpint(count_of(page, GTK_TYPE_SEARCH_ENTRY), ==, 1);
  g_assert_true(says(page, "Toggle Block Comment"));
  g_assert_true(says(page, "Alt+C"));
  gtk_stack_set_visible_child_name(settings_stack(settings), "general"); /* as it was, for the other tests */
  gtk_window_destroy(settings);
  settle();

  command_set_shortcut(&app, block, GDK_KEY_k, GDK_CONTROL_MASK | GDK_SHIFT_MASK); /* Delete Line's */
  g_assert_null(command_shortcut(command_named("Delete Line")));
  command_reset_shortcut(&app, command_named("Delete Line"));
  command_reset_shortcut(&app, block);
  command_reset_shortcut(&app, line);
  g_assert_cmpstr(command_shortcut(block), ==, "Alt+C");
  g_assert_cmpstr(command_shortcut(line), ==, "Ctrl+/");
  g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
  g_free(path);
}

static gboolean keys_are(gconstpointer keys)
{
  return g_strcmp0(command_shortcut(command_named("Show Hover")), keys) == 0;
}

/* keybindings.ini edited by hand: its keys apply when it is saved, a file with a typo changes nothing, a change
 * in Settings keeps the user's comments, and without the file the defaults are back. */
static void test_keybindings_file(void)
{
  char *path = keybindings_file(), *text = NULL;
  int hover = command_named("Show Hover"), line = command_named("Toggle Line Comment");

  open_keybindings_file(&app);
  settle();
  assert_tabs("keybindings.ini");
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_true(g_str_has_prefix(text, "# Your keyboard shortcuts"));
  g_assert_true(g_str_has_suffix(text, "\n[keybindings]\n"));
  g_free(text);
  close_everything();

  g_assert_true(g_file_set_contents(path, "[keybindings]\n# mine\nShow Hover=<Control>F1\n", -1, NULL));
  run_until(keys_are, "Ctrl+F1");
  g_assert_cmpstr(command_shortcut(hover), ==, "Ctrl+F1");
  press_shortcut("<Control>F1"); /* asserts that the window has it */

  g_assert_true(g_file_set_contents(path, "[keybindings\nShow Hover=F8\n", -1, NULL));
  char *problem = commands_reload_keys(&app);
  g_assert_nonnull(problem);
  g_free(problem);
  g_assert_cmpstr(command_shortcut(hover), ==, "Ctrl+F1");
  g_assert_true(g_file_set_contents(path, "[keybindings]\nShow Hover=nokey\nNo Such=F8\n", -1, NULL));
  problem = commands_reload_keys(&app);
  g_assert_cmpstr(problem, ==, "\"nokey\" for \"Show Hover\" is not a key");
  g_free(problem);
  g_assert_cmpstr(command_shortcut(hover), ==, "Alt+K");

  g_assert_true(g_file_set_contents(path, "[keybindings]\n# mine\nShow Hover=<Control>F1\n", -1, NULL));
  g_assert_null(commands_reload_keys(&app));
  command_set_shortcut(&app, line, GDK_KEY_F8, 0);
  g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
  g_assert_nonnull(strstr(text, "# mine\nShow Hover=<Control>F1"));
  g_assert_nonnull(strstr(text, "Toggle Line Comment=F8"));
  g_free(text);

  g_assert_cmpint(g_remove(path), ==, 0);
  run_until(keys_are, "Alt+K");
  g_assert_cmpstr(command_shortcut(hover), ==, "Alt+K");
  g_assert_cmpstr(command_shortcut(line), ==, "Ctrl+/");
  g_free(path);
}

/* The windows in Turkish: each opens and has its texts in it (a format string taken wrong would warn or crash). */
static void test_turkish_windows(void)
{
  char *path = put(app.project.root, "sablon.c", "int main(void) { return 0; }\n", 0644);

  if (!g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) {
    g_test_skip("msgfmt is not installed");
    g_free(path);
    return;
  }
  open_file(&app, path);
  settle();
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  g_assert_nonnull(tab);
  i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");

  show_plugins_window_at(&app, "word-count", FALSE);
  settle();
  GtkWindow *shown = window_titled("Eklentiler");
  g_assert_nonnull(shown);
  g_assert_true(says(GTK_WIDGET(shown), "GETİRDİKLERİ"));
  g_assert_true(says(GTK_WIDGET(shown), "eklenti klasörünüz"));
  gtk_window_destroy(shown);

  show_processes(&app);
  settle();
  g_assert_nonnull(shown = window_titled("Süreç İzleyici"));
  g_assert_true(says(GTK_WIDGET(shown), "Sahibine göre"));
  g_assert_true(says(GTK_WIDGET(shown), "Süreçler"));
  gtk_window_destroy(shown);

  show_save_template(&app, tab);
  settle();
  g_assert_nonnull(shown = window_titled("Şablon Olarak Kaydet"));
  g_assert_true(says(GTK_WIDGET(shown), "sablon.c dosyasını şablon olarak kaydet"));
  gtk_window_destroy(shown);

  show_lsp_install(&app, "pylsp");
  settle();
  g_assert_nonnull(shown = window_titled("pylsp Kurulumu"));
  g_assert_true(says(GTK_WIDGET(shown), "Python dil sunucusu (pylsp) kurulu değil"));
  gtk_window_destroy(shown);

  show_keybinds(&app);
  settle();
  g_assert_nonnull(shown = window_titled("Klavye Kısayolları"));
  g_assert_true(says(GTK_WIDGET(shown), "Sekmeye geç"));
  g_assert_true(says(GTK_WIDGET(shown), "Tıklama"));
  g_assert_true(says(GTK_WIDGET(shown), "Ctrl+J")); /* a command's keys stay */
  gtk_window_destroy(shown);

  char *summary = project_summary(&app);
  g_assert_null(strstr(summary, "Nothing"));
  g_free(summary);
  i18n_load_file(NULL);
  remove_tab(tab);
  settle();
  g_unlink(path);
  g_free(path);
}

static gboolean window_open(gconstpointer title)
{
  return window_titled(title) != NULL;
}

/* Settings, Keyboard Shortcuts and the Process Monitor carry "tcode-dialog": an edge that shows on
 * black themes too. */
static void test_dialog_edge(void)
{
  static const char *const dialogs[][2] = { { "Settings…", "Settings" },
                                            { "Keyboard Shortcuts", "Keyboard Shortcuts" },
                                            { "Help: Process Monitor", "Process Monitor" } };

  for (size_t i = 0; i < G_N_ELEMENTS(dialogs); i++) {
    run_command(&app, dialogs[i][0]);
    run_until(window_open, dialogs[i][1]); /* a slow run (ASan) may need longer than a fixed wait */
    GtkWindow *window = window_titled(dialogs[i][1]);
    g_assert_nonnull(window);
    g_assert_true(gtk_widget_has_css_class(GTK_WIDGET(window), "tcode-dialog"));
    gtk_window_destroy(window);
    settle();
  }
}

/* Whether the text at the offset shows in the color, or (NULL) in no color of its own. */
static gboolean shows_in(Tab *tab, int offset, const GdkRGBA *color)
{
  GtkTextIter at;
  GdkRGBA *shown = NULL;

  gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(tab->buffer), &at, offset);
  GSList *tags = gtk_text_iter_get_tags(&at); /* the last one wins */
  for (GSList *each = tags; each; each = each->next) {
    gboolean set = FALSE;
    g_object_get(each->data, "foreground-set", &set, NULL);
    if (set) {
      g_clear_pointer(&shown, gdk_rgba_free);
      g_object_get(each->data, "foreground-rgba", &shown, NULL);
    }
  }
  gboolean same = color ? shown && gdk_rgba_equal(shown, color) : !shown;
  g_slist_free(tags);
  g_clear_pointer(&shown, gdk_rgba_free);
  return same;
}

/* Insane Minimal mode without code coloring: comments are gray, the code is not; typed ones and another color
 * theme's too. With coloring, or out of the mode, nothing is. */
static void test_minimal_comments(void)
{
  char *path = put(app.project.root, "gray.c", "int a; // one\n/* two\n   three */\nint b;\n", 0644);
  gboolean plain = app.settings.plain;
  char *theme = g_strdup(palette_id());

  settings_set_minimal(&app, TRUE);
  gboolean mode_plain = app.settings.plain;
  if (!mode_plain)
    toggle_syntax(&app); /* F7 */
  open_file(&app, path);
  wait_loaded();
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  g_assert_nonnull(tab);
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  gtk_source_buffer_ensure_highlight(tab->buffer, &start, &end);
  g_assert_true(shows_in(tab, 0, NULL));
  g_assert_true(shows_in(tab, 10, palette_rgba(PAL_FG_FAINT)));
  g_assert_true(shows_in(tab, 24, palette_rgba(PAL_FG_FAINT))); /* the second line of a block */
  g_assert_true(shows_in(tab, 34, NULL));

  gtk_text_buffer_get_end_iter(buffer, &end);
  gtk_text_buffer_insert(buffer, &end, "// new\n", -1);
  gint64 typed = g_get_monotonic_time();
  int at = gtk_text_buffer_get_char_count(buffer) - 3;
  while (!shows_in(tab, at, palette_rgba(PAL_FG_FAINT)) && g_get_monotonic_time() - typed < 5 * G_USEC_PER_SEC)
    g_main_context_iteration(NULL, FALSE); /* GtkSourceView reads it when idle */
  g_test_message("typed comment gray after %.1f ms", (g_get_monotonic_time() - typed) / 1000.0);
  g_assert_true(shows_in(tab, at, palette_rgba(PAL_FG_FAINT)));

  color_theme_apply(&app, "light-classic");
  g_assert_cmpstr(palette_id(), ==, "light-classic");
  g_assert_true(shows_in(tab, 10, palette_rgba(PAL_FG_FAINT)));
  color_theme_apply(&app, theme);

  toggle_syntax(&app);
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  gtk_source_buffer_ensure_highlight(tab->buffer, &start, &end);
  g_assert_true(shows_in(tab, 10, palette_rgba(PAL_COMMENT)));
  toggle_syntax(&app);
  g_assert_true(shows_in(tab, 10, palette_rgba(PAL_FG_FAINT)));

  settings_set_minimal(&app, FALSE);
  if (!app.settings.plain)
    toggle_syntax(&app);
  g_assert_true(shows_in(tab, 10, NULL)); /* the usual mode stays as it was */
  if (app.settings.plain != plain)
    toggle_syntax(&app);

  settings_set_minimal(&app, TRUE);
  if (app.settings.plain != mode_plain)
    toggle_syntax(&app);
  settings_set_minimal(&app, FALSE);
  gtk_text_buffer_set_modified(buffer, FALSE);
  remove_tab(tab);
  g_unlink(path);
  g_free(theme);
  g_free(path);
}

static void add_tests(void)
{
  g_test_add_func("/window/first-run-layout", test_first_run_layout);
  g_test_add_func("/window/font-fallback", test_font_fallback);
  g_test_add_func("/window/fuzzy-long", test_fuzzy_long);
  g_test_add_func("/window/settings-moved", test_settings_moved);
  g_test_add_func("/window/settings-edited", test_settings_edited);
  g_test_add_func("/window/settings-typo", test_settings_typo);
  g_test_add_func("/window/minimal-mode", test_minimal_mode);
  g_test_add_func("/window/minimal-comments", test_minimal_comments);
  g_test_add_func("/window/tab-keys", test_tab_keys);
  g_test_add_func("/window/key-hints", test_key_hints);
  g_test_add_func("/window/completion-closed", test_completion_closed);
  g_test_add_func("/window/open-user-files", test_open_user_files);
  g_test_add_func("/window/settings-pages", test_settings_pages);
  g_test_add_func("/window/settings-clangd-presets", test_settings_clangd_presets);
  g_test_add_func("/window/problem-window", test_problem_window);
  g_test_add_func("/window/interface-font", test_interface_font);
  g_test_add_func("/window/language-setting", test_language_setting);
  g_test_add_func("/window/user-shortcuts", test_user_shortcuts);
  g_test_add_func("/window/keybindings-file", test_keybindings_file);
  g_test_add_func("/window/turkish-windows", test_turkish_windows);
  g_test_add_func("/window/theme-preview", test_theme_preview);
  g_test_add_func("/window/theme-current-line", test_theme_current_line);
  g_test_add_func("/window/theme-insane-dark", test_theme_insane_dark);
  g_test_add_func("/window/theme-extreme-family", test_theme_extreme_family);
  g_test_add_func("/window/theme-terminal-background", test_theme_terminal_background);
  g_test_add_func("/window/selection-opacity", test_selection_opacity);
  g_test_add_func("/window/dialog-edge", test_dialog_edge);
  g_test_add_func("/window/theme-renamed", test_theme_renamed);
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
