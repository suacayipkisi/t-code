#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: the Markdown and HTML previews
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

#include <time.h>

/* The processor time this thread has used, in microseconds: how much work something was, however busy the machine. */
static inline gint64 cpu_time(void)
{
  struct timespec now;

  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
  return (gint64)now.tv_sec * G_USEC_PER_SEC + now.tv_nsec / 1000;
}

static gboolean lines_are(gconstpointer data)
{
  const char *path = ((const char *const *)data)[0];
  int want = GPOINTER_TO_INT(((const void *const *)data)[1]), n = 0;
  char *text = NULL;

  if (g_file_get_contents(path, &text, NULL, NULL))
    for (char *c = text; *c; c++)
      n += *c == '\n';
  g_free(text);
  return n == want;
}

/* A README with many web images fetches four at a time (the rest wait for one to end), and none with
 * "Web images in previews" off. curl is a script that notes each start and fails when told to. */
static void test_preview_web_images(void)
{
  char *bin = g_build_filename(app.project.root, "web-bin", NULL), *log = g_build_filename(bin, "started", NULL);
  char *saved_path = g_strdup(g_getenv("PATH")),
       *path_env = g_strdup_printf("%s" G_SEARCHPATH_SEPARATOR_S "%s", bin, saved_path ? saved_path : "");
  char *go = g_build_filename(bin, "go", NULL); /* no fetch ends before this file is there */
  char *script =
      g_strdup_printf("#!/bin/sh\necho x >> '%s'\nuntil [ -e '%s' ]; do sleep 0.05; done\nexit 22\n", log, go);
  GString *readme = g_string_new("# Badges\n\n");
  char *path;
  const void *wait[2] = { log, NULL };

  for (int i = 0; i < 10; i++)
    g_string_append_printf(readme, "![b%d](https://example.invalid/b%d.svg)\n", i, i);
  char *curl = put(bin, "curl", script, 0755);
  add_cmd(curl);
  g_free(curl);
  path = put(app.project.root, "BADGES.md", readme->str, 0644);
  g_setenv("PATH", path_env, TRUE);
  if (!found_in(bin, "curl")) {
    g_test_skip("another curl is found before the fake one");
    g_setenv("PATH", saved_path, TRUE);
    g_string_free(readme, TRUE);
    g_free(path);
    g_free(script);
    g_free(path_env);
    g_free(saved_path);
    g_free(go);
    g_free(log);
    g_free(bin);
    return;
  }
  app.settings.web_images = TRUE; /* the default */

  open_preview_rendered(path);
  wait[1] = GINT_TO_POINTER(4);
  assert_soon(lines_are, wait);
  run_for(150); /* still four: the others wait */
  g_assert_true(lines_are(wait));
  g_assert_true(g_file_set_contents(go, "", 0, NULL));
  wait[1] = GINT_TO_POINTER(10);
  assert_soon(lines_are, wait); /* then the rest, as each ends */
  close_everything();

  g_unlink(log);
  app.settings.web_images = FALSE;
  open_preview_rendered(path);
  run_for(300);
  g_assert_false(g_file_test(log, G_FILE_TEST_EXISTS));
  app.settings.web_images = TRUE;
  close_everything();

  g_setenv("PATH", saved_path, TRUE);
  g_string_free(readme, TRUE);
  g_free(path);
  g_free(script);
  g_free(path_env);
  g_free(saved_path);
  g_free(go);
  g_free(log);
  g_free(bin);
}

#ifdef HAVE_WEBKIT
static int preview_tabs(void)
{
  int n = 0;

  for (int i = 0; i < tab_count(&app); i++)
    n += tab_nth(&app, i)->kind == TAB_PREVIEW;
  return n;
}

static gboolean web_title_is(gconstpointer title)
{
  Tab *tab = current_tab(&app);
  const char *shown = tab && tab->preview && tab->preview->webkit
                          ? webkit_web_view_get_title(WEBKIT_WEB_VIEW(tab->preview->webkit))
                          : NULL;
  return g_strcmp0(shown, title) == 0;
}

/* HTML previews are WebKit views: one tab shows them in turn (another file's preview takes it over), "Open
 * Preview in New Tab" and the "HTML previews in new tabs" setting open tabs of their own, which are never taken
 * over; an HTML file still opens in an editor. */
static void test_preview_html(void)
{
  char *a = put(app.project.root, "a.html", "<html><head><title>Page A</title></head><body>A</body></html>", 0644);
  char *b = put(app.project.root, "b.htm", "<title>Page B</title><p>B", 0644);
  char *c = put(app.project.root, "c.html", "<title>Page C</title><p>C", 0644);
  char *d = put(app.project.root, "d.html", "<title>Page D</title><p>D", 0644);

  /* CI's containers cannot start WebKit's bubblewrap sandbox; the pages here are the test's own */
  g_setenv("WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS", "1", TRUE);
  g_assert_true(has_preview(a) && has_preview(b) && is_html(b) && !is_html(app.project.root));
  open_file(&app, a);
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);

  open_preview(&app, a);
  Tab *shared = current_tab(&app);
  g_assert_cmpint(shared->kind, ==, TAB_PREVIEW);
  g_assert_nonnull(shared->preview->webkit);
  run_until(web_title_is, "Page A");

  open_preview(&app, b); /* takes the tab over */
  g_assert_cmpint(preview_tabs(), ==, 1);
  g_assert_true(current_tab(&app) == shared);
  g_assert_cmpstr(shared->path, ==, b);
  g_assert_null(find_tab(&app, TAB_PREVIEW, a));
  run_until(web_title_is, "Page B");

  open_preview_in_new_tab(&app, c); /* a tab of its own */
  Tab *own = current_tab(&app);
  g_assert_cmpint(preview_tabs(), ==, 2);
  g_assert_true(own != shared);
  open_preview(&app, a); /* the shared tab again, not c's */
  g_assert_true(current_tab(&app) == shared);
  g_assert_cmpstr(own->path, ==, c);
  g_assert_cmpstr(shared->path, ==, a);
  open_preview_in_new_tab(&app, c); /* shown already: switched to */
  g_assert_true(current_tab(&app) == own);
  g_assert_cmpint(preview_tabs(), ==, 2);

  app.settings.html_new_tabs = TRUE;
  open_preview(&app, d);
  g_assert_cmpint(preview_tabs(), ==, 3);
  g_assert_cmpstr(shared->path, ==, a);
  app.settings.html_new_tabs = FALSE;

  open_file(&app, b); /* the shared tab follows the HTML file shown in an editor */
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(shared->path, ==, b);
  g_assert_cmpstr(own->path, ==, c);
  select_tab(own); /* the page's right-click menu opens its file as text */
  g_assert_true(gtk_widget_activate_action(own->preview->webkit, "preview.open-text", NULL));
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(current_tab(&app)->path, ==, c);

  /* HTML previews have their own size: the Markdown one leaves them, Ctrl+= in one changes only theirs. */
  set_preview_zoom_scale(&app, 1.5);
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(shared->preview->webkit)), ==, 1.0);
  set_preview_zoom_scale(&app, 1.0);
  set_html_preview_zoom_scale(&app, 1.5);
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(shared->preview->webkit)), ==, 1.5);
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(own->preview->webkit)), ==, 1.5);
  select_tab(own);
  run_command(&app, "Zoom In");
  g_assert_cmpfloat_with_epsilon(app.settings.html_preview_scale, 1.65, 1e-9);
  g_assert_cmpfloat(app.settings.preview_scale, ==, 1.0);
  run_command(&app, "Reset Zoom");
  g_assert_cmpfloat(webkit_web_view_get_zoom_level(WEBKIT_WEB_VIEW(shared->preview->webkit)), ==, 1.0);
  select_tab(shared);
  gtk_widget_grab_focus(shared->page);
  run_for(50);
  g_assert_true(press_shortcut("<Control>w")); /* closes the WebKit view's tab as well */
  run_for(50);
  g_assert_cmpint(preview_tabs(), ==, 2);
  close_everything();

  g_free(a);
  g_free(b);
  g_free(c);
  g_free(d);
}
#endif

