/*
 * What the tests of a whole t-code window share (test_window_*.c, one program each, so that what one area leaves
 * behind cannot break another's tests): the window, every module but main.c, on a temporary project with a temporary
 * config; window_tests() builds it and runs the tests. What only one of them uses stays in its file.
 */
#pragma once

#include "editor/editor.h"
#ifdef G_OS_WIN32
#include <gdk/win32/gdkwin32.h>
#endif
#include "editor/preview/state.h" /* preview_follow */
#include "project/trust.h"
#include "debug/debugger.h"
#include "debug/view/debugview.h"
#include "lsp/inline/completion.h"
#include "lsp/json.h"
#include "files/panel.h"
#include "window/hints.h"
#include "debug/disassembly.h"
#include "debug/memory.h"
#include "application/i18n.h"
#include "application/processes.h"
#include "dialogs/keybinds.h"
#include "dialogs/lspinstall.h"
#include "dialogs/problem.h"
#include "dialogs/processes.h"
#include "dialogs/settings.h"
#include "dialogs/templates.h"
#include "editor/gutter/breakpoints.h"
#include "editor/gutter/diffgutter.h"
#include "editor/dropzone.h"
#include "editor/editorview.h"
#include "editor/preview/preview.h"
#include "files/icons.h"
#ifdef HAVE_WEBKIT
#include <webkit/webkit.h>
#endif
#include "editor/recovery.h"
#include "editor/tabmenu.h"
#include "editor/tabs.h"
#include "files/fileops.h"
#include "files/opentabs.h"
#include "editor/editing/findbar.h"
#include "git/compare.h"
#include "git/scm/scm.h"
#include "ipc/socket.h"
#include "lsp/client/client.h"
#include "lsp/inline/diagnostics.h"
#include "lsp/servers.h"
#include "lsp/symbols/hierarchy.h"
#include "lsp/symbols/navigate.h"
#include "lsp/symbols/outline.h"
#include "lsp/symbols/symbols.h"
#include "plugins/manager.h"
#include "plugins/plugins.h"
#include "plugins/registry.h"
#include "popups/contextmenu.h"
#include "popups/menus.h"
#include "project/project.h"
#include "project/run/run.h"
#include "project/session.h"
#include "project/toolchain.h"
#include "project/userfiles.h"
#include "update/update.h"
#include "window/commands.h"
#include "window/secondwindow.h"
#include "window/statusbar.h"
#include "window/termpanes.h"
#include "window/terminal.h"
#include "window/palette.h"
#include "popups/picker.h"
#include "window/docks/docks.h"
#include "window/theme.h"
#include "window/window.h"
#include "display.h"
#include "ed25519_sign.h"
#include "util.h"
#include "widgets.h"

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <signal.h>

G_GNUC_UNUSED static App app;

static inline gboolean count_frame(GtkWidget *widget G_GNUC_UNUSED, GdkFrameClock *clock G_GNUC_UNUSED, gpointer frames)
{
  ++*(int *)frames;
  return G_SOURCE_CONTINUE;
}

static inline gboolean idle_reached(gpointer reached)
{
  *(gboolean *)reached = TRUE;
  return G_SOURCE_REMOVE;
}

/* The window has caught up with what was just done to it: what waited for an idle has run, and it was laid out
 * and drawn. However busy the machine, unlike a fixed time. Not for what another program, a file or a timer
 * brings: assert_soon(). */
static inline void settle(void)
{
  gint64 end = g_get_monotonic_time() + time_scale() * 15 * G_USEC_PER_SEC;
  gboolean idle = FALSE;
  int frames = 0;

  if (!display_draws() || !app.window || !gtk_widget_get_mapped(GTK_WIDGET(app.window))) {
    run_for(50); /* no frames to count */
    return;
  }
  guint tick = gtk_widget_add_tick_callback(GTK_WIDGET(app.window), count_frame, &frames, NULL);
  g_idle_add_full(G_PRIORITY_LOW, idle_reached, &idle, NULL);
  while ((frames < 3 || !idle) && g_get_monotonic_time() < end)
    loop_turn();
  gtk_widget_remove_tick_callback(GTK_WIDGET(app.window), tick);
  g_assert_true(idle);
}

