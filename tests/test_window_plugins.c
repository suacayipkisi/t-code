#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: plugins: their window and panel, the registry, the example plugins, their color themes and views
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

/* A plugin's "styles" folder: each style scheme in it is a color theme, its panels worked out from the
 * scheme's colors and its metadata, its editors using the scheme itself; it goes with the folder. */
static void test_plugin_themes(void)
{
  static const char scheme[] =
      "<?xml version=\"1.0\"?>\n"
      "<style-scheme id=\"test-oak\" name=\"Test Oak\" version=\"1.0\">\n"
      "  <metadata><property name=\"t-code-accent\">#ff8800</property>\n"
      "    <property name=\"t-code-terminal\">#000001 #000002 #000003 #000004 #000005 #000006 #000007 #000008\n"
      "      #000009 #00000a #00000b #00000c #00000d #00000e #00000f #000010</property>\n"
      "    <property name=\"t-code-link\">#123456</property></metadata>\n"
      "  <style name=\"text\" foreground=\"#e0d0c0\" background=\"#302010\"/>\n"
      "  <style name=\"selection\" background=\"#605040\"/>\n"
      "  <style name=\"def:comment\" foreground=\"#889988\"/>\n"
      "  <style name=\"def:keyword\" foreground=\"#cc6633\"/>\n"
      "</style-scheme>\n";
  char *saved = g_strdup(app.settings.color_theme), *dir = g_dir_make_tmp("tcode-styles-XXXXXX", NULL);
  char *file = g_build_filename(dir, "oak.xml", NULL);
  const char *dirs[] = { dir, NULL };
  int built_in = palette_count();

  g_assert_true(g_file_set_contents(file, scheme, -1, NULL));
  g_assert_false(palette_set_styles(dirs, saved)); /* nothing shown changes */
  g_assert_cmpint(palette_count(), ==, built_in + 1);
  g_assert_cmpstr(palette_nth_id(built_in), ==, "test-oak");
  g_assert_cmpstr(palette_nth_name(built_in), ==, "Test Oak");

  color_theme_apply(&app, "test-oak");
  g_assert_cmpstr(palette_id(), ==, "test-oak");
  g_assert_false(palette_light());
  g_assert_cmpstr(palette_hex(PAL_PANEL), ==, "#302010");
  g_assert_cmpstr(palette_hex(PAL_FG), ==, "#e0d0c0");
  g_assert_cmpstr(palette_hex(PAL_ACCENT), ==, "#ff8800");           /* t-code-accent */
  g_assert_cmpstr(palette_hex(PAL_LINK), ==, "#123456");             /* t-code-<color> */
  g_assert_cmpstr(palette_hex(PAL_EDITOR_SELECTION), ==, "#605040"); /* the scheme's selection */
  g_assert_cmpstr(palette_hex(PAL_COMMENT), ==, "#889988");
  g_assert_cmpstr(palette_hex(PAL_CONTROL), ==, "#cc6633"); /* def:statement falls back to def:keyword */
  g_assert_cmpstr(palette_hex(PAL_STRING), ==, "#e0d0c0");  /* not set: the text's */
  g_assert_cmpfloat_with_epsilon(palette_terminal()[15].blue, 16 / 255.0, 0.001);
  g_assert_cmpstr(gtk_source_style_scheme_get_id(palette_scheme(&app)), ==, "test-oak");

  g_assert_true(palette_set_styles(dirs, saved)); /* a plugin's theme is shown: maybe changed */
  g_assert_cmpstr(palette_id(), ==, "test-oak");
  g_assert_true(palette_set_styles(NULL, saved)); /* the plugin went */
  g_assert_cmpint(palette_count(), ==, built_in);
  g_assert_cmpstr(palette_id(), ==, "dark-classic");
  color_theme_apply(&app, saved);

  g_unlink(file);
  g_rmdir(dir);
  g_free(file);
  g_free(dir);
  g_free(saved);
}

#ifdef HAVE_WEBKIT
/* The web view in a plugin view's page, or NULL. */
static WebKitWebView *page_web(GtkWidget *page)
{
  GtkWidget *web = find_widget(page, WEBKIT_TYPE_WEB_VIEW, NULL, NULL);
  return web ? WEBKIT_WEB_VIEW(web) : NULL;
}

static const char *web_want;
static gboolean page_titled(gconstpointer page)
{
  WebKitWebView *web = page_web((GtkWidget *)page);
  return web && g_strcmp0(webkit_web_view_get_title(web), web_want) == 0;
}

static void wait_title(GtkWidget *page, const char *title)
{
  web_want = title;
  run_until(page_titled, page);
  g_assert_true(page_titled(page));
}

/* A local HTTP server that counts the connections it gets (each answered with an empty page). */
static int web_hits;
static gboolean on_web_hit(GSocketService *service G_GNUC_UNUSED, GSocketConnection *conn,
                           GObject *source G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  const char *reply = "HTTP/1.0 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  web_hits++;
  g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), reply, strlen(reply), NULL, NULL, NULL);
  g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
  return TRUE;
}

static gboolean web_hit(gconstpointer data G_GNUC_UNUSED)
{
  return web_hits > 0;
}

/* Web views (tapi_1_3): HTML as text or from a file, replaced with view-set, never added to; a "view:" link
 * goes to the plugin; the HTML previews' zoom reaches them (Ctrl+= in their tab sets it); a text page's base folder; "features"; a plugin
 * without "network" reaches no web address; at most four are open. */