static Preview *shown_preview; /* preview_shows()'s */

/* Whether shown_preview's text has text in it. */
static gboolean preview_shows(gconstpointer text)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(shown_preview->buffer, &start, &end);
  char *all = gtk_text_buffer_get_text(shown_preview->buffer, &start, &end, FALSE);
  gboolean found = strstr(all, text) != NULL;
  g_free(all);
  return found;
}

/* "Markdown previews in one tab" (off by default): another Markdown file's preview takes that tab over, and it
 * follows the Markdown file shown in an editor; "Open Preview in New Tab" opens one of its own, never taken over.
 * A preview tab's menu opens its file as text. */
static void test_preview_one_tab(void)
{
  char *first = put(app.project.root, "first.md", "# First heading\n", 0644);
  char *second = put(app.project.root, "second.md", "# Second heading\n", 0644);
  char *third = put(app.project.root, "third.md", "# Third heading\n", 0644);

  open_preview_rendered(first); /* off: each in a tab of its own */
  open_preview_rendered(second);
  g_assert_nonnull(find_tab(&app, TAB_PREVIEW, first));
  close_everything();

  app.settings.markdown_single = TRUE;
  open_preview_rendered(first);
  Tab *shared = current_tab(&app);
  shown_preview = shared->preview;
  open_preview(&app, second); /* takes the tab over */
  g_assert_true(current_tab(&app) == shared);
  g_assert_cmpstr(shared->path, ==, second);
  g_assert_null(find_tab(&app, TAB_PREVIEW, first));
  run_until(preview_shows, "Second heading");

  open_preview_in_new_tab(&app, first); /* a tab of its own */
  Tab *own = current_tab(&app);
  g_assert_true(own != shared && own->preview->own_tab);

  open_file(&app, third); /* the shared tab follows the editor, not the own one */
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(shared->path, ==, third);
  g_assert_cmpstr(own->path, ==, first);
  run_until(preview_shows, "Third heading");
  open_file(&app, first); /* shown in a preview of its own already: the shared tab stays */
  g_assert_cmpstr(shared->path, ==, third);

  select_tab(shared); /* "Open as Text", from the tab's menu */
  run_for(20);
  tab_menu(shared, shared->item, 1, 1);
  choose_menu_item(shared->item, "Open as Text");
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(current_tab(&app)->path, ==, third);

  select_tab(own); /* and from the preview's own right-click menu */
  run_for(20);
  GMenuModel *extra = gtk_text_view_get_extra_menu(own->preview->view);
  char *action = NULL;
  g_assert_true(extra && g_menu_model_get_n_items(extra) == 1);
  g_assert_true(g_menu_model_get_item_attribute(extra, 0, G_MENU_ATTRIBUTE_ACTION, "s", &action));
  g_assert_cmpstr(action, ==, "preview.open-text");
  g_free(action);
  g_assert_true(gtk_widget_activate_action(GTK_WIDGET(own->preview->view), "preview.open-text", NULL));
  g_assert_cmpint(current_tab(&app)->kind, ==, TAB_EDITOR);
  g_assert_cmpstr(current_tab(&app)->path, ==, first);
  app.settings.markdown_single = FALSE;
  close_everything();

  g_free(first);
  g_free(second);
  g_free(third);
}

/* Ctrl+W closes a preview tab with the keyboard in it, as it does an editor; the other editing keys (Ctrl+F) still
 * go on to the preview. Tabs show their file's icon, the one the Files panel shows. */
static void test_preview_close_key(void)
{
  char *readme = put(app.project.root, "KEYS.md", "# Keys\n\ntext\n", 0644);
  char *source = put(app.project.root, "keys.c", "int x;\n", 0644);

  open_file(&app, source);
  Tab *editor = current_tab(&app);
  g_assert_cmpstr(gtk_image_get_icon_name(editor->icon), ==, file_icon("keys.c", FALSE, FALSE)->name[palette_light()]);
  g_assert_true(gtk_widget_get_visible(GTK_WIDGET(editor->icon)));

  open_preview_rendered(readme);
  Tab *preview = current_tab(&app);
  g_assert_cmpint(preview->kind, ==, TAB_PREVIEW);
  g_assert_cmpstr(gtk_image_get_icon_name(preview->icon), ==,
                  file_icon("KEYS.md", FALSE, FALSE)->name[palette_light()]);
  GtkWidget *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(preview->page));
  gtk_widget_grab_focus(view);
  run_for(50);
  g_assert_false(press_shortcut("<Control>f")); /* an editor's key: not here */
  g_assert_true(press_shortcut("<Control>w"));
  run_for(50);
  g_assert_null(find_tab(&app, TAB_PREVIEW, readme));
  g_assert_nonnull(find_tab(&app, TAB_EDITOR, source));
  close_everything();

  g_free(source);
  g_free(readme);
}

static gboolean has_tag(GtkTextIter *iter, const char *name)
{
  return gtk_text_iter_has_tag(
      iter, gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(gtk_text_iter_get_buffer(iter)), name));
}

/* The Markdown preview looks: quotes are not italic, <sub> text is smaller and lower, a link is
 * underlined only under the pointer, and nothing scrolls sideways. */