static inline char *file(const char *name)
{
  char *path = g_build_filename(app.project.root, name, NULL);

  if (!g_file_test(path, G_FILE_TEST_EXISTS))
    g_assert_true(g_file_set_contents(path, "one\ntwo\n", -1, NULL));
  return path;
}

typedef struct {
  char *text;
  gsize length;
  char delimiter;
  GError *error;
  gboolean done;
} SocketResponse;

static inline void socket_response_read(GObject *source, GAsyncResult *result, gpointer data)
{
  SocketResponse *response = data;

  response->text =
      g_data_input_stream_read_upto_finish(G_DATA_INPUT_STREAM(source), result, &response->length, &response->error);
  if (!response->error) {
    int delimiter = g_data_input_stream_read_byte(G_DATA_INPUT_STREAM(source), NULL, &response->error);
    if (!response->error && delimiter != response->delimiter)
      g_set_error(&response->error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "unexpected socket response delimiter");
  }
  if (!response->text && response->length == 0 && !response->error)
    response->text = g_strdup("");
  response->done = TRUE;
}

static inline gboolean socket_response_done(gconstpointer data)
{
  return ((const SocketResponse *)data)->done;
}

static inline char *read_socket_line(GDataInputStream *input)
{
  SocketResponse response = { .delimiter = '\n' };
  g_data_input_stream_read_upto_async(input, "\n", 1, G_PRIORITY_DEFAULT, NULL, socket_response_read, &response);
  run_until(socket_response_done, &response);
  g_assert_true(response.done);
  g_assert_no_error(response.error);
  return response.text;
}

/* The open tabs' file names in order, "*" after temporary ones: "a.txt* b.txt". */
static inline char *tabs(void)
{
  GString *text = g_string_new(NULL);

  for (int i = 0; i < tab_count(&app); i++) {
    Tab *tab = tab_nth(&app, i);
    char *name = g_path_get_basename(tab->path);
    g_string_append_printf(text, "%s%s%s", i ? " " : "", name, tab->temporary ? "*" : "");
    g_free(name);
  }
  return g_string_free(text, FALSE);
}

static inline gboolean tabs_are(gconstpointer want)
{
  char *now = tabs();
  gboolean same = g_strcmp0(now, want) == 0;

  g_free(now);
  return same;
}

/* The tabs are want, once what closes or opens them has run (the main loop may be slow under load). */
static inline void assert_tabs(const char *want)
{
  char *now;

  run_until(tabs_are, want);
  now = tabs();
  g_assert_cmpstr(now, ==, want);
  g_free(now);
}

static inline void close_everything(void)
{
  close_all_tabs(&app);
  join_groups(&app);
  settle();
}

static inline gboolean current_loaded(gconstpointer data G_GNUC_UNUSED)
{
  Tab *tab = current_tab(&app);

  return !tab || tab->kind != TAB_EDITOR || !tab->view || !tab->view->loading;
}

/* The file just opened is read: under load it comes late, over the text and the cursor a test has set. */
static inline void wait_loaded(void)
{
  run_until(current_loaded, NULL);
  g_assert_true(current_loaded(NULL));
  settle();
}

static inline void open_kept(const char *name)
{
  char *path = file(name);

  open_file(&app, path);
  g_free(path);
  wait_loaded();
}

static inline gboolean loaded(gconstpointer tab)
{
  return !((const Tab *)tab)->view->loading;
}

static inline gboolean has_height(gconstpointer widget);

/* A folder not trusted: what was not run shows in the bar above the editors, each once; Not Now hides
 * it for the project; "Trust all folders" trusts every folder without asking; Trust Folder adds it to
 * the list. */
static inline GtkWidget *button_labeled(GtkWidget *root, const char *text);

static inline gboolean saved(gconstpointer tab)
{
  return !((const Tab *)tab)->modified;
}

G_GNUC_UNUSED static int runs; /* how often unless_unsaved() went on */

/* The question's box, or NULL (GtkAlertDialog shows a GtkMessageDialog). */
static inline GtkWidget *alert(void)
{
  GType type = g_type_from_name("GtkMessageDialog");
  GListModel *toplevels = gtk_window_get_toplevels();
  GtkWidget *found = NULL;

  for (guint i = 0; type && !found && i < g_list_model_get_n_items(toplevels); i++) {
    GtkWidget *window = g_list_model_get_item(toplevels, i);
    if (G_TYPE_CHECK_INSTANCE_TYPE(window, type) && gtk_widget_get_visible(window))
      found = window;
    g_object_unref(window);
  }
  return found;
}