static void test_socket_tapi_web_views(void)
{
  char *dir = g_build_filename(app.project.root, "tapi-web", NULL);
  char *manifest = g_build_filename(dir, "webby", "plugin.json", NULL);
  char *run = g_build_filename(dir, "webby", "run.sh", NULL);
  char *page = put(app.project.root, "report.html", "<title>From a file</title><p>covered", 0644);
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  GSocketService *server = g_socket_service_new();
  guint16 port = listen_loopback(G_SOCKET_LISTENER(server), NULL);
  char *request, *message;

  g_setenv("WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS", "1", TRUE); /* as test_preview_html */
  g_signal_connect(server, "incoming", G_CALLBACK(on_web_hit), NULL);
  tapi_expect(&events, "subscribe", "ok");

  /* the socket's own connection may use the network: the page's picture reaches the server */
  request = g_strdup_printf("view-open {\"id\":\"cov\",\"title\":\"Coverage\",\"where\":\"editor\",\"web\":true,"
                            "\"text\":\"<title>One</title><img src='http://127.0.0.1:%u/a.png'>"
                            "<a id='l' href='view:open/7'>open</a>\"}",
                            port);
  tapi_expect(&c, request, "ok");
  g_free(request);
  Tab *tab = find_tab(&app, TAB_VIEW, "view:socket/cov");
  g_assert_nonnull(tab);
  g_assert_cmpstr(gtk_label_get_text(tab->label), ==, "Coverage");
  wait_title(tab->page, "One");
  run_until(web_hit, NULL);
  g_assert_cmpint(web_hits, >, 0);

  webkit_web_view_evaluate_javascript(page_web(tab->page), "document.getElementById('l').click()", -1, NULL, NULL, NULL,
                                      NULL, NULL);
  message = next_event(events.input, "view_link");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_link\",\"plugin\":\"socket\",\"id\":\"cov\",\"link\":\"open/7\"}");
  g_free(message);

  tapi_expect(&c, "view-set cov <title>Two</title>", "ok");
  wait_title(tab->page, "Two");
  message = tapi(&c, "view-append cov more");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  request = g_strdup_printf("view-open {\"id\":\"cov\",\"web\":true,\"file\":\"%s\"}", page);
  tapi_expect(&c, request, "ok"); /* an open web view loads the file */
  g_free(request);
  wait_title(tab->page, "From a file");

  /* the HTML previews' zoom reaches open web views */
  double scale = app.settings.html_preview_scale;
  set_html_preview_zoom_scale(&app, 1.5);
  g_assert_cmpfloat_with_epsilon(webkit_web_view_get_zoom_level(page_web(tab->page)), 1.5, 0.001);
  set_html_preview_zoom_scale(&app, scale);
  g_assert_cmpfloat_with_epsilon(webkit_web_view_get_zoom_level(page_web(tab->page)), scale, 0.001);
  double font = app.settings.font_scale;
  g_assert_true(current_tab(&app) == tab);
  run_command(&app, "Zoom In"); /* in the web view's tab: the HTML size, not the text's */
  g_assert_cmpfloat(app.settings.html_preview_scale, >, scale);
  g_assert_cmpfloat_with_epsilon(app.settings.font_scale, font, 0.001);
  set_html_preview_zoom_scale(&app, scale);

  /* a text page with a base folder reads its script from there; view-set keeps the folder */
  tapi_expect(&c, "features", "ok web-views");
  char *script = put(app.project.root, "based.js", "document.title = 'Based';\n", 0644);
  request = g_strdup_printf("view-open {\"id\":\"cov\",\"web\":true,\"base\":\"%s\","
                            "\"text\":\"<title>Unbased</title><script src='based.js'></script>\"}",
                            app.project.root);
  tapi_expect(&c, request, "ok");
  g_free(request);
  wait_title(tab->page, "Based");
  tapi_expect(&c, "view-set cov <title>Plain</title>", "ok");
  wait_title(tab->page, "Plain");
  tapi_expect(&c, "view-set cov <title>Again</title><script src='based.js'></script>", "ok");
  wait_title(tab->page, "Based");
  message = tapi(&c, "view-open {\"id\":\"cov\",\"web\":true,\"base\":\"/no/such/folder\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"plainbase\",\"base\":\"/tmp\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);

  message = tapi(&c, "view-open {\"id\":\"both\",\"web\":true,\"markdown\":true}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"nofile\",\"web\":true,\"file\":\"/no/such/page.html\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"plain\",\"file\":\"/tmp\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);

  /* a plugin without "network": its page loads, its picture never reaches the server */
  g_mkdir_with_parents(g_path_get_dirname(manifest), 0755);
  g_assert_true(g_file_set_contents(manifest,
                                    "{\"api\":\"tapi_1_3\",\"name\":\"Webby\",\"executable\":\"run.sh\","
                                    "\"commands\":[{\"id\":\"go\",\"name\":\"Go\"}]}",
                                    -1, NULL));
  g_assert_true(g_file_set_contents(run, "#!/bin/sh\n", -1, NULL));
  g_chmod(run, 0755);
  plugins_scan_dir(&app, dir);
  Plugin *webby = plugin_find(&app, "webby");
  g_assert_nonnull(webby);
  char *hello = g_strdup_printf("hello tapi_1 %s", webby->token);
  TapiConn plugin = tapi_connect(hello);
  g_free(hello);
  web_hits = 0;
  request = g_strdup_printf("view-open {\"id\":\"closed\",\"where\":\"editor\",\"web\":true,"
                            "\"text\":\"<img src='http://127.0.0.1:%u/b.png' onerror=\\\"document.title='Closed'\\\">"
                            "\"}",
                            port);
  tapi_expect(&plugin, request, "ok");
  g_free(request);
  Tab *closed = find_tab(&app, TAB_VIEW, "view:webby/closed");
  g_assert_nonnull(closed);
  wait_title(closed->page, "Closed"); /* the picture failed */
  run_for(300);
  g_assert_cmpint(web_hits, ==, 0);

  /* at most four web views over all plugins */
  tapi_expect(&c, "view-open {\"id\":\"w3\",\"where\":\"right\",\"web\":true,\"show\":false}", "ok");
  tapi_expect(&c, "view-open {\"id\":\"w4\",\"where\":\"right\",\"web\":true,\"show\":false}", "ok");
  message = tapi(&c, "view-open {\"id\":\"w5\",\"where\":\"right\",\"web\":true}");
  g_assert_true(g_str_has_prefix(message, "error too-many "));
  g_free(message);
  tapi_expect(&c, "view-close w4", "ok");
  run_for(50);
  tapi_expect(&c, "view-open {\"id\":\"w5\",\"where\":\"right\",\"web\":true,\"show\":false}", "ok");

  tapi_expect(&c, "view-close w3", "ok");
  tapi_expect(&c, "view-close w5", "ok");
  tapi_expect(&c, "view-close cov", "ok");
  tapi_expect(&plugin, "view-close closed", "ok");
  tapi_close(&plugin);
  tapi_close(&c);
  tapi_close(&events);
  g_socket_service_stop(server);
  g_socket_listener_close(G_SOCKET_LISTENER(server));
  g_object_unref(server);
  close_everything();
  g_unlink(run);
  g_unlink(manifest);
  g_unlink(page);
  g_unlink(script);
  g_free(script);
  g_free(page);
  g_free(run);
  g_free(manifest);
  g_free(dir);
}
#endif

/* The text of a plugin view's text view. */
static char *view_text(GtkWidget *view)
{
  GtkTextView *text = GTK_TEXT_VIEW(find_widget(view, GTK_TYPE_TEXT_VIEW, NULL, NULL));
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(text);
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static void assert_view_text(GtkWidget *view, const char *want)
{
  char *text = view_text(view);

  g_assert_cmpstr(text, ==, want);
  g_free(text);
}

/* A plugin's views: a panel in a dock (its text set and added to, a line activated) and a tab in an
 * editor group (closed by the user: view_closed). */
static void test_socket_tapi_views(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/results";
  GtkWidget *panel;
  char *message;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c, "view-open {\"id\":\"results\",\"title\":\"Results\",\"where\":\"right\",\"text\":\"one\\ntwo\"}",
              "ok");
  run_for(50);
  g_assert_cmpint(panel_side(&app, name), ==, 2);
  g_assert_true(panel_shown(&app, name));
  panel = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  g_assert_cmpstr(gtk_stack_page_get_title(gtk_stack_get_page(panel_stack(&app, name), panel)), ==, "Results");
  assert_view_text(panel, "one\ntwo");
  tapi_expect(&c, "view-append results three", "ok");
  assert_view_text(panel, "one\ntwo\nthree");
  tapi_expect(&c, "view-set results fresh", "ok");
  assert_view_text(panel, "fresh");

  /* Enter on a line: the plugin hears which */
  GtkWidget *text = find_widget(panel, GTK_TYPE_TEXT_VIEW, NULL, NULL);
  GListModel *controllers = gtk_widget_observe_controllers(text);
  gboolean handled = FALSE;
  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller) && !handled)
      g_signal_emit_by_name(controller, "key-pressed", GDK_KEY_Return, 0, 0, &handled);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_true(handled);
  message = next_event(events.input, "view_activated");
  g_assert_cmpstr(message, ==,
                  "{\"event\":\"view_activated\",\"plugin\":\"socket\",\"id\":\"results\",\"line\":1,"
                  "\"text\":\"fresh\"}");
  g_free(message);

  /* a tab in the active editor group; the user closes it */
  tapi_expect(&c, "view-open {\"id\":\"log\",\"title\":\"Build Log\",\"where\":\"editor\",\"text\":\"started\"}", "ok");
  Tab *tab = find_tab(&app, TAB_VIEW, "view:socket/log");
  g_assert_nonnull(tab);
  g_assert_cmpstr(gtk_label_get_text(tab->label), ==, "Build Log");
  assert_view_text(tab->page, "started");
  remove_tab(tab);
  message = next_event(events.input, "view_closed");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_closed\",\"plugin\":\"socket\",\"id\":\"log\"}");
  g_free(message);

  message = tapi(&c, "view-set log again");
  g_assert_true(g_str_has_prefix(message, "error no-view "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"a/b\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);
  message = tapi(&c, "view-open {\"id\":\"x\",\"where\":\"top\"}");
  g_assert_true(g_str_has_prefix(message, "error bad-argument "));
  g_free(message);

  tapi_expect(&c, "view-close results", "ok");
  run_for(50);
  g_assert_cmpint(panel_side(&app, name), ==, -1);
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
}

/* Whether the first text view under data (a view's page) shows the text the test waits for. */
static const char *chat_want;

static gboolean chat_shows(gconstpointer data)
{
  char *text = view_text((GtkWidget *)data);
  gboolean found = text && strstr(text, chat_want);

  g_free(text);
  return found;
}

/* Presses Enter in a text view: its key controllers hear it. */
static gboolean press_enter(GtkWidget *text)
{
  GListModel *controllers = gtk_widget_observe_controllers(text);
  gboolean handled = FALSE;

  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller) && !handled)
      g_signal_emit_by_name(controller, "key-pressed", GDK_KEY_Return, 0, 0, &handled);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  return handled;
}

static gboolean focused(gconstpointer widget)
{
  return gtk_widget_has_focus((GtkWidget *)widget);
}

/* A chat view: Markdown text that grows as it is streamed (view-extend), an input whose Enter sends
 * view_input with the mode picked, a prompt whose choice sends view_choice, and the busy line's Stop;
 * a view opened with "show": false adds its tab without switching to it. */
static void test_socket_tapi_view_chat(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/chat";
  GtkWidget *page, *input, *button;
  char *message;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c,
              "view-open {\"id\":\"chat\",\"title\":\"Chat\",\"where\":\"right\",\"markdown\":true,"
              "\"input\":\"Ask…\",\"modes\":[\"Edit\",\"Ask\",\"Read\"],\"mode\":\"Ask\"}",
              "ok");
  run_for(50);
  g_assert_cmpint(panel_side(&app, name), ==, 2);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  input = find_widget(find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input"), GTK_TYPE_TEXT_VIEW, NULL, NULL);
  g_assert_nonnull(input);
  assert_soon(focused, input);

  /* streamed Markdown: **bold** shows without its stars */
  tapi_expect(&c, "view-set chat # Hello", "ok");
  tapi_expect(&c, "view-append chat Some **bo", "ok");
  tapi_expect(&c, "view-extend chat ld** text", "ok");
  chat_want = "Some bold text";
  run_until(chat_shows, page);

  /* Enter sends the input with the mode */
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "why?", -1);
  g_assert_true(press_enter(input));
  message = next_event(events.input, "view_input");
  g_assert_cmpstr(
      message, ==,
      "{\"event\":\"view_input\",\"plugin\":\"socket\",\"id\":\"chat\",\"text\":\"why?\",\"mode\":\"Ask\"}");
  g_free(message);
  g_assert_cmpint(gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input))), ==, 0);
  tapi_expect(&c, "view-input chat @src/main.c ", "ok");
  g_assert_cmpint(gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input))), ==,
                  12); /* a space after it */

  /* a prompt: its first choice sends view_choice and the prompt goes */
  tapi_expect(&c,
              "view-prompt {\"id\":\"chat\",\"prompt\":\"p1\",\"text\":\"Run ls?\",\"choices\":[\"Allow\",\"Deny\"]}",
              "ok");
  button = find_widget(page, GTK_TYPE_BUTTON, NULL, "suggested-action");
  g_assert_nonnull(button);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(button)), ==, "Allow");
  g_signal_emit_by_name(button, "clicked");
  message = next_event(events.input, "view_choice");
  g_assert_cmpstr(
      message, ==,
      "{\"event\":\"view_choice\",\"plugin\":\"socket\",\"id\":\"chat\",\"prompt\":\"p1\",\"choice\":\"Allow\"}");
  g_free(message);
  g_assert_null(find_widget(page, GTK_TYPE_BUTTON, NULL, "suggested-action"));
  tapi_expect(&c, "view-prompt {\"id\":\"chat\",\"prompt\":\"p2\",\"text\":\"Edit?\",\"choices\":[\"Yes\"]}", "ok");
  tapi_expect(&c, "view-prompt {\"id\":\"chat\",\"prompt\":\"p2\",\"choices\":[]}", "ok"); /* taken back */
  g_assert_null(find_widget(page, GTK_TYPE_BUTTON, NULL, "suggested-action"));

  /* busy: Stop sends view_stop */
  tapi_expect(&c, "view-busy chat Working…", "ok");
  button = find_widget(page, GTK_TYPE_BUTTON, "Stop", NULL);
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(button)));
  g_signal_emit_by_name(button, "clicked");
  message = next_event(events.input, "view_stop");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_stop\",\"plugin\":\"socket\",\"id\":\"chat\"}");
  g_free(message);
  tapi_expect(&c, "view-busy chat", "ok");
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(button)));

  /* "show": false: its tab only, the chat still the page shown and the input keeping the keyboard */
  tapi_expect(&c, "view-open {\"id\":\"quiet\",\"title\":\"Quiet\",\"where\":\"right\",\"show\":false}", "ok");
  run_for(50);
  g_assert_true(panel_stack(&app, "view:socket/quiet") == panel_stack(&app, name));
  g_assert_cmpstr(gtk_stack_get_visible_child_name(panel_stack(&app, name)), ==, name);
  g_assert_true(gtk_widget_has_focus(input));
  tapi_expect(&c, "view-close quiet", "ok");

  /* a view without an input takes none of these */
  tapi_expect(&c, "view-open {\"id\":\"plain\",\"where\":\"right\"}", "ok");
  tapi_expect(&c, "view-busy plain x", "error no-view no view \"plain\" of this plugin's with an input is open");
  tapi_expect(&c, "view-close plain", "ok");
  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
}