static void test_preview_look(void)
{
  char *path = g_build_filename(app.project.root, "look.md", NULL);
  GtkEventController *motion = NULL;
  GtkTextIter iter;
  GdkRectangle where;
  int x, y;

  g_assert_true(
      g_file_set_contents(path,
                          "# Title\n\n"
                          "> quoted **bold**\n\n"
                          "<sub>a caption</sub>\n\n"
                          "see [the link](https://example.com) here\n\n"
                          "```c\nint a_very_long_line_of_code_that_is_much_wider_than_the_view = 1; // and more\n```\n",
                          -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkPolicyType hpolicy;

  gtk_scrolled_window_get_policy(GTK_SCROLLED_WINDOW(tab->page), &hpolicy, NULL);
  g_assert_cmpint(hpolicy, ==, GTK_POLICY_EXTERNAL);

  iter = preview_find(buffer, "quoted");
  g_assert_true(has_tag(&iter, "quote"));
  GSList *tags = gtk_text_iter_get_tags(&iter);
  for (GSList *each = tags; each; each = each->next) {
    gboolean italic;
    g_object_get(each->data, "style-set", &italic, NULL);
    g_assert_false(italic);
  }
  g_slist_free(tags);
  iter = preview_find(buffer, "a caption");
  g_assert_true(has_tag(&iter, "sub")); /* smaller and lowered */

  iter = preview_find(buffer, "the link");
  g_assert_true(has_tag(&iter, "link"));
  g_assert_false(has_tag(&iter, "link-hover"));
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(view));
  for (guint i = 0; !motion && i < g_list_model_get_n_items(controllers); i++) {
    GtkEventController *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_MOTION(controller))
      motion = controller;
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(motion);
  gtk_text_iter_forward_chars(&iter, 2);
  /* Where the link is once the view is laid out (under load that takes a while): the point found
   * must lead back to the link. */
  gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  GtkTextIter back;
  do {
    run_for(20);
    gtk_text_view_get_iter_location(view, &iter, &where);
    gtk_text_view_get_iter_at_location(view, &back, where.x + 1, where.y + where.height / 2);
  } while ((where.height <= 0 || !has_tag(&back, "link")) && g_get_monotonic_time() < end);
  if (where.height > 0) {
    gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, where.x + 1, where.y + where.height / 2, &x,
                                          &y);
    g_signal_emit_by_name(motion, "motion", (double)x, (double)y);
    iter = preview_find(buffer, "the link");
    gtk_text_iter_forward_chars(&iter, 2);
    g_assert_true(has_tag(&iter, "link-hover"));
    g_signal_emit_by_name(motion, "leave");
    iter = preview_find(buffer, "the link");
    gtk_text_iter_forward_chars(&iter, 2);
    g_assert_false(has_tag(&iter, "link-hover"));
  }

  iter = preview_find(buffer, "int a_very_long");
  g_assert_true(has_tag(&iter, "pre"));
  GtkWrapMode wrap;
  g_object_get(gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), "pre"), "wrap-mode", &wrap, NULL);
  g_assert_cmpint(wrap, !=, GTK_WRAP_NONE); /* a long line wraps: the preview does not scroll sideways */

  /* Ctrl+= in a preview tab sizes the previews' text only, not the editors'; Ctrl+0 brings it back. */
  GtkTextTag *base = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), "base");
  double before, after;
  g_object_get(base, "size-points", &before, NULL);
  run_command(&app, "Zoom In");
  g_object_get(base, "size-points", &after, NULL);
  g_assert_cmpfloat_with_epsilon(app.settings.preview_scale, 1.1, 1e-9);
  g_assert_cmpfloat(app.settings.font_scale, ==, 1.0);
  g_assert_cmpfloat_with_epsilon(after, before * 1.1, 0.01); /* Pango keeps 1/1024 points */
  run_command(&app, "Reset Zoom");
  g_assert_cmpfloat(app.settings.preview_scale, ==, 1.0);
  g_assert_cmpfloat(app.settings.font_scale, ==, 1.0);

  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* The paintables (formulas) in the preview's buffer, in order; the caller frees the array. */
static GPtrArray *preview_formulas(GtkTextBuffer *buffer, GArray *offsets)
{
  GPtrArray *formulas = g_ptr_array_new();
  GtkTextIter iter;

  for (gtk_text_buffer_get_start_iter(buffer, &iter); !gtk_text_iter_is_end(&iter); gtk_text_iter_forward_char(&iter)) {
    GdkPaintable *paintable = gtk_text_iter_get_paintable(&iter);
    if (paintable) {
      int offset = gtk_text_iter_get_offset(&iter);
      g_ptr_array_add(formulas, paintable);
      g_array_append_val(offsets, offset);
    }
  }
  return formulas;
}

/* How far a tag at the iter lowers the text (a formula's depth), in Pango units. */
static int lowered(GtkTextIter *iter)
{
  GSList *tags = gtk_text_iter_get_tags(iter);
  int rise = 0;

  for (GSList *each = tags; each; each = each->next) {
    gboolean set;
    int value;
    g_object_get(each->data, "rise-set", &set, "rise", &value, NULL);
    if (set)
      rise = value;
  }
  g_slist_free(tags);
  return -rise;
}

/* TeX math in the preview: $...$ inline on the baseline (a fraction reaches below it), $$...$$ and
 * ```math centered on lines of their own, prices stay text, broken TeX still shows (too deep: nothing); a quote that
 * starts with [!WARNING] is an alert. Images and links with an empty target (half typed) show their text. */