static inline gboolean has_tab(gconstpointer path)
{
  return find_tab(&app, TAB_EDITOR, path) != NULL;
}

/* An editor's whole text (free it). */
static inline char *text_of(Tab *tab)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, FALSE);
}

/* A request on a tapi_1 connection, and its answer line. */
static inline char *tapi_ask(GSocketConnection *conn, GDataInputStream *input, const char *request)
{
  g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn)), request, strlen(request),
                                          NULL, NULL, NULL));
  return read_socket_line(input);
}

/* A tapi_1 connection (said hello: hello may be "hello tapi_1 <token>") and its answers. */
typedef struct {
  GSocketClient *client;
  GSocketConnection *conn;
  GDataInputStream *input;
} TapiConn;

static inline TapiConn tapi_connect(const char *hello)
{
  GSocketAddress *address = g_unix_socket_address_new(app.paths.socket);
  TapiConn c = { g_socket_client_new(), NULL, NULL };
  char *request = g_strdup_printf("%s\n", hello), *answer;

  c.conn = g_socket_client_connect(c.client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
  g_assert_nonnull(c.conn);
  c.input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(c.conn)));
  answer = tapi_ask(c.conn, c.input, request);
  g_assert_true(g_str_has_prefix(answer, "ok tapi_1 "));
  g_free(answer);
  g_free(request);
  g_object_unref(address);
  return c;
}

/* request's answer line (request without its line break). */
static inline char *tapi(TapiConn *c, const char *request)
{
  char *line = g_strconcat(request, "\n", NULL), *answer = tapi_ask(c->conn, c->input, line);

  g_free(line);
  return answer;
}

/* request must answer expected. */
static inline void tapi_expect(TapiConn *c, const char *request, const char *expected)
{
  char *answer = tapi(c, request);

  g_assert_cmpstr(answer, ==, expected);
  g_free(answer);
}

static inline void tapi_close(TapiConn *c)
{
  g_io_stream_close(G_IO_STREAM(c->conn), NULL, NULL);
  g_object_unref(c->input);
  g_object_unref(c->conn);
  g_object_unref(c->client);
}

static inline GtkWidget *focused_entry(void);

static inline gboolean entry_focused(gconstpointer data);

static inline gboolean shells_are(gconstpointer count);

/* The next event called name on a subscribed connection (the others before it are skipped). */
static inline char *next_event(GDataInputStream *input, const char *name)
{
  char *prefix = g_strdup_printf("{\"event\":\"%s\"", name);

  for (;;) {
    char *message = read_socket_line(input);
    if (g_str_has_prefix(message, prefix)) {
      g_free(prefix);
      return message;
    }
    g_free(message);
  }
}

/* The tab of a file opened by name. */
static inline Tab *named_tab(const char *name)
{
  char *path = file(name);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);

  g_free(path);
  return tab;
}

/* The group number of a file's tab. */
static inline int group_of(const char *name)
{
  return group_index(&app, tab_group(named_tab(name)));
}

/* A window's layout without its shares: "h(,g,v(,g,g))". */
static inline char *layout_shape(int window)
{
  char *layout = groups_layout(&app, window);
  GString *shape = g_string_new(NULL);

  for (const char *c = layout; c && *c; c++)
    if (!g_ascii_isdigit(*c))
      g_string_append_c(shape, *c);
  g_free(layout);
  return g_string_free(shape, FALSE);
}

static inline void assert_shape(const char *want)
{
  char *shape = layout_shape(0);

  g_assert_cmpstr(shape, ==, want);
  g_free(shape);
}

static inline gboolean groups_are(gconstpointer data)
{
  return group_count(&app) == GPOINTER_TO_INT(data);
}

/* The right-click menu shown on widget. */
static inline GtkPopoverMenu *shown_menu(GtkWidget *widget)
{
  GtkWidget *popover = NULL;

  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER_MENU(child))
      popover = child;
  g_assert_nonnull(popover);
  return GTK_POPOVER_MENU(popover);
}