/* Whether the chat's text view (data) can scroll and shows its end. */
static gboolean chat_at_end(gconstpointer data)
{
  GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(data));
  double bottom = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);

  return bottom > 100 && gtk_adjustment_get_value(adjustment) >= bottom - 8;
}

/* The user scrolls a Markdown view to value: a scroll its view's own scroll controller sees, then the move. */
static void user_scrolls(GtkWidget *text, GtkAdjustment *adjustment, double value)
{
  GListModel *controllers = gtk_widget_observe_controllers(gtk_widget_get_parent(text)); /* its scrolled window */
  GtkEventController *wheel = NULL;
  gboolean handled;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !wheel; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_SCROLL(controller) &&
        gtk_event_controller_get_propagation_phase(GTK_EVENT_CONTROLLER(controller)) == GTK_PHASE_CAPTURE)
      wheel = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(wheel);
  g_signal_emit_by_name(wheel, "scroll", 0.0, -1.0, &handled);
  gtk_adjustment_set_value(adjustment, value);
}

/* A Markdown view scrolled up after its text stopped coming stays where the user put it, even as GTK measures
 * the lines above again (the adjustment changing); scrolled back to its end it follows new text again. */
static void test_socket_tapi_view_chat_scroll(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  GtkWidget *page, *text;
  GtkAdjustment *adjustment;

  tapi_expect(&c, "view-open {\"id\":\"chat\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask\"}", "ok");
  run_for(50);
  page = gtk_stack_get_child_by_name(panel_stack(&app, "view:socket/chat"), "view:socket/chat");
  text = find_widget(page, GTK_TYPE_TEXT_VIEW, NULL, "tcode-preview");
  g_assert_nonnull(text);
  tapi_expect(&c, "view-set chat # Answer", "ok");
  for (int i = 0; i < 80; i++) {
    char *request = g_strdup_printf("view-append chat - line %d", i);
    tapi_expect(&c, request, "ok");
    g_free(request);
  }
  run_until(chat_at_end, text);

  adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(text));
  user_scrolls(text, adjustment, 0); /* to the top */
  g_signal_emit_by_name(adjustment, "changed");
  run_for(100);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment), ==, 0);

  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment)); /* back at the end */
  tapi_expect(&c, "view-append chat - line 80", "ok");
  tapi_expect(&c, "view-append chat - line 81", "ok");
  chat_want = "line 81";
  run_until(chat_shows, page);
  run_until(chat_at_end, text);

  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  close_everything();
}

/* The first event controller of type on widget, or NULL. */
static GtkEventController *controller_of(GtkWidget *widget, GType type)
{
  GListModel *controllers = gtk_widget_observe_controllers(widget);
  GtkEventController *found = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !found; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (G_TYPE_CHECK_INSTANCE_TYPE(controller, type))
      found = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller); /* the widget keeps it */
  }
  g_object_unref(controllers);
  return found;
}

/* Where the first text in a text view is, in the view's coordinates (its middle). */
static void text_point(GtkTextView *view, const char *text, double *x, double *y)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
  GtkTextIter start, end, found;
  GdkRectangle rect;
  int wx, wy;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  g_assert_true(gtk_text_iter_forward_search(&start, text, 0, &found, NULL, NULL));
  gtk_text_view_get_iter_location(view, &found, &rect);
  gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, rect.x + rect.width / 2, rect.y + rect.height / 2,
                                        &wx, &wy);
  *x = wx;
  *y = wy;
}

/* Icon menus and attachments (tapi_1_3): items given as {"value","icon","detail"} show only the picked item's
 * icon, its name in the tooltip; "attach" adds the picture and file buttons, files dropped on the input go
 * with view_input as "attachments" (path and type), a chip's × takes one away, sending empties them. */
static void test_socket_tapi_view_attach(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/agent";
  char *picture = put(app.project.root, "shot.png", "\x89PNG\r\n\x1a\n", 0644);
  char *notes = put(app.project.root, "notes.txt", "notes\n", 0644);
  GtkWidget *page, *input, *frame;
  GtkDropDown *model, *modes;
  char *message, *expected;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c, "view-open {\"id\":\"agent\",\"where\":\"right\",\"input\":\"Ask…\",\"modes\":[{\"icon\":\"x\"}]}",
              "error bad-argument \"modes\" is a list of strings or of {\"value\":\"…\",\"icon\":\"…\"}");
  tapi_expect(&c,
              "view-open {\"id\":\"agent\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask…\",\"attach\":true,"
              "\"selects\":[{\"id\":\"model\",\"label\":\"Model\",\"icon\":\"tcode-model-symbolic\",\"items\":["
              "\"Default model\",{\"value\":\"Opus 5.5\",\"detail\":\"claude-opus-5-5\"}],\"value\":\"Opus 5.5\"}],"
              "\"modes\":[{\"value\":\"Ask\",\"icon\":\"tcode-mode-ask-symbolic\"},"
              "{\"value\":\"Edit\",\"icon\":\"tcode-mode-edit-symbolic\",\"detail\":\"changes files\"}]}",
              "ok");
  run_for(50);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  frame = find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input");
  input = find_widget(frame, GTK_TYPE_TEXT_VIEW, NULL, NULL);
  model = GTK_DROP_DOWN(find_widget(page, GTK_TYPE_DROP_DOWN, "Model: Opus 5.5", "tcode-view-icon-menu"));
  g_assert_nonnull(model);
  modes = GTK_DROP_DOWN(find_widget(page, GTK_TYPE_DROP_DOWN, "Mode: Ask", "tcode-view-icon-menu"));
  g_assert_nonnull(modes);
  gtk_drop_down_set_selected(modes, 1);
  g_assert_cmpstr(gtk_widget_get_tooltip_text(GTK_WIDGET(modes)), ==, "Mode: Edit");
  g_assert_nonnull(find_widget(frame, GTK_TYPE_BUTTON, "Attach Pictures (or paste one, or drop it here)", NULL));
  g_assert_nonnull(find_widget(frame, GTK_TYPE_BUTTON, "Attach Files (or drop them here)", NULL));

  /* two files dropped (one twice), one taken away again, one added back */
  GFile *files[] = { g_file_new_for_path(picture), g_file_new_for_path(notes) };
  GdkFileList *list = gdk_file_list_new_from_array(files, 2);
  GValue value = G_VALUE_INIT;
  gboolean dropped = FALSE;
  g_value_init(&value, GDK_TYPE_FILE_LIST);
  g_value_take_boxed(&value, list);
  GtkEventController *drop = controller_of(frame, GTK_TYPE_DROP_TARGET);
  g_assert_nonnull(drop);
  g_signal_emit_by_name(drop, "drop", &value, 1.0, 1.0, &dropped);
  g_signal_emit_by_name(drop, "drop", &value, 1.0, 1.0, &dropped);
  g_assert_true(dropped);
  g_value_unset(&value);
  g_object_unref(files[0]);
  g_object_unref(files[1]);
  GtkWidget *chips = find_widget(frame, GTK_TYPE_FLOW_BOX, NULL, "tcode-view-chips");
  g_assert_true(gtk_widget_get_visible(chips));
  g_assert_nonnull(find_widget(chips, G_TYPE_NONE, notes, "tcode-view-chip"));
  g_signal_emit_by_name(
      find_widget(find_widget(chips, G_TYPE_NONE, notes, "tcode-view-chip"), GTK_TYPE_BUTTON, "Remove", NULL),
      "clicked");
  g_assert_null(find_widget(chips, G_TYPE_NONE, notes, "tcode-view-chip"));

  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "what is this?", -1);
  g_assert_true(press_enter(input));
  message = next_event(events.input, "view_input");
  expected = g_strdup_printf("{\"event\":\"view_input\",\"plugin\":\"socket\",\"id\":\"agent\",\"text\":\"what is "
                             "this?\",\"mode\":\"Edit\",\"selects\":{\"model\":\"Opus 5.5\"},\"attachments\":[{"
                             "\"path\":\"%s\",\"type\":\"image/png\"}]}",
                             picture);
  g_assert_cmpstr(message, ==, expected);
  g_free(expected);
  g_free(message);
  g_assert_false(gtk_widget_get_visible(chips));
  g_assert_null(find_widget(chips, G_TYPE_NONE, picture, "tcode-view-chip"));

  tapi_expect(&c, "view-close agent", "ok");
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
  g_unlink(picture);
  g_unlink(notes);
  g_free(picture);
  g_free(notes);
}