static void test_preview_math(void)
{
  char *path = g_build_filename(app.project.root, "math.md", NULL);
  GString *deep = g_string_new("$");
  GArray *offsets = g_array_new(FALSE, FALSE, sizeof(int));
  GtkTextIter iter;

  for (int i = 0; i < 300; i++)
    g_string_append_c(deep, '{');
  g_string_append(deep, "x$\n\n");
  GString *sqrts = g_string_new("$"); /* nested through commands, no "{": cut, not a stack overflow */
  for (int i = 0; i < 100000; i++)
    g_string_append(sqrts, "\\sqrt");
  g_string_append(sqrts, " x$\n\n");
  char *text =
      g_strconcat("Empty targets ![alt]() and [a link]().\n\n| h |\n|---|\n| ![c]() [d]() |\n\n"
                  "Inline $x^2$ and $\\frac{a}{b}$ here.\n\n"
                  "$$\\sum_{i=1}^n i = \\frac{n(n+1)}{2}$$\n\n"
                  "```math\n\\begin{aligned} a &= b \\\\ c &= \\left( \\sqrt[3]{d} \\right) \\end{aligned}\n```\n\n"
                  "Broken $\\frac{\\left( {x \\foo$ and ",
                  deep->str,
                  "> [!WARNING]\n> careful [link](#x)\n\n"
                  "Costs $5 and $10.\n\n",
                  sqrts->str, "$\\hspace{1e999em}x$\n", NULL);
  g_assert_true(g_file_set_contents(path, text, -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);

  GPtrArray *formulas = preview_formulas(buffer, offsets);
  g_assert_cmpuint(formulas->len, ==, 7); /* the one 300 groups deep shows nothing, without crashing */
  g_assert_cmpint(gdk_paintable_get_intrinsic_width(g_ptr_array_index(formulas, 6)), <, 100000); /* 1e999em */
  GdkPaintable *square = g_ptr_array_index(formulas, 0), *fraction = g_ptr_array_index(formulas, 1);
  g_assert_cmpint(gdk_paintable_get_intrinsic_height(fraction), >, gdk_paintable_get_intrinsic_height(square));
  gtk_text_buffer_get_iter_at_offset(buffer, &iter, g_array_index(offsets, int, 1));
  g_assert_cmpint(lowered(&iter), >, 0); /* the denominator goes below the baseline */
  g_assert_false(has_tag(&iter, "math-display"));
  for (guint i = 2; i <= 3; i++) {
    gtk_text_buffer_get_iter_at_offset(buffer, &iter, g_array_index(offsets, int, i));
    g_assert_true(has_tag(&iter, "math-display"));
    g_assert_true(gtk_text_iter_starts_line(&iter));
  }
  GdkPaintable *aligned = g_ptr_array_index(formulas, 3);
  g_assert_cmpint(gdk_paintable_get_intrinsic_height(aligned), >, 2 * gdk_paintable_get_intrinsic_height(square));

  iter = preview_find(buffer, "Costs $5 and $10.");
  iter = preview_find(buffer, "Warning");
  g_assert_true(has_tag(&iter, "alert4"));
  g_assert_false(has_tag(&iter, "quote"));
  gtk_text_buffer_get_start_iter(buffer, &iter);
  g_assert_false(gtk_text_iter_forward_search(&iter, "[!WARNING]", 0, NULL, NULL, NULL));
  iter = preview_find(buffer, "link");
  g_assert_true(has_tag(&iter, "link"));

  g_ptr_array_free(formulas, TRUE);
  g_array_free(offsets, TRUE);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
  g_free(text);
  g_string_free(deep, TRUE);
  g_string_free(sqrts, TRUE);
}

/* The preview shows what GitHub shows: every HTML5 entity, :emoji:, raw HTML (formatting, <sub> and <sup>
 * raised, <kbd>, links, anchors, images, comments over several lines left out, GFM's filtered tags as
 * text), footnotes, <details> that a click on their summary opens, math and images in table cells, and a
 * caption over a diagram it cannot draw. */
static void test_preview_github(void)
{
  char *path = g_build_filename(app.project.root, "github.md", NULL);
  char *svg = g_build_filename(app.project.root, "badge.svg", NULL);
  GtkTextIter iter;
  GdkRectangle where;
  int x, y, pictures = 0;

  g_assert_true(g_file_set_contents(svg,
                                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"10\">"
                                    "<rect width=\"40\" height=\"10\" fill=\"#08c\"/></svg>",
                                    -1, NULL));
  g_assert_true(g_file_set_contents(
      path,
      "Entities &frac12; &NotEqualTilde; &#x1F600; &bogus; and :tada: but :no_such_emoji:\n\n"
      "Tags <ins>under</ins> H<sub>2</sub>O E=mc<sup>2</sup> <kbd>Ctrl</kbd> <a href=\"#end\">html link</a>\n\n"
      "<!-- a comment\nover > lines -->\n\n"
      "<p align=\"center\"><a href=\"https://example.com\"><img src=\"badge.svg\" alt=\"logo\"></a></p>\n\n"
      "A note[^n].\n\n"
      "<details>\n<summary>More</summary>\n\nsecret text\n\n</details>\n\n"
      "| a | b |\n|---|---|\n| $x^2$ | ![c](badge.svg) |\n\n"
      "```mermaid\ngraph TD; A-->B;\n```\n\n"
      "<script>alert(1)</script>\n\n"
      "<a name=\"end\"></a>The end.\n\n"
      "[^n]: The note's text.\n",
      -1, NULL));
  open_preview(&app, path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  gtk_widget_set_size_request(tab->page, 900, -1); /* the tests before may leave the preview narrow */
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(preview_rendered, buffer); /* once the view has its new width */
  iter = preview_find(buffer, "Entities ½ ≂̸ 😀 &bogus; and 🎉 but :no_such_emoji:");
  iter = preview_find(buffer, "under");
  g_assert_true(has_tag(&iter, "underline"));
  iter = preview_find(buffer, "2O");
  g_assert_true(has_tag(&iter, "sub"));
  iter = preview_find(buffer, "2 Ctrl");
  g_assert_true(has_tag(&iter, "sup"));
  iter = preview_find(buffer, "Ctrl");
  g_assert_true(has_tag(&iter, "code"));
  iter = preview_find(buffer, "html link");
  g_assert_true(has_tag(&iter, "link"));
  gtk_text_buffer_get_start_iter(buffer, &iter);
  g_assert_false(gtk_text_iter_forward_search(&iter, "comment", 0, NULL, NULL, NULL));
  g_assert_false(gtk_text_iter_forward_search(&iter, "lines", 0, NULL, NULL, NULL));
  g_assert_false(gtk_text_iter_forward_search(&iter, "[^n]", 0, NULL, NULL, NULL));
  iter = preview_find(buffer, "<script>alert(1)</script>");
  iter = preview_find(buffer, "Mermaid diagram");
  g_assert_true(has_tag(&iter, "caption"));
  iter = preview_find(buffer, "The note's text. ↩");
  iter = preview_find(buffer, "↩");
  g_assert_true(has_tag(&iter, "link"));

  for (gtk_text_buffer_get_start_iter(buffer, &iter); !gtk_text_iter_is_end(&iter); gtk_text_iter_forward_char(&iter)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    guint n = 0;
    GtkWidget **widgets = anchor ? gtk_text_child_anchor_get_widgets(anchor, &n) : NULL;
    if (n && GTK_IS_PICTURE(widgets[0]) && ++pictures == 1)
      g_assert_true(has_tag(&iter, "center")); /* <p align="center"> */
    g_free(widgets);
  }
  g_assert_cmpint(pictures, ==, 2);      /* the SVG drawn, and the one in the table's text */
  iter = preview_find(buffer, "a\tb\n"); /* the table's header: text, its cells at tab stops */
  g_assert_true(has_tag(&iter, "bold"));
  gtk_text_iter_forward_chars(&iter, 4); /* the row below: $x^2$ as a formula */
  g_assert_nonnull(gtk_text_iter_get_paintable(&iter));
  /* shown again (the theme changed, the file was saved): the table's tag is the one made before */
  int tags = gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer));
  preview_restyle(current_tab(&app));
  preview_restyle(current_tab(&app));
  g_assert_cmpint(gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer)), ==, tags);
  iter = preview_find(buffer, "a\tb\n");

  /* <details> is closed: its text is hidden until its summary is clicked. */
  iter = preview_find(buffer, "secret text");
  g_assert_true(has_tag(&iter, "hidden"));
  iter = preview_find(buffer, "▶  More");
  GtkGesture *click = NULL;
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(view));
  for (guint i = 0; !click && i < g_list_model_get_n_items(controllers); i++) {
    GtkEventController *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller))
      click = GTK_GESTURE(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(click);
  /* Wait until the summary stays put: pictures above it load late (slower still under ASan), and
     the lines they sit on grow after the summary has a first place. Found again each time: a picture
     that comes changes the text, and an iterator from before it is not valid any more. */
  gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  int still = 0;
  GdkRectangle before = { 0 };
  do {
    run_for(20);
    iter = preview_find(buffer, "▶  More");
    gtk_text_iter_forward_chars(&iter, 4);
    gtk_text_view_get_iter_location(view, &iter, &where);
    gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, where.x + 1, where.y + where.height / 2, &x,
                                          &y);
    still = where.height > 0 && where.y == before.y && where.height == before.height ? still + 1 : 0;
    before = where;
  } while (still < 5 && g_get_monotonic_time() < end);
  g_signal_emit_by_name(click, "released", 1, (double)x, (double)y);
  iter = preview_find(buffer, "secret text");
  g_assert_false(has_tag(&iter, "hidden"));
  iter = preview_find(buffer, "▼  More");

  gtk_widget_set_size_request(tab->page, -1, -1);
  remove_tab(tab);
  g_unlink(path);
  g_unlink(svg);
  g_free(svg);
  g_free(path);
}