/* The action of the item labelled label in the menu shown on widget, or NULL (free it). */
static inline char *menu_action(GtkWidget *widget, const char *label)
{
  GMenuModel *model = gtk_popover_menu_get_menu_model(shown_menu(widget));
  char *action = NULL;

  for (int s = 0; s < g_menu_model_get_n_items(model) && !action; s++) {
    GMenuModel *section = g_menu_model_get_item_link(model, s, G_MENU_LINK_SECTION);
    for (int i = 0; i < g_menu_model_get_n_items(section) && !action; i++) {
      char *text = NULL;
      if (g_menu_model_get_item_attribute(section, i, G_MENU_ATTRIBUTE_LABEL, "s", &text) && !g_strcmp0(text, label))
        g_menu_model_get_item_attribute(section, i, G_MENU_ATTRIBUTE_ACTION, "s", &action);
      g_free(text);
    }
    g_object_unref(section);
  }
  return action;
}

static inline gboolean menu_gone(gconstpointer widget)
{
  for (GtkWidget *child = gtk_widget_get_first_child((GtkWidget *)widget); child;
       child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER_MENU(child))
      return FALSE;
  return TRUE;
}

/* Chooses the item labelled label in the right-click menu shown on widget, as a click would. The item
 * runs once the menu has closed, in an idle: waited for (a fixed 20 ms was too short on a busy CI
 * machine). */
static inline void choose_menu_item(GtkWidget *widget, const char *label)
{
  char *action = menu_action(widget, label);

  g_assert_nonnull(action);
  g_assert_true(gtk_widget_activate_action(widget, action, NULL));
  g_free(action);
  gtk_popover_popdown(GTK_POPOVER(shown_menu(widget)));
  run_until(menu_gone, widget);
  g_assert_true(menu_gone(widget));
  settle();
}

static inline GtkWidget *focused_entry(void)
{
  GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(app.window));

  return focus ? gtk_widget_get_ancestor(focus, GTK_TYPE_SEARCH_ENTRY) : NULL;
}

static inline gboolean entry_focused(gconstpointer data G_GNUC_UNUSED)
{
  return focused_entry() != NULL;
}

/* The picker's first row's label, NULL when it has none. */
static inline const char *first_row_label(GtkListBox *list)
{
  GtkListBoxRow *row = gtk_list_box_get_row_at_index(list, 0);
  GtkWidget *label = row ? find_widget(GTK_WIDGET(row), GTK_TYPE_LABEL, NULL, NULL) : NULL;

  return label ? gtk_label_get_text(GTK_LABEL(label)) : NULL;
}

/* A fake program is a script: Windows runs no "#!" line, so there path.cmd runs it through the program on
 * that line, for what looks programs up by PATHEXT (GLib, Python's which() and subprocess); an sh still
 * finds the script itself. Nothing elsewhere. */
static inline void add_cmd(const char *path)
{
#ifdef G_OS_WIN32
  char **interpreter = win32_script_argv(path), *name = g_path_get_basename(path);
  GString *line = g_string_new("@");
  for (int i = 0; interpreter && interpreter[i]; i++)
    g_string_append_printf(line, "\"%s\" ", interpreter[i]);
  g_string_append_printf(line, "\"%%~dp0%s\" %%*\r\n", name);
  char *cmd = g_strconcat(path, ".cmd", NULL);
  g_assert_true(g_file_set_contents(cmd, line->str, -1, NULL));
  g_free(cmd);
  g_free(name);
  g_string_free(line, TRUE);
  g_strfreev(interpreter);
#else
  (void)path;
#endif
}

/* Whether GLib finds the program name in the folder bin: on Windows it looks in the system's folders before
 * PATH, so a fake curl in front of PATH still loses to System32's curl.exe. */
static inline gboolean found_in(const char *bin, const char *name)
{
  char *found = g_find_program_in_path(name);
  gboolean in = found && g_str_has_prefix(found, bin);

  g_free(found);
  return in;
}

/* Writes text to root/name, making its folders (mode: its permissions). */
static inline char *put(const char *root, const char *name, const char *text, int mode)
{
  return write_at(root, name, text, -1, mode);
}