/* A chat view's selects: their values go with view_input, a change sends view_select; a "view:" link
 * clicked sends view_link; a code block's Copy button puts its code on the clipboard. */
static void test_socket_tapi_view_selects(void)
{
  TapiConn c = tapi_connect("hello tapi_1"), events = tapi_connect("hello tapi_1");
  const char *name = "view:socket/chat";
  GtkWidget *page, *input, *button;
  GtkTextView *text;
  GtkDropDown *model;
  double x, y;
  char *message;

  tapi_expect(&events, "subscribe", "ok");
  tapi_expect(&c, "view-open {\"id\":\"chat\",\"where\":\"right\",\"input\":\"Ask…\",\"selects\":[{\"id\":\"x\"}]}",
              "error bad-argument \"selects\" is a list of {\"id\":\"…\",\"items\":[\"…\", …]}");
  tapi_expect(&c,
              "view-open {\"id\":\"chat\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask…\","
              "\"selects\":[{\"id\":\"model\",\"label\":\"Model\",\"items\":[\"Default\",\"opus\",\"sonnet\"],"
              "\"value\":\"sonnet\"},{\"id\":\"effort\",\"items\":[\"low\",\"high\"]}],"
              "\"modes\":[\"Ask\",\"Edit\"]}",
              "ok");
  run_for(50);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  input = find_widget(find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input"), GTK_TYPE_TEXT_VIEW, NULL, NULL);
  model = GTK_DROP_DOWN(find_widget(page, GTK_TYPE_DROP_DOWN, "Model", NULL));
  g_assert_nonnull(model);
  g_assert_cmpuint(gtk_drop_down_get_selected(model), ==, 2);

  /* the selects' values go with the input */
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "hi", -1);
  g_assert_true(press_enter(input));
  message = next_event(events.input, "view_input");
  g_assert_cmpstr(message, ==,
                  "{\"event\":\"view_input\",\"plugin\":\"socket\",\"id\":\"chat\",\"text\":\"hi\",\"mode\":\"Ask\","
                  "\"selects\":{\"model\":\"sonnet\",\"effort\":\"low\"}}");
  g_free(message);

  /* a change says so at once */
  gtk_drop_down_set_selected(model, 1);
  message = next_event(events.input, "view_select");
  g_assert_cmpstr(
      message, ==,
      "{\"event\":\"view_select\",\"plugin\":\"socket\",\"id\":\"chat\",\"select\":\"model\",\"value\":\"opus\"}");
  g_free(message);

  /* a view: link goes to the plugin */
  tapi_expect(&c,
              "view-open {\"id\":\"chat\",\"where\":\"right\","
              "\"text\":\"Answer. [Copy answer](view:copy/1)\\n\\n```\\nint x;\\nint y;\\n```\\n\\nEnd.\"}",
              "ok");
  chat_want = "Copy answer";
  run_until(chat_shows, page);
  run_for(100);
  text = GTK_TEXT_VIEW(find_widget(page, GTK_TYPE_TEXT_VIEW, NULL, "tcode-preview"));
  g_assert_nonnull(text);
  text_point(text, "Copy answer", &x, &y);
  g_signal_emit_by_name(controller_of(GTK_WIDGET(text), GTK_TYPE_GESTURE_CLICK), "released", 1, x, y);
  message = next_event(events.input, "view_link");
  g_assert_cmpstr(message, ==, "{\"event\":\"view_link\",\"plugin\":\"socket\",\"id\":\"chat\",\"link\":\"copy/1\"}");
  g_free(message);

  /* over a code block: its Copy button, which copies the code */
  text_point(text, "int x;", &x, &y);
  g_signal_emit_by_name(controller_of(GTK_WIDGET(text), GTK_TYPE_EVENT_CONTROLLER_MOTION), "motion", x, y);
  button = find_widget(GTK_WIDGET(text), GTK_TYPE_BUTTON, "Copy", "tcode-copy-code");
  g_assert_nonnull(button);
  g_assert_true(gtk_widget_get_visible(button));
  g_signal_emit_by_name(button, "clicked");
  {
    GdkContentProvider *content = gdk_clipboard_get_content(gtk_widget_get_clipboard(button));
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_assert_true(gdk_content_provider_get_value(content, &value, NULL));
    g_assert_cmpstr(g_value_get_string(&value), ==, "int x;\nint y;");
    g_value_unset(&value);
  }
  /* away from it: the button hides */
  text_point(text, "End.", &x, &y);
  g_signal_emit_by_name(controller_of(GTK_WIDGET(text), GTK_TYPE_EVENT_CONTROLLER_MOTION), "motion", x, y);
  g_assert_false(gtk_widget_get_visible(button));

  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  tapi_close(&events);
  close_everything();
}

/* A Markdown view's text streamed in (shown again each time) keeps the place the user scrolled up to; at
 * its end, it keeps following the end, even when GTK moves it while laying out the lines above; a message
 * sent goes back to the end. */
static void test_socket_tapi_view_scroll(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  const char *name = "view:socket/chat";
  GString *long_text =
      g_string_new("{\"id\":\"chat\",\"where\":\"right\",\"markdown\":true,\"input\":\"Ask…\",\"text\":\"");
  GtkAdjustment *adjustment;
  GtkWidget *page, *text;
  double kept;

  for (int i = 1; i <= 120; i++)
    g_string_append_printf(long_text, "Paragraph %d of the answer.\\n\\n", i);
  g_string_append(long_text, "\"}");
  char *request = g_strconcat("view-open ", long_text->str, NULL);
  tapi_expect(&c, request, "ok");
  g_free(request);
  g_string_free(long_text, TRUE);
  page = gtk_stack_get_child_by_name(panel_stack(&app, name), name);
  chat_want = "Paragraph 120";
  run_until(chat_shows, page);
  run_for(300);
  text = find_widget(page, GTK_TYPE_TEXT_VIEW, NULL, "tcode-preview");
  adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(text));
  g_assert_cmpfloat(gtk_adjustment_get_upper(adjustment), >, 3 * gtk_adjustment_get_page_size(adjustment));
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8); /* shown from its end */

  /* a move that is not the user's (GTK laying out the lines above): back to the end */
  gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment) / 3);
  run_for(50);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8);

  /* scrolled up: streamed text leaves it there */
  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment) / 3);
  kept = gtk_adjustment_get_value(adjustment);
  for (int i = 0; i < 5; i++) {
    tapi_expect(&c, "view-extend chat  more", "ok");
    run_for(150); /* shown again (every 80 ms) and laid out */
  }
  g_assert_cmpfloat(ABS(gtk_adjustment_get_value(adjustment) - kept), <, 2);

  /* a message sent while scrolled up: back to the end, where its answer comes */
  GtkWidget *input =
      find_widget(find_widget(page, G_TYPE_NONE, NULL, "tcode-view-input"), GTK_TYPE_TEXT_VIEW, NULL, NULL);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "and then?", -1);
  g_assert_true(press_enter(input));
  tapi_expect(&c, "view-extend chat  more", "ok");
  run_for(300);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8);
  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment) / 3);

  /* at the end: it follows the end */
  user_scrolls(text, adjustment, gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment));
  tapi_expect(&c, "view-append chat The last line.", "ok");
  run_for(300);
  g_assert_cmpfloat(gtk_adjustment_get_value(adjustment) + gtk_adjustment_get_page_size(adjustment), >=,
                    gtk_adjustment_get_upper(adjustment) - 8);

  tapi_expect(&c, "view-close chat", "ok");
  tapi_close(&c);
  close_everything();
}

/* The Process Monitor's End button on the row of pid (its grid's column 1), or NULL. */
typedef struct {
  GtkWidget *monitor;
  char *pid;
  GtkWidget *end;
} MonitorEnd;

static gboolean monitor_end_found(gconstpointer data)
{
  MonitorEnd *find = (MonitorEnd *)data;

  find->end = NULL;
  for (GtkWidget *grid = find_widget(find->monitor, GTK_TYPE_GRID, NULL, NULL); grid && !find->end;
       grid = gtk_widget_get_next_sibling(grid)) {
    if (!GTK_IS_GRID(grid))
      continue;
    for (GtkWidget *c = gtk_widget_get_first_child(grid); c && !find->end; c = gtk_widget_get_next_sibling(c)) {
      int column, row;
      gtk_grid_query_child(GTK_GRID(grid), c, &column, &row, NULL, NULL);
      if (column == 1 && GTK_IS_LABEL(c) && strcmp(gtk_label_get_text(GTK_LABEL(c)), find->pid) == 0)
        find->end = gtk_grid_get_child_at(GTK_GRID(grid), 7, row);
    }
  }
  if (!GTK_IS_BUTTON(find->end))
    find->end = NULL;
  return find->end != NULL;
}