#define LONG_CELL                                                                                                      \
  "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron pi rho sigma tau upsilon phi chi psi omega"

/* The long cell is laid out over several lines (the table is wider than the view). */
static gboolean long_cell_wrapped(gconstpointer buffer)
{
  GtkTextIter start;

  gtk_text_buffer_get_start_iter((GtkTextBuffer *)buffer, &start);
  return gtk_text_iter_forward_search(&start, "omega\n", 0, NULL, NULL, NULL) &&
         !gtk_text_iter_forward_search(&start, LONG_CELL, 0, NULL, NULL, NULL);
}

/* A table's cells as lines: one that fits is one line, a <br> breaks one in two, and a cell wider than the
 * view wraps over several (only then are its words measured). */
static void test_preview_table_lines(void)
{
  char *path = g_build_filename(app.project.root, "table-lines.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "| h1 | h2 |\n|---|---|\n| one<br>two | x |\n\n"
                                    "| w |\n|---|\n| " LONG_CELL " |\n",
                                    -1, NULL));
  open_preview(&app, path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  gtk_widget_set_size_request(tab->page, 300, -1);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(long_cell_wrapped, buffer);
  g_assert_true(long_cell_wrapped(buffer));
  preview_find(buffer, "h1\th2\n");
  preview_find(buffer, "one\tx\ntwo\t\n");
  gtk_widget_set_size_request(tab->page, -1, -1);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* The tab stops (as text) of the line at the n-th needle in the preview: its table's column edges. Free it. */
static char *table_tabs(GtkTextBuffer *buffer, const char *needle, int n)
{
  GtkTextIter iter, end;
  char *tabs = NULL;

  gtk_text_buffer_get_start_iter(buffer, &iter);
  for (int i = 0; i <= n; i++) {
    g_assert_true(gtk_text_iter_forward_search(&iter, needle, 0, &iter, &end, NULL));
    if (i < n)
      iter = end;
  }
  GSList *tags = gtk_text_iter_get_tags(&iter);
  for (GSList *each = tags; each && !tabs; each = each->next) {
    gboolean set;
    PangoTabArray *array = NULL;
    g_object_get(each->data, "tabs-set", &set, "tabs", &array, NULL);
    if (set && array)
      tabs = pango_tab_array_to_string(array);
    if (array)
      pango_tab_array_free(array);
  }
  g_slist_free(tags);
  g_assert_nonnull(tabs);
  return tabs;
}

/* Cells measured once per render for the same text and styles: an identical table gets the same columns, the
 * same text in code (another font) or in a header (bold) gets its own width. */
static void test_preview_table_widths(void)
{
  char *path = g_build_filename(app.project.root, "table-widths.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "| h | v |\n|---|---|\n| wwwwwwww | one |\n\n"
                                    "| h | v |\n|---|---|\n| wwwwwwww | two |\n\n"
                                    "| h | v |\n|---|---|\n| `wwwwwwww` | three |\n\n"
                                    "| wwwwwwww | v |\n|---|---|\n| h | four |\n",
                                    -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextBuffer *buffer =
      gtk_text_view_get_buffer(GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page))));
  char *one = table_tabs(buffer, "wwwwwwww\tone", 0), *two = table_tabs(buffer, "wwwwwwww\ttwo", 0);
  char *code = table_tabs(buffer, "\tthree", 0), *head = table_tabs(buffer, "h\tfour", 0);
  g_assert_cmpstr(one, ==, two);
  g_assert_cmpstr(one, !=, code);
#ifndef G_OS_WIN32 /* its hinted letters are whole pixels wide, a bold w as wide as a regular one */
  g_assert_cmpstr(one, !=, head);
#endif
  g_free(one);
  g_free(two);
  g_free(code);
  g_free(head);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* The foreground of each of the preview's characters up to the text "end of it", as one string. Free it. */
static char *preview_foregrounds(GtkTextBuffer *buffer)
{
  GtkTextIter iter, end;
  GString *all = g_string_new(NULL);

  gtk_text_buffer_get_start_iter(buffer, &iter);
  g_assert_true(gtk_text_iter_forward_search(&iter, "end of it", 0, &end, NULL, NULL));
  for (; !gtk_text_iter_equal(&iter, &end); gtk_text_iter_forward_char(&iter)) {
    GSList *tags = gtk_text_iter_get_tags(&iter);
    char *color = NULL;
    for (GSList *each = tags; each; each = each->next) { /* the last one with a color wins */
      GdkRGBA *rgba = NULL;
      gboolean set;
      g_object_get(each->data, "foreground-set", &set, "foreground-rgba", &rgba, NULL);
      if (set && rgba) {
        g_free(color);
        color = gdk_rgba_to_string(rgba);
      }
      g_clear_pointer(&rgba, gdk_rgba_free);
    }
    g_string_append_printf(all, "%x %s\n", gtk_text_iter_get_char(&iter), color ? color : "-");
    g_free(color);
    g_slist_free(tags);
  }
  return g_string_free(all, FALSE);
}