static inline gboolean preview_rendered(gconstpointer buffer)
{
  return gtk_text_buffer_get_char_count((GtkTextBuffer *)buffer) > 0;
}

/* Opens a preview and waits for its text: it is rendered once the view has its width. */
static inline void open_preview_rendered(const char *path)
{
  open_preview(&app, path);
  GtkWidget *page = current_tab(&app)->page;
  GtkTextView *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(page)));
  run_until(preview_rendered, gtk_text_view_get_buffer(view));
  settle();
}

/* The window's shortcut whose trigger is trigger ("<Control>w"), run as its key would: whether it was handled. */
static inline gboolean press_shortcut(const char *trigger)
{
  GListModel *controllers = gtk_widget_observe_controllers(GTK_WIDGET(app.window));
  gboolean handled = FALSE, found = FALSE;

  for (guint i = 0; !found && i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    for (guint j = 0;
         GTK_IS_SHORTCUT_CONTROLLER(controller) && !found && j < g_list_model_get_n_items(G_LIST_MODEL(controller));
         j++) {
      GtkShortcut *shortcut = g_list_model_get_item(G_LIST_MODEL(controller), j);
      char *triggers = gtk_shortcut_trigger_to_string(gtk_shortcut_get_trigger(shortcut));
      char **each = g_strsplit(triggers, "|", -1);
      if (g_strv_contains((const char *const *)each, trigger)) {
        found = TRUE;
        handled = gtk_shortcut_action_activate(gtk_shortcut_get_action(shortcut), GTK_SHORTCUT_ACTION_EXCLUSIVE,
                                               GTK_WIDGET(app.window), gtk_shortcut_get_arguments(shortcut));
      }
      g_strfreev(each);
      g_free(triggers);
      g_object_unref(shortcut);
    }
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_true(found);
  return handled;
}

/* Listens on 127.0.0.1 alone: listening on every address asks Windows' firewall. */
static inline guint16 listen_loopback(GSocketListener *listener, GError **error)
{
  GSocketAddress *local = g_inet_socket_address_new_from_string("127.0.0.1", 0), *effective = NULL;
  guint16 port = 0;

  if (g_socket_listener_add_address(listener, local, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, NULL, &effective,
                                    error)) {
    port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective));
    g_object_unref(effective);
  }
  g_object_unref(local);
  return port;
}

/* The text in the preview's buffer from where needle starts. */
static inline GtkTextIter preview_find(GtkTextBuffer *buffer, const char *needle)
{
  GtkTextIter start, at;

  gtk_text_buffer_get_start_iter(buffer, &start);
  g_assert_true(gtk_text_iter_forward_search(&start, needle, 0, &at, NULL, NULL));
  return at;
}

static inline gboolean shells_are(gconstpointer n)
{
  return shell_count(&app) == GPOINTER_TO_INT(n);
}

static inline int count_of(GtkWidget *widget, GType type);

static inline gboolean has_height(gconstpointer widget)
{
  return gtk_widget_get_height(GTK_WIDGET(widget)) > 0;
}

/* The label under widget that shows text, or NULL. */
static inline GtkWidget *label_under(GtkWidget *widget, const char *text)
{
  if (GTK_IS_LABEL(widget) && g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), text) == 0)
    return widget;
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
    GtkWidget *found = label_under(child, text);
    if (found)
      return found;
  }
  return NULL;
}

/* The widgets of type under widget. */
static inline int count_of(GtkWidget *widget, GType type)
{
  int n = G_TYPE_CHECK_INSTANCE_TYPE(widget, type);

  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    n += count_of(child, type);
  return n;
}

/* The button under root whose label is text, or NULL. */
static inline GtkWidget *button_labeled(GtkWidget *root, const char *text)
{
  if (GTK_IS_BUTTON(root) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), text) == 0)
    return root;
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
    GtkWidget *found = button_labeled(child, text);
    if (found)
      return found;
  }
  return NULL;
}

/* Whether a label under root says text. */
static inline gboolean says(GtkWidget *root, const char *text)
{
  if (GTK_IS_LABEL(root) && g_strcmp0(gtk_label_get_text(GTK_LABEL(root)), text) == 0)
    return TRUE;
  for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child))
    if (says(child, text))
      return TRUE;
  return FALSE;
}