/* The pids in the Process Monitor's grids (column 1), for a failure's message; static, overwritten. */
static const char *monitor_pids(GtkWidget *monitor)
{
  static char text[512];
  GString *pids = g_string_new(NULL);

  for (GtkWidget *grid = find_widget(monitor, GTK_TYPE_GRID, NULL, NULL); grid;
       grid = gtk_widget_get_next_sibling(grid))
    for (GtkWidget *c = GTK_IS_GRID(grid) ? gtk_widget_get_first_child(grid) : NULL; c;
         c = gtk_widget_get_next_sibling(c)) {
      int column, row;
      gtk_grid_query_child(GTK_GRID(grid), c, &column, &row, NULL, NULL);
      if (column == 1 && GTK_IS_LABEL(c))
        g_string_append_printf(pids, "%s ", gtk_label_get_text(GTK_LABEL(c)));
    }
  g_strlcpy(text, pids->len ? pids->str : "(none)", sizeof text);
  g_string_free(pids, TRUE);
  return text;
}

/* The target of the menu item labeled label in model or its submenus and sections, or NULL. */
static char *menu_target(GMenuModel *model, const char *label)
{
  char *target = NULL;

  for (int i = 0; model && i < g_menu_model_get_n_items(model) && !target; i++) {
    char *text = NULL;
    if (g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_LABEL, "s", &text) && !g_strcmp0(text, label))
      g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_TARGET, "s", &target);
    g_free(text);
    static const char *const links[] = { G_MENU_LINK_SUBMENU, G_MENU_LINK_SECTION };
    for (guint l = 0; !target && l < G_N_ELEMENTS(links); l++) {
      GMenuModel *inner = g_menu_model_get_item_link(model, i, links[l]);
      target = menu_target(inner, label);
      g_clear_object(&inner);
    }
  }
  return target;
}

/* "Plugins: Manage Plugins" (also Plugins → Manage Plugins… in the menu bar): the plugins on the left
 * (Word Count among them, installed in the user's folder), the first one's details on the right; its switch turns it off (its command leaves the palette) and on; a
 * reload keeps the window going; a second call brings the same window back. */
static void test_plugins_window(void)
{
  Plugin *p = plugin_find(&app, "word-count");
  GtkWindow *plugins;
  GtkWidget *list, *toggle;

  g_assert_nonnull(p);
  GtkWidget *bar = find_widget(GTK_WIDGET(app.window), GTK_TYPE_POPOVER_MENU_BAR, NULL, NULL);
  char *target = menu_target(gtk_popover_menu_bar_get_menu_model(GTK_POPOVER_MENU_BAR(bar)), "Manage Plugins…");
  g_assert_cmpstr(target, ==, "Plugins: Manage Plugins"); /* the menu bar's Plugins menu */
  g_free(target);
  run_command(&app, "Plugins: Manage Plugins");
  run_for(50);
  plugins = window_titled("Plugins");
  g_assert_nonnull(plugins);
  list = find_widget(GTK_WIDGET(plugins), GTK_TYPE_LIST_BOX, NULL, NULL);
  g_assert_cmpint(count_of(list, GTK_TYPE_LIST_BOX_ROW), ==, (int)app.plugins->len);
  for (guint i = 0; i < app.plugins->len; i++)
    if (g_ptr_array_index(app.plugins, i) == p)
      gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), (int)i));
  run_for(20);
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count"));
  g_assert_true(says(GTK_WIDGET(plugins), "tapi_1"));
  g_assert_true(says(GTK_WIDGET(plugins), "your plugins folder"));
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count: Count Words in the Selection or Tab"));
  g_assert_true(says(GTK_WIDGET(plugins), "Ctrl+Alt+W")); /* its keys beside it */

  toggle = find_widget(gtk_window_get_child(plugins), GTK_TYPE_SWITCH, NULL, NULL);
  g_assert_true(gtk_switch_get_active(GTK_SWITCH(toggle)));
  gtk_switch_set_active(GTK_SWITCH(toggle), FALSE);
  g_assert_false(p->enabled);
  g_assert_true(says(GTK_WIDGET(plugins), "off"));
  gtk_switch_set_active(GTK_SWITCH(toggle), TRUE);
  g_assert_true(p->enabled);

  run_command(&app, "Plugins: Reload Installed Plugins"); /* the old Plugin pointers go */
  run_for(700);                                           /* the window looks again */
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count"));
  run_command(&app, "Plugins: Manage Plugins");
  run_for(20);
  g_assert_true(window_titled("Plugins") == plugins);
  gtk_window_destroy(plugins);
  run_for(50);
  g_assert_null(window_titled("Plugins"));
}

/* The Plugins panel (left dock, its own icon, "View: Toggle Plugins"): a row per plugin with its
 * switch; the switch turns Word Count off and on, a click on its row opens the Plugins window on it. */
static void test_plugins_panel(void)
{
  Plugin *p = plugin_find(&app, "word-count");
  GtkWidget *panel, *list, *row = NULL, *toggle;
  GtkWindow *plugins;

  g_assert_nonnull(p);
  g_assert_true(panel_dock(&app, "plugins") == side_first_dock(&app, 0));
  g_assert_cmpstr(panel_icon("plugins"), ==, "tcode-plugins-symbolic");
  run_command(&app, "View: Toggle Plugins");
  run_for(50);
  g_assert_true(panel_shown(&app, "plugins"));
  panel = gtk_stack_get_child_by_name(panel_stack(&app, "plugins"), "plugins");
  list = find_widget(panel, GTK_TYPE_LIST_BOX, NULL, NULL);
  g_assert_cmpint(count_of(list, GTK_TYPE_LIST_BOX_ROW), ==, (int)app.plugins->len);
  for (GtkWidget *r = gtk_widget_get_first_child(list); r; r = gtk_widget_get_next_sibling(r))
    if (!g_strcmp0(g_object_get_data(G_OBJECT(r), "plugin-id"), "word-count"))
      row = r;
  g_assert_nonnull(row);
  g_assert_true(says(row, "Word Count"));

  toggle = find_widget(row, GTK_TYPE_SWITCH, NULL, NULL);
  g_assert_true(gtk_switch_get_active(GTK_SWITCH(toggle)));
  gtk_switch_set_active(GTK_SWITCH(toggle), FALSE);
  g_assert_false(p->enabled);
  run_for(50); /* the rows are built again */
  row = NULL;
  for (GtkWidget *r = gtk_widget_get_first_child(list); r; r = gtk_widget_get_next_sibling(r))
    if (!g_strcmp0(g_object_get_data(G_OBJECT(r), "plugin-id"), "word-count"))
      row = r;
  toggle = find_widget(row, GTK_TYPE_SWITCH, NULL, NULL);
  g_assert_false(gtk_switch_get_active(GTK_SWITCH(toggle)));
  gtk_switch_set_active(GTK_SWITCH(toggle), TRUE);
  g_assert_true(p->enabled);
  run_for(50);

  g_signal_emit_by_name(list, "row-activated", gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0));
  run_for(50);
  plugins = window_titled("Plugins");
  g_assert_nonnull(plugins);
  g_assert_true(says(GTK_WIDGET(plugins), ((Plugin *)g_ptr_array_index(app.plugins, 0))->name));
  for (guint i = 0; i < app.plugins->len; i++) /* a second click, on Word Count: the same window shows it */
    if (g_ptr_array_index(app.plugins, i) == p)
      g_signal_emit_by_name(list, "row-activated", gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), (int)i));
  run_for(50);
  g_assert_true(window_titled("Plugins") == plugins);
  g_assert_true(says(GTK_WIDGET(plugins), "Word Count: Count Words in the Selection or Tab"));
  gtk_window_destroy(plugins);
  run_command(&app, "View: Toggle Plugins");
  run_for(50);
}

/* The first-run question about the plugin called name, or NULL. */
static GtkWindow *question_of(const char *name)
{
  char *title = g_strdup_printf("Last heads-up before %s runs", name);
  GtkWindow *found = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(gtk_window_get_toplevels()); i++) {
    GtkWindow *window = g_list_model_get_item(gtk_window_get_toplevels(), i);
    if (gtk_widget_get_visible(GTK_WIDGET(window)) && says(GTK_WIDGET(window), title))
      found = window;
    g_object_unref(window);
  }
  g_free(title);
  return found;
}

/* The first run's question goes over the main window when the Plugins window, still open, is behind it
 * (over that one it went unseen and the command seemed dead), and over the Plugins window when the main
 * window is not in front (under it, the question blocked the main window unseen); asked again
 * meanwhile, the status bar says the question is open instead of nothing. */