static gboolean says_more(gconstpointer buffer)
{
  GtkTextIter start;

  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER((gpointer)buffer), &start);
  return gtk_text_iter_forward_search(&start, "one more line", 0, NULL, NULL, NULL);
}

/* Rendered again, a preview reuses its code's colors and its cells' widths: they are the same as the first
 * time, and none is kept once the code is another. */
static void test_preview_again(void)
{
#define AGAIN_CODE "```c\n/* ğüş */ int a = 1; /* ğ */\nreturn \"x\";\n```\n\n"
#define AGAIN_TABLE "| h | v |\n|---|---|\n| wwwwwwww | one |\n\nend of it\n\n"
  char *path = g_build_filename(app.project.root, "again.md", NULL);

  g_assert_true(g_file_set_contents(path, AGAIN_CODE AGAIN_CODE AGAIN_TABLE, -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextBuffer *buffer =
      gtk_text_view_get_buffer(GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page))));
  char *first = preview_foregrounds(buffer), *tabs = table_tabs(buffer, "wwwwwwww\tone", 0);
  char **lines = g_strsplit(first, "\n", -1);
  g_assert_cmpstr(strchr(lines[0], ' '), !=, strchr(lines[10], ' ')); /* a comment and "int" */
  g_strfreev(lines);

  g_assert_true(g_file_set_contents(path, AGAIN_CODE AGAIN_CODE AGAIN_TABLE "one more line\n", -1, NULL));
  run_until(says_more, buffer);
  g_assert_true(says_more(buffer));
  char *again = preview_foregrounds(buffer), *tabs_again = table_tabs(buffer, "wwwwwwww\tone", 0);
  g_assert_cmpstr(again, ==, first);
  g_assert_cmpstr(tabs_again, ==, tabs);
  g_free(again);
  g_free(tabs_again);

  preview_restyle(tab); /* nothing kept: the same colors from the start */
  again = preview_foregrounds(buffer);
  g_assert_cmpstr(again, ==, first);
  g_free(again);
  g_free(first);
  g_free(tabs);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* How many times needle is in the preview's text. */
static int count_text(GtkTextBuffer *buffer, const char *needle)
{
  GtkTextIter iter, end;
  int n = 0;

  gtk_text_buffer_get_start_iter(buffer, &iter);
  while (gtk_text_iter_forward_search(&iter, needle, 0, NULL, &end, NULL)) {
    n++;
    iter = end;
  }
  return n;
}

static gboolean all_tables_laid_out(gconstpointer buffer)
{
  return count_text((GtkTextBuffer *)buffer, "Key\tWhat\n") == 300 &&
         count_text((GtkTextBuffer *)buffer, "Ctrl+5\u2009\tdoes") == 300;
}

static gboolean picture_shown(gconstpointer view)
{
  return find_widget(GTK_WIDGET(view), GTK_TYPE_PICTURE, NULL, NULL) != NULL;
}

/* Whether the text at iter has a color of a code block's highlighting. */
static gboolean colored(const GtkTextIter *iter)
{
  GSList *tags = gtk_text_iter_get_tags(iter);
  gboolean found = FALSE;

  for (GSList *each = tags; each; each = each->next) {
    gboolean set;
    char *name;
    g_object_get(each->data, "foreground-set", &set, "name", &name, NULL);
    found |= set && !name; /* the copies of the style scheme's colors have no names */
    g_free(name);
  }
  g_slist_free(tags);
  return found;
}

/* The first picture's paintable in a preview, or NULL. */
static GdkPaintable *first_picture(GtkTextBuffer *buffer)
{
  GtkTextIter iter;

  for (gtk_text_buffer_get_start_iter(buffer, &iter); !gtk_text_iter_is_end(&iter); gtk_text_iter_forward_char(&iter)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    guint n = 0;
    GtkWidget **widgets = anchor ? gtk_text_child_anchor_get_widgets(anchor, &n) : NULL;
    GdkPaintable *paintable =
        n && GTK_IS_PICTURE(widgets[0]) ? gtk_picture_get_paintable(GTK_PICTURE(widgets[0])) : NULL;
    g_free(widgets);
    if (paintable)
      return paintable;
  }
  return NULL;
}

static gboolean picture_there(gconstpointer buffer)
{
  return first_picture((GtkTextBuffer *)buffer) != NULL;
}