static inline GtkWindow *window_titled(const char *title)
{
  GtkWindow *found = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(gtk_window_get_toplevels()); i++) {
    GtkWindow *window = g_list_model_get_item(gtk_window_get_toplevels(), i);
    if (g_strcmp0(gtk_window_get_title(window), title) == 0)
      found = window;
    g_object_unref(window);
  }
  return found;
}

#ifdef G_OS_WIN32
/* What a window manager does, and Windows does not for a program that is not in front (the tests run on
 * a desktop of their own, or behind the user's windows): a window that shows takes the focus, and when
 * none of t-code's windows has it, the main window takes it back (as after a dialog closed). */
G_GNUC_UNUSED static GtkWindow *given; /* the window activate() was last called for, while it lives */

static inline void activate(GtkWindow *active)
{
  GListModel *toplevels = gtk_window_get_toplevels();

  for (guint i = 0; i < g_list_model_get_n_items(toplevels); i++) {
    GtkWindow *window = g_list_model_get_item(toplevels, i);
    if (window != active && gtk_widget_get_realized(GTK_WIDGET(window)) && gtk_window_is_active(window)) {
      HWND other = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(window)));
      SendMessageW(other, WM_KILLFOCUS, 0, 0);
      SendMessageW(other, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
    }
    g_object_unref(window);
  }
  HWND hwnd = gdk_win32_surface_get_handle(gtk_native_get_surface(GTK_NATIVE(active)));
  SendMessageW(hwnd, WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 0), 0);
  SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
  g_set_weak_pointer(&given, active);
}

static inline gboolean on_window_mapped(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n G_GNUC_UNUSED,
                                        const GValue *values, gpointer data G_GNUC_UNUSED)
{
  GObject *widget = g_value_get_object(&values[0]);

  if (GTK_IS_WINDOW(widget) && !gtk_window_is_active(GTK_WINDOW(widget)))
    activate(GTK_WINDOW(widget));
  return TRUE; /* stays */
}

static inline gboolean refocus(gpointer data G_GNUC_UNUSED)
{
  GListModel *toplevels = gtk_window_get_toplevels();
  static int none; /* turns in a row */
  gboolean any = FALSE;

  if (!app.window || app.closing || !gtk_widget_get_mapped(GTK_WIDGET(app.window)))
    return G_SOURCE_CONTINUE;
  for (guint i = 0; i < g_list_model_get_n_items(toplevels) && !any; i++) {
    GtkWindow *window = g_list_model_get_item(toplevels, i);
    any = gtk_widget_get_mapped(GTK_WIDGET(window)) && gtk_window_is_active(window);
    g_object_unref(window);
  }
  none = any ? 0 : none + 1;
  /* GTK says that a window just activated is active only later, on a busy machine much later: a shown one
   * keeps the focus meanwhile */
  if (none >= (given && given != app.window && gtk_widget_get_mapped(GTK_WIDGET(given)) ? 40 : 1))
    activate(app.window);
  return G_SOURCE_CONTINUE;
}
#endif

#ifndef G_OS_WIN32
/* What a window manager does, as Xvfb has none: a window that shows takes the focus, and when none of t-code's
 * windows has it (a dialog closed), the main window takes it back. */
G_GNUC_UNUSED static GtkWindow *shown; /* the window that showed last, until it has the focus */

static inline gboolean on_window_shown(GSignalInvocationHint *hint G_GNUC_UNUSED, guint n G_GNUC_UNUSED,
                                       const GValue *values, gpointer data G_GNUC_UNUSED)
{
  GObject *widget = g_value_get_object(&values[0]);

  if (GTK_IS_WINDOW(widget))
    g_set_weak_pointer(&shown, GTK_WINDOW(widget));
  return TRUE; /* stays */
}

static inline gboolean manage_focus(gpointer data G_GNUC_UNUSED)
{
  GListModel *toplevels = gtk_window_get_toplevels();
  gboolean any = FALSE;

  if (!app.window || app.closing || !gtk_widget_get_mapped(GTK_WIDGET(app.window)))
    return G_SOURCE_CONTINUE;
  if (shown && (gtk_window_is_active(shown) || !gtk_widget_get_mapped(GTK_WIDGET(shown))))
    g_clear_weak_pointer(&shown);
  for (guint i = 0; i < g_list_model_get_n_items(toplevels) && !any; i++) {
    GtkWindow *window = g_list_model_get_item(toplevels, i);
    any = gtk_widget_get_mapped(GTK_WIDGET(window)) && gtk_window_is_active(window);
    g_object_unref(window);
  }
  if (shown || !any)
    gtk_window_present(shown ? shown : app.window);
  return G_SOURCE_CONTINUE;
}
#endif