static void test_plugins_run_question(void)
{
  Plugin quiet = { .id = "quiet", .name = "Quiet", .provider = "" };
  GtkWindow *plugins, *question = NULL;
  GtkWidget *not_now;

  run_command(&app, "Plugins: Manage Plugins");
  run_for(50);
  plugins = window_titled("Plugins");
  g_assert_nonnull(plugins);
  gtk_window_present(app.window);
  for (int i = 0; i < 40 && !gtk_window_is_active(app.window); i++)
    run_for(50);
  if (!gtk_window_is_active(app.window)) { /* Windows: a program not in front may not bring a window there */
    gtk_window_destroy(plugins);
    run_for(50);
    g_test_skip("the system did not make the main window active");
    return;
  }
  plugins_confirm_run(&app, &quiet, "go");
  run_for(50);
  question = question_of("Quiet");
  g_assert_nonnull(question);
  g_assert_true(gtk_window_get_transient_for(question) == app.window);

  plugins_confirm_run(&app, &quiet, "go"); /* while it is open */
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Quiet waits for your answer: its question is open");

  not_now = gtk_widget_get_ancestor(label_under(GTK_WIDGET(question), "Not Now"), GTK_TYPE_BUTTON);
  g_assert_nonnull(not_now);
  gtk_widget_activate(not_now);
  for (int i = 0; i < 40 && question_of("Quiet"); i++)
    run_for(50);
  g_assert_null(question_of("Quiet"));
  status_say(&app, "");
  plugins_confirm_run(&app, &quiet, "go"); /* answered: it asks again */
  run_for(50);
  question = question_of("Quiet");
  g_assert_nonnull(question);
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "");
  gtk_widget_activate(gtk_widget_get_ancestor(label_under(GTK_WIDGET(question), "Not Now"), GTK_TYPE_BUTTON));
  for (int i = 0; i < 40 && question_of("Quiet"); i++)
    run_for(50);

  /* neither the main window nor the Plugins window active (the question that turned the plugin on has
   * just closed): over the Plugins window, which stays above the main window */
  GtkWidget *other = gtk_window_new();
  gtk_window_present(GTK_WINDOW(other));
  for (int i = 0; i < 40 && gtk_window_is_active(app.window); i++)
    run_for(50);
  g_assert_false(gtk_window_is_active(app.window));
  plugins_confirm_run(&app, &quiet, "go");
  run_for(50);
  question = question_of("Quiet");
  g_assert_nonnull(question);
  g_assert_true(gtk_window_get_transient_for(question) == plugins);
  gtk_widget_activate(gtk_widget_get_ancestor(label_under(GTK_WIDGET(question), "Not Now"), GTK_TYPE_BUTTON));
  run_for(50);
  gtk_window_destroy(GTK_WINDOW(other));
  gtk_window_destroy(plugins);
  run_for(50);
}

/* A file URI before a path: Windows' paths start with the drive (file:///C:/...). */
#ifdef G_OS_WIN32
#define FILE_URI "file:///"
#else
#define FILE_URI "file://"
#endif

/* Browse: the registry's index ($TCODE_REGISTRY, a file here, signed with the test key) lists its plugins with their review
 * badges; Install on a reviewed one downloads its pinned archive (file:// here), checks it and puts it
 * in the user's plugins folder, switched on, with its record; the button then says Installed. */