/* An SVG's <text> is drawn (a badge's label): black letters on a white box. */
static void test_preview_svg_text(void)
{
  char *svg = g_build_filename(app.project.root, "label.svg", NULL);
  char *path = g_build_filename(app.project.root, "svg.md", NULL);

  g_assert_true(g_file_set_contents(svg,
                                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"30\">"
                                    "<rect width=\"80\" height=\"30\" fill=\"#fff\"/>"
                                    "<text x=\"6\" y=\"22\" font-size=\"20\" fill=\"#000\">SVG</text></svg>",
                                    -1, NULL));
  g_assert_true(g_file_set_contents(path, "![label](label.svg)\n", -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(picture_there, buffer); /* decoded in a thread */
  GdkPaintable *paintable = first_picture(buffer);
  g_assert_nonnull(paintable);

  GtkSnapshot *snapshot = gtk_snapshot_new();
  gdk_paintable_snapshot(paintable, snapshot, 80, 30);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 80, 30);
  cairo_t *cr = cairo_create(surface);
  gsk_render_node_draw(node, cr);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  int dark = 0, stride = cairo_image_surface_get_stride(surface);
  const guchar *data = cairo_image_surface_get_data(surface);
  for (int y = 0; y < 30; y++)
    for (int x = 0; x < 80; x++) {
      const guchar *px = data + y * stride + 4 * x; /* B, G, R, A */
      dark += px[3] > 200 && px[0] < 80 && px[1] < 80 && px[2] < 80;
    }
  g_assert_cmpint(dark, >, 30); /* the letters: without them the box is all white */
  cairo_surface_destroy(surface);
  gsk_render_node_unref(node);

  remove_tab(tab);
  g_unlink(path);
  g_unlink(svg);
  g_free(path);
  g_free(svg);
}

/* "Second" laid out below the line of "First": the text view lays its lines out a bit at a time when
 * idle, and gives a line not laid out yet a place that is a guess (under ASan, 100 ms after the preview
 * was rendered, 14 px below "First", which is 19 px high). */
static gboolean second_below_first(gconstpointer data)
{
  GtkTextView *view = (GtkTextView *)data;
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GdkRectangle first, second;
  GtkTextIter iter = preview_find(buffer, "First");

  gtk_text_view_get_iter_location(view, &iter, &first);
  iter = preview_find(buffer, "Second");
  gtk_text_view_get_iter_location(view, &iter, &second);
  return second.y >= first.y + first.height;
}

/* A list item's text lines up: its first line after the marker (a tab), its wrapped lines and its next
 * paragraphs all start at the same x, and a loose list's paragraphs are apart. */
static void test_preview_lists(void)
{
  char *path = g_build_filename(app.project.root, "lists.md", NULL);

  g_assert_true(
      g_file_set_contents(path,
                          "- First item.\n\n  Second paragraph.\n\n- Next item.\n\n"
                          "10. Ten\n11. Eleven\n\n"
                          "- Item:\n\n  <details>\n  <summary>Toggle</summary>\n\n  Hidden.\n\n  </details>\n",
                          -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GdkRectangle first, second, next, ten, eleven;
  run_until(second_below_first, view);
  GtkTextIter iter = preview_find(buffer, "First");

  gtk_text_view_get_iter_location(view, &iter, &first);
  iter = preview_find(buffer, "Second");
  gtk_text_view_get_iter_location(view, &iter, &second);
  iter = preview_find(buffer, "Next");
  gtk_text_view_get_iter_location(view, &iter, &next);
  g_assert_cmpint(second.x, ==, first.x);
  g_assert_cmpint(next.x, ==, first.x);
  g_assert_cmpint(second.y - first.y, >, first.height + 10); /* a gap between the item's paragraphs */
  iter = preview_find(buffer, "Ten");
  gtk_text_view_get_iter_location(view, &iter, &ten);
  iter = preview_find(buffer, "Eleven");
  gtk_text_view_get_iter_location(view, &iter, &eleven);
  g_assert_cmpint(ten.x, ==, eleven.x);
  GdkRectangle arrow;
  iter = preview_find(buffer, "▶  Toggle"); /* a <details> in an item: under the item's text */
  gtk_text_view_get_iter_location(view, &iter, &arrow);
  g_assert_cmpint(arrow.x, ==, first.x);

  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* Inline HTML left open ends with its Markdown block: a stray <b>, <i>, <a> or <h1> written in a raw HTML
 * block (one started by a custom tag) does not style the rest of the document, while a <div align>
 * around Markdown blocks still centers them. */
static void test_preview_html_scope(void)
{
  char *path = g_build_filename(app.project.root, "scope.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "<my-instructions>\n"
                                    "Use <b>bold, <i>italic, <a href=\"https://example.com\">links and <h1>titles\n"
                                    "</my-instructions>\n\n"
                                    "After the block.\n\n"
                                    "<other-block>\n"
                                    "A <b>stray tag, then <p> and <li> left open too\n"
                                    "</other-block>\n\n"
                                    "After the second block.\n\n"
                                    "<div align=\"center\">\n\n"
                                    "Centered text.\n\n"
                                    "</div>\n\n"
                                    "Plain again.\n",
                                    -1, NULL));
  open_preview_rendered(path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);

  GtkTextIter iter = preview_find(buffer, "titles");
  g_assert_true(has_tag(&iter, "bold"));
  g_assert_true(has_tag(&iter, "h1"));
  iter = preview_find(buffer, "After");
  static const char *const leaked[] = { "bold", "italic", "link", "h1" };
  for (gsize i = 0; i < G_N_ELEMENTS(leaked); i++)
    g_assert_false(has_tag(&iter, leaked[i]));
  iter = preview_find(buffer, "After the second block"); /* the <b> ends even under the <p> and <li> */
  g_assert_false(has_tag(&iter, "bold"));
  iter = preview_find(buffer, "Centered");
  g_assert_true(has_tag(&iter, "center"));
  iter = preview_find(buffer, "Plain again");
  g_assert_false(has_tag(&iter, "center"));

  remove_tab(tab);
  g_unlink(path);
  g_free(path);
}

/* One paragraph holding thousands of inline code spans (a long line of JSON, say) draws quickly: every
 * position asked of that paragraph's layout costs its whole length, so its code gets the text's own
 * background instead of the rounded box drawn below it, which short paragraphs keep. */
static void test_preview_long_paragraph(void)
{
  char *path = g_build_filename(app.project.root, "long.md", NULL);
  GString *text = g_string_new("# Long\n\nA short `pill` here.\n\n");

  for (int i = 0; i < 4000; i++)
    g_string_append_printf(text, "word `code_%d` and ", i);
  g_string_append(text, "the end.\n");
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  gint64 opened = g_get_monotonic_time();
  open_preview_rendered(path);
  g_test_message("rendered in %.1f s", (g_get_monotonic_time() - opened) / 1e6);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkTextIter iter = preview_find(buffer, "pill");
  g_assert_false(has_tag(&iter, "code-flat")); /* a short paragraph's code: a rounded box below the text */
  iter = preview_find(buffer, "code_2000");
  g_assert_true(has_tag(&iter, "code-flat")); /* the long one's: the text's own background */
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
  gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment) / 2);
  run_for(300);

  /* The view's own drawing, as a frame would ask for it. */
  g_assert_cmpint(gtk_widget_get_height(GTK_WIDGET(view)), >, 0);
  GtkSnapshot *snapshot = gtk_snapshot_new();
  gint64 start = cpu_time();
  GTK_WIDGET_GET_CLASS(view)->snapshot(GTK_WIDGET(view), snapshot);
  gint64 took = cpu_time() - start;
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  g_assert_nonnull(node);
  g_assert_cmpint(took, <, time_scale() * 2 * G_USEC_PER_SEC); /* drawing each letter's place took seconds */

  gsk_render_node_unref(node);
  remove_tab(tab);
  g_unlink(path);
  g_free(path);
  g_string_free(text, TRUE);
}

/* A big file opens without the window stopping: its hundreds of tables are text in the buffer, a local
 * image is decoded in a thread (its alt text shows meanwhile), and code blocks of several languages are
 * still colored. */
static void test_preview_big(void)
{
  static const guchar pixel[] = {
    /* a 1×1 PNG */
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00,
    0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x00, 0x05, 0x00, 0x01, 0xff,
    0x89, 0x99, 0x3d, 0x1d, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
  };
  char *png = g_build_filename(app.project.root, "shot.png", NULL);
  char *path = g_build_filename(app.project.root, "big.md", NULL);
  GString *text = g_string_new("![a shot](shot.png)\n\n");

  g_assert_true(g_file_set_contents(png, (const char *)pixel, sizeof pixel, NULL));
  for (int i = 0; i < 300; i++) {
    g_string_append_printf(text, "## Part %d\n\nSome `code` here.\n\n| Key | What |\n|---|---|\n", i);
    for (int row = 0; row < 6; row++)
      g_string_append_printf(text, "| `Ctrl+%d` | does thing %d with some longer words |\n", row, row);
    g_string_append(text, i % 2 ? "\n```python\nwhile True:\n    pass\n```\n\n" : "\n```c\nreturn 0;\n```\n\n");
  }
  g_assert_true(g_file_set_contents(path, text->str, -1, NULL));
  open_preview(&app, path);
  Tab *tab = current_tab(&app);
  g_assert_true(tab->kind == TAB_PREVIEW);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(tab->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  g_assert_false(picture_shown(view)); /* being decoded */
  run_until(picture_shown, view);
  g_assert_true(picture_shown(view));

  /* the tables are text: all of them there, each row a line of its cells at tab stops */
  gtk_widget_set_size_request(tab->page, 900, -1); /* the tests before may leave the preview narrow */
  run_until(all_tables_laid_out, buffer);          /* laid out again for its new width */
  g_assert_cmpint(count_text(buffer, "Key\tWhat\n"), ==, 300);
  g_assert_cmpint(count_text(buffer, "Ctrl+5\u2009\tdoes"), ==, 300);

  GtkTextIter iter = preview_find(buffer, "return 0;");
  g_assert_true(colored(&iter));
  iter = preview_find(buffer, "while True:");
  g_assert_true(colored(&iter));

  gtk_widget_set_size_request(tab->page, -1, -1);
  remove_tab(tab);
  g_unlink(path);
  g_unlink(png);
  g_string_free(text, TRUE);
  g_free(path);
  g_free(png);
}

/* The view has its size, and room for its last line. */
static gboolean last_line_in_view(gconstpointer data)
{
  GtkTextView *view = GTK_TEXT_VIEW(data);
  GtkTextIter end;
  GdkRectangle at;

  gtk_text_buffer_get_end_iter(gtk_text_view_get_buffer(view), &end);
  gtk_text_view_get_iter_location(view, &end, &at);
  return gtk_widget_get_width(GTK_WIDGET(view)) > 0 && at.y > 0 &&
         at.y + at.height <= gtk_widget_get_height(GTK_WIDGET(view));
}

/* A preview's alerts: each title has its icon drawn in the alert's color, in the wide space it starts with.
 * Task lists: a box drawn over each unseen ☐ or ☑. */
static void test_preview_alert_icons(void)
{
  static const char *const titles[] = { "Note", "Tip", "Important", "Warning", "Caution", "open", "done" };
  char *path = g_build_filename(app.project.root, "alerts.md", NULL);

  g_assert_true(g_file_set_contents(path,
                                    "> [!NOTE]\n> one\n\n> [!TIP]\n> two\n\n> [!IMPORTANT]\n> three\n\n"
                                    "> [!WARNING]\n> four\n\n> [!CAUTION]\n> five\n\n- [ ] open\n- [x] done\n",
                                    -1, NULL));
  open_preview_rendered(path);
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(current_tab(&app)->page)));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  run_until(last_line_in_view, view); /* a slow runner has not given it a size yet */
  g_assert_true(last_line_in_view(view));

  /* what the view draws below its text, in the buffer's coordinates: the main window itself may not be drawn */
  int width = gtk_widget_get_width(GTK_WIDGET(view)), height = gtk_widget_get_height(GTK_WIDGET(view));
  GtkSnapshot *snapshot = gtk_snapshot_new();
  GTK_TEXT_VIEW_GET_CLASS(view)->snapshot_layer(view, GTK_TEXT_VIEW_LAYER_BELOW_TEXT, snapshot);
  GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
  g_assert_nonnull(node);
  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *cr = cairo_create(surface);
  gsk_render_node_draw(node, cr);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  gsk_render_node_unref(node);
  const guchar *data = cairo_image_surface_get_data(surface);
  int stride = cairo_image_surface_get_stride(surface);

  for (int i = 0; i < (int)G_N_ELEMENTS(titles); i++) {
    GtkTextIter iter = preview_find(buffer, titles[i]);
    GdkRectangle at;
    int colored = 0;

    gtk_text_iter_backward_chars(&iter, 2);
    g_assert_cmpuint(gtk_text_iter_get_char(&iter), ==, i < 5 ? 0x2003 : i == 5 ? 0x2610 : 0x2611);
    g_assert_true(i < 5 || has_tag(&iter, "unseen"));
    gtk_text_view_get_iter_location(view, &iter, &at);
    g_assert_cmpint(at.width, >, 0);
    int right = MIN(at.x + MAX(at.width, 16), width); /* a task's box is wider than its ☐ in some fonts */
    g_assert_cmpint(at.y + at.height, <=, height);
    const GdkRGBA *want = i < 5 ? preview_alert_color(i + 1) : palette_rgba(i == 5 ? PAL_FG_DIM : PAL_ACCENT);
    for (int y = at.y; y < at.y + at.height; y++)
      for (int x = at.x; x < right; x++) {
        const guchar *px = data + y * stride + 4 * x; /* B, G, R, times A */
        colored += px[3] > 100 && ABS(px[2] - want->red * px[3]) < 12 && ABS(px[1] - want->green * px[3]) < 12 &&
                   ABS(px[0] - want->blue * px[3]) < 12;
      }
    g_test_message("%s: %d pixels in its color, %d wide", titles[i], colored, at.width);
    g_assert_cmpint(colored, >, 15);
  }
  cairo_surface_destroy(surface);
  close_everything();
  g_unlink(path);
  g_free(path);
}

static void add_tests(void)
{
  g_test_add_func("/window/preview-alert-icons", test_preview_alert_icons);
  g_test_add_func("/window/preview-web-images", test_preview_web_images);
  g_test_add_func("/window/preview-look", test_preview_look);
  g_test_add_func("/window/preview-math", test_preview_math);
  g_test_add_func("/window/preview-github", test_preview_github);
  g_test_add_func("/window/preview-table-lines", test_preview_table_lines);
  g_test_add_func("/window/preview-table-widths", test_preview_table_widths);
  g_test_add_func("/window/preview-again", test_preview_again);
  g_test_add_func("/window/preview-big", test_preview_big);
  g_test_add_func("/window/preview-long-paragraph", test_preview_long_paragraph);
  g_test_add_func("/window/preview-html-scope", test_preview_html_scope);
  g_test_add_func("/window/preview-lists", test_preview_lists);
  g_test_add_func("/window/preview-svg-text", test_preview_svg_text);
  g_test_add_func("/window/preview-close-key", test_preview_close_key);
  g_test_add_func("/window/preview-one-tab", test_preview_one_tab);
#ifdef HAVE_WEBKIT
  g_test_add_func("/window/preview-html", test_preview_html);
#endif
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