static inline void on_activate(GApplication *gapp, gpointer data G_GNUC_UNUSED)
{
  int *status = g_object_get_data(G_OBJECT(gapp), "status");

  build_window(&app, GTK_APPLICATION(gapp));
  app.settings.check_updates = FALSE; /* the tests must not ask GitHub for new releases */
  settle();
#ifdef G_OS_WIN32
  g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0, on_window_mapped, NULL, NULL);
  g_timeout_add(50, refocus, NULL);
#else
  if (xvfb) {
    g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0, on_window_shown, NULL, NULL);
    g_timeout_add(20, manage_focus, NULL);
  }
#endif
  *status = g_test_run();
  app.closing = TRUE;
  gtk_window_destroy(app.window);
}

/* A test program's main: add_tests adds its tests. */
static inline int window_tests(int argc, char **argv, void (*add_tests)(void))
{
  char *home = g_dir_make_tmp("t-code-window-XXXXXX", NULL);
  char *config = g_build_filename(home, "config", NULL);
  GtkApplication *gapp;
  int status = 0;

  char *cache = g_build_filename(home, "cache", NULL);

  g_setenv("XDG_CONFIG_HOME", config, TRUE); /* not the real session.ini */
  g_setenv("TCODE_TESTING", "1", TRUE);      /* the registry takes file:// repositories */
  g_setenv("XDG_CACHE_HOME", cache, TRUE);   /* nor the real recovery journals */
  g_free(cache);
#ifndef G_OS_WIN32
  g_setenv("SHELL", "/bin/sh", TRUE); /* nor the user's shell: what its start-up files do may take seconds */
  g_unsetenv("ENV");
#endif
  start_display();
  gtk_test_init(&argc, &argv, NULL);
#ifdef G_OS_WIN32
  win32_job_init();            /* as t-code does: what GLib's spawn helper started stays in reach */
  win32_path_add_unix_tools(); /* and a git with Windows' paths */
  g_unsetenv("SHELL");         /* MSYS2's, which reports no folder: started from Windows, t-code has none */
#endif
  ignore_gtk_noise();
  app.project.root = g_build_filename(home, "project", NULL);
  app.settings.font_scale = 1;
  app.settings.preview_scale = 1.0;
  app.settings.html_preview_scale = 1.0;
  g_mkdir_with_parents(app.project.root, 0755);
  char *session = g_build_filename(config, "t-code", "session.ini", NULL), *dir = g_path_get_dirname(session);
  g_mkdir_with_parents(dir, 0700);
  g_assert_true(g_file_set_contents(session, "[settings]\nminimap=false\n", -1, NULL)); /* before 0.3 */
  g_free(dir);
  g_free(session);
  /* Word Count in the user's plugins folder, as Browse installs it (plugins/builtin is not loaded) */
  char *user_plugins = g_build_filename(config, "t-code", "plugins", NULL);
  const char *copy[] = { "cp", "-r", "plugins/builtin/word-count", user_plugins, NULL };
  g_mkdir_with_parents(user_plugins, 0700);
  g_assert_true(g_spawn_sync(NULL, (char **)copy, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(user_plugins);
  session_load_settings(&app);
  app.settings.autosave = FALSE; /* edits stay unsaved for the test to see */

  add_tests();

  gapp = gtk_application_new("io.github.suacayipkisi.tcode.test", G_APPLICATION_NON_UNIQUE);
  g_object_set_data(G_OBJECT(gapp), "status", &status);
  g_signal_connect(gapp, "activate", G_CALLBACK(on_activate), NULL);
  g_application_run(G_APPLICATION(gapp), 1, argv);
  g_object_unref(gapp);
  stop_socket(&app);
  remove_temp_dir(&app);
  files_delete(home, NULL);
  stop_display();
  g_free(config);
  g_free(home);
  return status;
}