static void test_plugins_browse(void)
{
  char *work = g_dir_make_tmp("t-code-registry-XXXXXX", NULL),
       *plugin = g_build_filename(work, "b-c0ffee", "tidy", NULL);
  char *repo = g_build_filename(work, "repo", NULL), *tree, *index, *json, *archive, *signature;
  const char *commit = "c0ffee0000000000000000000000000000000000";
  GtkWindow *plugins;
  GtkWidget *stack, *install;
  Plugin *p;

  g_free(write_at(plugin, "plugin.json", "{\"api\": \"tapi_1\", \"name\": \"Tidy\", \"id\": \"tidy\"}", -1, 0644));
  tree = registry_tree_hash(plugin, NULL);
  g_mkdir_with_parents(repo, 0755);
  archive = g_strdup_printf("%s/%s.tar.gz", repo, commit);
#ifdef G_OS_WIN32 /* Windows' own bsdtar, as registry.c takes: MSYS2's reads "C:" as a host */
  char *tar_exe = g_build_filename(g_getenv("SystemRoot"), "System32", "tar.exe", NULL);
#else
  char *tar_exe = g_strdup("tar");
#endif
  const char *tar[] = { tar_exe, "-czf", archive, "-C", work, "b-c0ffee", NULL };
  g_assert_true(g_spawn_sync(NULL, (char **)tar, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(tar_exe);
  json = g_strdup_printf(
      "{\"plugins\": [{\"id\": \"tidy\", \"name\": \"Tidy\", \"provider\": \"Tidy Team\", \"api\": \"tapi_1\", "
      "\"repository\": \"" FILE_URI "%s\", \"commit\": \"%s\", \"path\": \"tidy\", "
      "\"tree-sha256\": \"%s\", \"reviewed\": true, \"categories\": [\"text\"], \"versions\": ["
      "{\"commit\": \"%s\", \"tree-sha256\": \"%s\", \"version\": \"1.0\", \"api\": \"tapi_1\", \"reviewed\": true},"
      "{\"commit\": \"beef000000000000000000000000000000000000\", \"tree-sha256\": \"%s\", \"version\": \"2.0\","
      " \"api\": \"tapi_1_99\"}]},"
      " {\"id\": \"wild\", \"name\": \"Wild\", \"api\": \"tapi_1\", \"repository\": \"" FILE_URI "%s\","
      " \"commit\": \"%s\", \"tree-sha256\": \"%s\"},"
      " {\"id\": \"future\", \"name\": \"Future\", \"api\": \"tapi_9\", \"repository\": \"" FILE_URI "%s\","
      " \"commit\": \"%s\", \"tree-sha256\": \"%s\"}]}",
      repo, commit, tree, commit, tree, tree, repo, commit, tree, repo, commit, tree);
  index = write_at(work, "index.json", json, -1, 0644);
  signature = test_sign(json, strlen(json));
  g_free(write_at(work, "index.json.sig", signature, -1, 0644));
  g_free(signature);
  g_setenv("TCODE_REGISTRY", index, TRUE);
  g_setenv("TCODE_REGISTRY_KEY", TEST_REGISTRY_KEY, TRUE);

  run_command(&app, "Plugins: Manage Plugins");
  run_for(50);
  plugins = window_titled("Plugins");
  stack = find_widget(GTK_WIDGET(plugins), GTK_TYPE_STACK, NULL, NULL);
  gtk_stack_set_visible_child_name(GTK_STACK(stack), "browse");
  run_for(100);
  g_assert_true(says(GTK_WIDGET(plugins), "Reviewed by a maintainer"));
  g_assert_true(says(GTK_WIDGET(plugins), "Not reviewed yet: checks passed, no human has read it"));
  g_assert_true(says(GTK_WIDGET(plugins), "Needs a newer t-code")); /* tapi_9 */
  g_assert_true(says(GTK_WIDGET(plugins), "by Tidy Team · text"));  /* who publishes it, beside the version */

  /* the first row's button: Tidy's */
  install = find_widget(gtk_stack_get_child_by_name(GTK_STACK(stack), "browse"), GTK_TYPE_BUTTON, NULL, NULL);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(install)), ==, "Install");
  gtk_widget_activate(install);
  for (int i = 0; i < 100 && !plugin_find(&app, "tidy"); i++)
    run_for(50);
  p = plugin_find(&app, "tidy");
  g_assert_nonnull(p);
  g_assert_true(p->enabled); /* reviewed: on at once */
  g_assert_nonnull(p->record);
  g_assert_cmpstr(p->record->commit, ==, commit);
  g_assert_true(p->record->reviewed);
  run_for(100);
  g_assert_true(says(GTK_WIDGET(plugins), "Installed"));
  /* its newest commit asks for a plugin API this t-code does not speak: no Update to it, a note */
  g_assert_true(says(GTK_WIDGET(plugins), "Version 2.0 needs a newer t-code (plugin API tapi_1_99)"));
  g_assert_false(says(GTK_WIDGET(plugins), "Update"));

  /* the registry changed meanwhile: Reload fetches its index again */
  g_free(write_at(work, "index.json", "{\"plugins\": []}", -1, 0644));
  signature = test_sign("{\"plugins\": []}", strlen("{\"plugins\": []}"));
  g_free(write_at(work, "index.json.sig", signature, -1, 0644));
  g_free(signature);
  GtkWidget *reload = find_widget(gtk_window_get_titlebar(plugins), GTK_TYPE_BUTTON, NULL, NULL);
  g_signal_emit_by_name(reload, "clicked"); /* Reload (activate would click it 250 ms later) */
  run_for(200);
  g_assert_true(says(GTK_WIDGET(plugins), "The registry is empty for now. Be the first to publish one!"));

  p = plugin_find(&app, "tidy"); /* Reload loaded the plugins again */
  g_assert_true(plugin_uninstall(&app, p, NULL));
  gtk_window_destroy(plugins);
  run_for(50);
  g_unsetenv("TCODE_REGISTRY");
  g_unsetenv("TCODE_REGISTRY_KEY");
  const char *rm[] = { "rm", "-rf", work, NULL };
  g_spawn_sync(NULL, (char **)rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(index);
  g_free(json);
  g_free(archive);
  g_free(tree);
  g_free(repo);
  g_free(plugin);
  g_free(work);
}

/* Whether tab's text is data (a string). */
static gboolean text_is(gconstpointer data)
{
  const char *const *pair = data;
  Tab *tab = find_tab(&app, TAB_EDITOR, pair[0]);
  GtkTextIter start, end;
  char *text;
  gboolean same;

  if (!tab)
    return FALSE;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  same = strcmp(text, pair[1]) == 0;
  g_free(text);
  return same;
}

/* Whether the editor of path shows a diagnostic whose message holds data[1]. */
static gboolean shows_diagnostic(gconstpointer data)
{
  const char *const *pair = data;
  Tab *tab = find_tab(&app, TAB_EDITOR, pair[0]);
  GPtrArray *list = tab ? diagnostics_of(tab) : NULL;

  for (guint i = 0; list && i < list->len; i++)
    if (strstr(diagnostic_message(g_ptr_array_index(list, i)), pair[1]))
      return TRUE;
  return FALSE;
}

static void write_program(const char *dir, const char *name, const char *text)
{
  char *path = write_at(dir, name, text, -1, 0755);

  add_cmd(path);
  g_free(path);
}

/* plugins/builtin against this window, through the real socket: Text Tools edits the buffer (the
 * whole of it without a selection, the selection with one); ShellCheck, started with the project,
 * turns a fake shellcheck's findings on an opened script into diagnostics; MATLAB runs a .m file in
 * a fake MATLAB's terminal tab and turns its error into a diagnostic, then closes the session; CMake
 * configures with a fake cmake and shows its error on the opened CMakeLists.txt; Java runs a file
 * with a fake JDK and shows its exception. */
static void test_example_plugins(void)
{
#ifdef G_OS_WIN32
  char *python = win32_find_program("python3");
#else
  char *python = g_find_program_in_path("python3");
#endif
  char *bin = g_dir_make_tmp("t-code-fake-bin-XXXXXX", NULL), *old_path = g_strdup(g_getenv("PATH"));
  char *path_env = g_strconcat(bin, G_SEARCHPATH_SEPARATOR_S, old_path ? old_path : "", NULL),
       *matlab = g_build_filename(bin, "matlab", NULL);
  char *text_file = file("tools.txt"), *script = file("check.sh"), *m_file = file("script1.m");
  char *lists = file("CMakeLists.txt");
  int shells = shell_count(&app);

  if (!python) {
    g_test_skip("no python3");
    g_free(bin);
    g_free(old_path);
    g_free(path_env);
    g_free(matlab);
    g_free(text_file);
    g_free(script);
    g_free(m_file);
    g_unlink(lists);
    g_free(lists);
    return;
  }
  write_program(bin, "cmake",
                "#!/bin/sh\n"
                "echo '-- The C compiler identification is GNU'\n"
                "printf 'CMake Error at CMakeLists.txt:2 (foo_bar):\\n  Unknown CMake command \"foo_bar\".\\n\\n' >&2\n"
                "exit 1\n");
  write_program(bin, "shellcheck",
                "#!/usr/bin/env python3\n"
                "import json\n"
                "print(json.dumps({'comments': [{'line': 2, 'column': 6, 'endLine': 2, 'endColumn': 8, 'level': "
                "'info', 'code': 2086, 'message': 'Double quote to prevent globbing and word splitting.'}]}))\n");
  write_program(
      bin, "matlab",
      "#!/usr/bin/env python3\n"
      "import re, sys\n"
      "def handle(line, message):\n"
      "    m = re.search(r\"diary\\('([^']*)'\\); disp\\('([^']*)'\\).*run\\('([^']*)'\\).*disp\\('([^']*)'\\)\", "
      "line)\n"
      "    if m:\n"
      "        stem = m.group(3)[:-2]\n"
      "        with open(m.group(1), 'w') as f:\n"
      "            f.write(f\"{m.group(2)}\\n{message}\\n\\n\"\n"
      "                    f\"Error in {stem} (line 2)\\ny = x + 1;\\n{m.group(4)}\\n\")\n"
      "if sys.argv[1:2] == ['-batch']:\n"
      "    handle(sys.argv[2], 'Batch: undefined x.')\n"
      "    sys.exit(0)\n"
      "for line in sys.stdin:\n"
      "    if line.strip() == 'exit':\n"
      "        sys.exit(0)\n"
      "    handle(line, \"Undefined function or variable 'x'.\")\n"
      "    print('>> ', end='', flush=True)\n");
  char *octave = g_build_filename(bin, "octave", NULL);
  write_program(
      bin, "octave",
      "#!/usr/bin/env python3\n"
      "import re, sys\n"
      "for line in sys.stdin:\n"
      "    if line.strip() == 'exit':\n"
      "        sys.exit(0)\n"
      "    m = re.search(r\"diary\\('([^']*)'\\); disp\\('([^']*)'\\).*run\\('([^']*)'\\).*disp\\('([^']*)'\\)\", "
      "line)\n"
      "    if m:\n"
      "        folder = re.search(r\"cd\\('([^']*)'\\)\", line).group(1)\n"
      "        with open(m.group(1), 'w') as f:\n"
      "            f.write(f\"{m.group(2)}\\nerror: 'x' undefined near line 2, column 5\\n\"\n"
      "                    f\"    script1 at line 2 column 1 ({folder}/{m.group(3)})\\n\"\n"
      "                    f\"    run at line 93 column 5 (/usr/share/octave/run.m)\\n{m.group(4)}\\n\")\n"
      "    print('>> ', end='', flush=True)\n");
  g_setenv("PATH", path_env, TRUE);
  g_setenv("TCODE_MATLAB", matlab, TRUE);
  g_setenv("TCODE_OCTAVE", octave, TRUE);
  close_everything();
  char *builtin = g_canonicalize_filename("plugins/builtin", NULL); /* the tests run in the source tree */
  plugins_scan_dir(&app, builtin);
  g_free(builtin);
  g_assert_nonnull(plugin_find(&app, "text-tools"));
  g_assert_nonnull(plugin_find(&app, "shellcheck"));
  g_assert_nonnull(plugin_find(&app, "matlab"));
  g_assert_nonnull(plugin_find(&app, "octave"));
  g_assert_nonnull(plugin_find(&app, "cmake"));
  g_assert_nonnull(plugin_find(&app, "java"));

  /* Text Tools */
  g_assert_true(g_file_set_contents(text_file, "b\na\nb\n", -1, NULL));
  open_file(&app, text_file);
  run_until(has_tab, text_file);
  run_until(loaded, find_tab(&app, TAB_EDITOR, text_file));
  plugin_run_command(&app, "text-tools", "unique");
  run_until(text_is, (const char *const[]){ text_file, "b\na\n" });
  Tab *tab = find_tab(&app, TAB_EDITOR, text_file);
  GtkTextIter start, end;
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, 1);
  end = start;
  gtk_text_iter_forward_char(&end);
  gtk_text_buffer_select_range(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  plugin_run_command(&app, "text-tools", "upper");
  run_until(text_is, (const char *const[]){ text_file, "b\nA\n" });
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer)); /* one edit, one undo step */
  g_assert_true(text_is((const char *const[]){ text_file, "b\na\n" }));

  /* Word Count (installed in the user's folder by main, started with the project): the active tab's
   * count at the right of the status bar, unsaved edits included, following the typing; its command
   * says the selection's count. Its program is compiled first, which takes a busy machine many seconds */
  for (int i = 0; i < 600 && !label_under(GTK_WIDGET(app.status.plugins), "2 words, 2 lines"); i++)
    run_for(50);
  g_assert_nonnull(label_under(GTK_WIDGET(app.status.plugins), "2 words, 2 lines"));
  gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(tab->buffer), &start);
  gtk_text_buffer_insert(GTK_TEXT_BUFFER(tab->buffer), &start, "c ", -1);
  for (int i = 0; i < 100 && !label_under(GTK_WIDGET(app.status.plugins), "3 words, 2 lines"); i++)
    run_for(50);
  g_assert_nonnull(label_under(GTK_WIDGET(app.status.plugins), "3 words, 2 lines"));
  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, 1);
  end = start;
  gtk_text_iter_forward_char(&end);
  gtk_text_buffer_select_range(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  status_say(&app, "");
  plugin_run_command(&app, "word-count", "count");
  for (int i = 0; i < 100 && strcmp(gtk_label_get_text(app.status.build), "Word Count: 1 word, 1 line selected") != 0;
       i++)
    run_for(50);
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "Word Count: 1 word, 1 line selected");
  gtk_text_buffer_undo(GTK_TEXT_BUFFER(tab->buffer)); /* the "c " goes */
  g_assert_true(text_is((const char *const[]){ text_file, "b\na\n" }));
  /* Process Monitor (also in the T-Code menu): t-code and Word Count's program under its owner, the
   * terminal's shell too; End stops the plugin the way Stop does (no failure) */
  {
    GtkWidget *bar = find_widget(GTK_WIDGET(app.window), GTK_TYPE_POPOVER_MENU_BAR, NULL, NULL);
    char *target = menu_target(gtk_popover_menu_bar_get_menu_model(GTK_POPOVER_MENU_BAR(bar)), "Process Monitor…");
    g_assert_cmpstr(target, ==, "Help: Process Monitor");
    g_free(target);
    /* the "count" command ran as a program of its own: wait until only the start program is left,
     * or the pid taken may be one that has exited and is not yet waited for */
    int word_count = 0, found = 0;
    for (int i = 0; i < 100 && found != 1; i++) {
      GHashTable *owners = procs_owners_new();
      GHashTableIter iter;
      gpointer key, value;
      found = 0;
      plugins_own_processes(owners);
      g_hash_table_iter_init(&iter, owners);
      while (g_hash_table_iter_next(&iter, &key, &value))
        if (strcmp(((ProcOwner *)value)->label, "Plugin: Word Count") == 0) {
          word_count = GPOINTER_TO_INT(key);
          found++;
        }
      g_hash_table_unref(owners);
      if (found != 1)
        run_for(50);
    }
    g_assert_cmpint(found, ==, 1);
    g_assert_cmpint(word_count, >, 0);

    run_command(&app, "Help: Process Monitor");
    run_for(50);
    GtkWindow *monitor = window_titled("Process Monitor");
    g_assert_nonnull(monitor);
    g_assert_true(says(GTK_WIDGET(monitor), "t-code"));
    g_assert_true(says(GTK_WIDGET(monitor), "Plugin: Word Count"));
    g_assert_true(says(GTK_WIDGET(monitor), "Terminal: Terminal"));
#ifdef G_OS_WIN32 /* Windows' own names for them */
    g_assert_true(says(GTK_WIDGET(monitor), "Private"));
    g_assert_true(says(GTK_WIDGET(monitor), "Working set"));
#else
    g_assert_true(says(GTK_WIDGET(monitor), "Memory (PSS)"));
    g_assert_true(says(GTK_WIDGET(monitor), "RSS"));
#endif
    MonitorEnd find = { GTK_WIDGET(monitor), g_strdup_printf("%d", word_count), NULL };
    /* the rows are rebuilt when a later look finds other processes: wait for Word Count's End button */
    run_until(monitor_end_found, &find);
    GtkWidget *end = find.end;
    if (!GTK_IS_BUTTON(end)) /* what the grid showed instead: for a failure seen only on slow runners */
      g_printerr("Process Monitor: no End button for pid %s; the grid's pids: %s; Word Count: state %d\n", find.pid,
                 monitor_pids(GTK_WIDGET(monitor)), plugin_find(&app, "word-count")->state);
    g_free(find.pid);
    g_assert_true(GTK_IS_BUTTON(end));
    run_command(&app, "Help: Process Monitor"); /* the same window again */
    g_assert_true(window_titled("Process Monitor") == monitor);
    g_signal_emit_by_name(end, "clicked");
    for (int i = 0; i < 100 && plugin_find(&app, "word-count")->state == PLUGIN_RUNNING; i++)
      run_for(50);
    g_assert_cmpint(plugin_find(&app, "word-count")->state, ==, PLUGIN_STOPPED);
    run_for(400); /* looked at again: its row is gone */
    g_assert_false(says(GTK_WIDGET(monitor), "Plugin: Word Count"));
    gtk_window_destroy(monitor);
    run_for(20);
  }

  /* off from here: the socket tests count the subscribers, and a project switch would start it again */
  plugin_set_enabled(&app, plugin_find(&app, "word-count"), FALSE);
  run_for(200);

  /* ShellCheck */
  g_assert_true(g_file_set_contents(script, "#!/bin/sh\necho $1\n", -1, NULL));
  g_assert_true(plugin_start(&app, plugin_find(&app, "shellcheck")));
  run_for(500); /* it connects and subscribes */
  open_file(&app, script);
  run_until(shows_diagnostic, (const char *const[]){ script, "Double quote" });
  plugin_stop(plugin_find(&app, "shellcheck"));

  /* MATLAB */
  g_assert_true(g_file_set_contents(m_file, "x = 1;\ny = x + 1;\n", -1, NULL));
  open_file(&app, m_file);
  run_until(has_tab, m_file);
  run_until(loaded, find_tab(&app, TAB_EDITOR, m_file));
  plugin_run_command(&app, "matlab", "run");
  run_until(shows_diagnostic, (const char *const[]){ m_file, "Undefined function or variable 'x'." });
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "MATLAB");
  /* Restart: the session types exit, ends by itself and a new one opens in its place */
  VteTerminal *session = shell_at(&app, shells);
  g_object_add_weak_pointer(G_OBJECT(session), (gpointer *)&session); /* NULL once its tab is gone */
  plugin_run_command(&app, "matlab", "restart");
  for (int i = 0; i < 100 && (shell_count(&app) != shells + 1 || session); i++)
    run_for(50);
  g_assert_null(session);
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  plugin_run_command(&app, "matlab", "close"); /* exit, typed: the fake MATLAB ends, its tab closes */
  for (int i = 0; i < 100 && shell_count(&app) > shells; i++)
    run_for(50);
  g_assert_cmpint(shell_count(&app), ==, shells);
  /* Run in Batch: matlab -batch in a shell tab, its error a diagnostic again */
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(find_tab(&app, TAB_EDITOR, m_file)->buffer), "x = 2;\ny = x + 1;\n", -1);
  plugin_run_command(&app, "matlab", "batch");
  run_until(shows_diagnostic, (const char *const[]){ m_file, "Batch: undefined x." });
  g_assert_true(shows_diagnostic((const char *const[]){ m_file, "Batch: undefined x." }));
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "MATLAB Batch");
  close_shell_tab(&app, shell_at(&app, shells));
  /* Octave: its own report format (each frame's file), its own tab */
  gtk_text_buffer_set_text(GTK_TEXT_BUFFER(find_tab(&app, TAB_EDITOR, m_file)->buffer), "x = 3;\ny = x + 1;\n", -1);
  plugin_run_command(&app, "octave", "run");
  run_until(shows_diagnostic, (const char *const[]){ m_file, "'x' undefined near line 2, column 5" });
  g_assert_true(shows_diagnostic((const char *const[]){ m_file, "'x' undefined near line 2, column 5" }));
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "Octave");
  plugin_run_command(&app, "octave", "close");
  for (int i = 0; i < 100 && shell_count(&app) > shells; i++)
    run_for(50);
  g_assert_cmpint(shell_count(&app), ==, shells);
  /* .m with Objective-C next to it: colored as Objective-C, and Run does not hand it to MATLAB */
  char *objc_dir = g_build_filename(app.project.root, "objc", NULL);
  char *objc_m = write_at(objc_dir, "Widget.m", "", -1, 0), *objc_h = write_at(objc_dir, "Widget.h", "", -1, 0);
  g_assert_cmpstr(gtk_source_language_get_id(editor_language(objc_m, "")), ==, "objc");
  g_assert_cmpstr(gtk_source_language_get_id(editor_language(m_file, "x = 1;\n")), ==, "matlab");
  g_unlink(objc_h);
  g_unlink(objc_m);
  g_rmdir(objc_dir);
  g_free(objc_h);
  g_free(objc_m);
  g_free(objc_dir);

  /* CMake */
  g_assert_true(g_file_set_contents(lists, "project(x)\nfoo_bar()\n", -1, NULL));
  open_file(&app, lists);
  run_until(has_tab, lists);
  run_until(loaded, find_tab(&app, TAB_EDITOR, lists));
  /* colored as CMake: a whole-name glob, matched on the file's name, not its path */
  g_assert_cmpstr(gtk_source_language_get_id(gtk_source_buffer_get_language(find_tab(&app, TAB_EDITOR, lists)->buffer)),
                  ==, "cmake");
  g_assert_cmpstr(gtk_source_language_get_id(editor_language("/some/where/Makefile", NULL)), ==, "makefile");
  plugin_run_command(&app, "cmake", "configure");
  run_until(shows_diagnostic, (const char *const[]){ lists, "Unknown CMake command \"foo_bar\"." });

  /* Java: Run (F5) on a plain folder's file builds it with javac and runs its class in the "Java"
   * tab; the exception's frame in the project becomes a diagnostic */
  write_program(bin, "javac", "#!/bin/sh\nexit 0\n");
  write_program(bin, "java",
                "#!/bin/sh\n"
                "echo 'hello from java'\n"
                "printf 'Exception in thread \"main\" java.lang.ArithmeticException: / by zero\\n"
                "\\tat com.example.App.main(App.java:4)\\n' >&2\n"
                "exit 1\n");
  char *java_dir = g_build_filename(app.project.root, "jsrc", "com", "example", NULL);
  char *java_file = write_at(java_dir, "App.java",
                             "package com.example;\npublic class App {\n  public static void main(String[] a) {\n"
                             "    System.out.println(1 / 0);\n  }\n}\n",
                             -1, 0);
  g_assert_nonnull(plugin_find(&app, "java"));
  PluginCommand *java_run = plugins_run_command_for(&app, java_file);
  g_assert_nonnull(java_run);
  g_assert_cmpstr(java_run->plugin->id, ==, "java");
  open_file(&app, java_file);
  run_until(has_tab, java_file);
  run_until(loaded, find_tab(&app, TAB_EDITOR, java_file));
  shells = shell_count(&app);
  build_project(&app, TRUE);
  run_until(shows_diagnostic, (const char *const[]){ java_file, "ArithmeticException: / by zero" });
  g_assert_cmpint(shell_count(&app), ==, shells + 1);
  g_assert_cmpstr(shell_name(shell_at(&app, shells)), ==, "Java");
  close_shell_tab(&app, shell_at(&app, shells));
  char *java_top = g_build_filename(app.project.root, "jsrc", NULL);
  const char *rm_java[] = { "rm", "-rf", java_top, NULL };
  g_spawn_sync(NULL, (char **)rm_java, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(java_top);
  g_free(java_file);
  g_free(java_dir);

  close_everything();
  g_unlink(lists);
  plugins_reload(&app); /* back to t-code's own */
  g_setenv("PATH", old_path, TRUE);
  g_unsetenv("TCODE_MATLAB");
  g_unsetenv("TCODE_OCTAVE");
  g_free(octave);
  const char *rm[] = { "rm", "-rf", bin, NULL };
  g_spawn_sync(NULL, (char **)rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(python);
  g_free(bin);
  g_free(old_path);
  g_free(path_env);
  g_free(matlab);
  g_free(text_file);
  g_free(script);
  g_free(m_file);
  g_free(lists);
}

static void add_tests(void)
{
  g_test_add_func("/window/plugins-window", test_plugins_window);
  g_test_add_func("/window/plugins-panel", test_plugins_panel);
  g_test_add_func("/window/plugins-run-question", test_plugins_run_question);
  g_test_add_func("/window/plugins-browse", test_plugins_browse);
  g_test_add_func("/window/example-plugins", test_example_plugins);
  g_test_add_func("/window/socket-tapi-views", test_socket_tapi_views);
  g_test_add_func("/window/socket-tapi-view-chat", test_socket_tapi_view_chat);
  g_test_add_func("/window/socket-tapi-view-chat-scroll", test_socket_tapi_view_chat_scroll);
  g_test_add_func("/window/socket-tapi-view-selects", test_socket_tapi_view_selects);
  g_test_add_func("/window/socket-tapi-view-attach", test_socket_tapi_view_attach);
  g_test_add_func("/window/socket-tapi-view-scroll", test_socket_tapi_view_scroll);
  g_test_add_func("/window/plugin-themes", test_plugin_themes);
#ifdef HAVE_WEBKIT
  g_test_add_func("/window/socket-tapi-web-views", test_socket_tapi_web_views);
#endif
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
