#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: the window's parts: panels, docks and their drop markers, the menu and search bars, dividers, icons,
 * terminals
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

/* widget's key controllers (unref the array). */
static GPtrArray *key_controllers(GtkWidget *widget)
{
  GListModel *controllers = gtk_widget_observe_controllers(widget);
  GPtrArray *found = g_ptr_array_new();

  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
      g_ptr_array_add(found, controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  return found;
}

/* "_frames start" / "_frames stop" (internal): the window's frames while recording, the main thread's
 * time per frame, the intervals between frames that follow each other, a key press to its frame. */
static void test_frames(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  GtkWidget *window = GTK_WIDGET(app.window);
  GPtrArray *before = key_controllers(window), *after;
  GtkEventController *keys = NULL;
  gboolean handled = TRUE;
  char *answer, **fields;

  answer = tapi(&c, "_frames stop");
  g_assert_true(g_str_has_prefix(answer, "error failed "));
  g_free(answer);
  answer = tapi(&c, "_frames go");
  g_assert_true(g_str_has_prefix(answer, "error bad-argument "));
  g_free(answer);

  tapi_expect(&c, "_frames start", "ok");
  after = key_controllers(window);
  g_assert_cmpuint(after->len, ==, before->len + 1);
  for (guint i = 0; i < after->len && !keys; i++)
    if (!g_ptr_array_find(before, after->pdata[i], NULL))
      keys = after->pdata[i];
  g_assert_nonnull(keys);
  g_ptr_array_unref(after);
  g_signal_emit_by_name(keys, "key-pressed", GDK_KEY_a, 38, 0, &handled);
  g_assert_false(handled); /* only watched: the key still reaches the editor */
  /* Broadway paints no frames without a browser: the frame clock's phases are given by hand, 2 ms each,
   * 3 ms apart; the last one long after, not counted as an interval */
  GdkFrameClock *clock = gtk_widget_get_frame_clock(window);
  for (int i = 0; i < 10; i++) {
    if (i == 9)
      g_usleep(150 * 1000);
    g_signal_emit_by_name(clock, "before-paint");
    g_usleep(2000);
    g_signal_emit_by_name(clock, "after-paint");
    g_usleep(1000);
  }
  answer = tapi(&c, "_frames stop");
  g_assert_true(g_str_has_prefix(answer, "ok frames="));
  fields = g_strsplit(answer + 3, " ", -1);
  g_assert_cmpuint(g_strv_length(fields), ==, 15); /* three counts, four numbers each */
  g_assert_true(g_str_has_prefix(fields[1], "work_p50="));
  g_assert_nonnull(strchr(fields[1], '.')); /* milliseconds with a point, whatever the locale */
  g_assert_cmpstr(fields[0], ==, "frames=10");
  g_assert_cmpfloat(g_ascii_strtod(strchr(fields[1], '=') + 1, NULL), >=, 2.0);
  g_assert_cmpstr(fields[5], ==, "intervals=8");
  g_assert_cmpfloat(g_ascii_strtod(strchr(fields[6], '=') + 1, NULL), >=, 3.0);
  g_assert_cmpfloat(g_ascii_strtod(strchr(fields[9], '=') + 1, NULL), <, 100.0);
  g_assert_cmpstr(fields[10], ==, "keys=1");
  g_assert_true(g_str_has_prefix(fields[14], "key_max="));
  g_strfreev(fields);
  g_free(answer);
  after = key_controllers(window); /* its key controller went with it */
  g_assert_cmpuint(after->len, ==, before->len);
  g_ptr_array_unref(after);
  g_ptr_array_unref(before);

  answer = tapi(&c, "_frames stop"); /* once: the numbers went with the recording */
  g_assert_true(g_str_has_prefix(answer, "error failed "));
  g_free(answer);
  tapi_close(&c);
}

static void many_rows(App *t, const char *text G_GNUC_UNUSED, guint generation)
{
  for (int i = 0; i < 80; i++) {
    char *label = g_strdup_printf("row %d", i);
    picker_add(t, generation, label, NULL, label);
    g_free(label);
  }
}

static void no_choice(App *t G_GNUC_UNUSED, const char *payload G_GNUC_UNUSED)
{
}

/* A key pressed in the picker, whichever of its widgets listens. */
static void picker_key(GtkWidget *widget, guint key)
{
  gboolean handled = FALSE;

  for (; widget && !handled; widget = gtk_widget_get_parent(widget)) {
    GListModel *controllers = gtk_widget_observe_controllers(widget);
    for (guint i = 0; i < g_list_model_get_n_items(controllers) && !handled; i++) {
      GObject *controller = g_list_model_get_item(controllers, i);
      if (GTK_IS_EVENT_CONTROLLER_KEY(controller))
        g_signal_emit_by_name(controller, "key-pressed", key, 0, 0, &handled);
      g_object_unref(controller);
    }
    g_object_unref(controllers);
  }
  g_assert_true(handled);
}

/* Whether the picked row of list is wholly in the part scrolled to (without a browser Broadway draws no frames,
 * so where the row was drawn last tells nothing). */
static gboolean picked_row_shows(GtkListBox *list, GtkAdjustment *scroll)
{
  GtkWidget *row = GTK_WIDGET(gtk_list_box_get_selected_row(list));
  double top = gtk_adjustment_get_value(scroll);
  graphene_rect_t at;

  g_assert_nonnull(row);
  g_assert_true(gtk_widget_compute_bounds(row, GTK_WIDGET(list), &at));
  g_test_message("row at %.0f + %.0f, scrolled to %.0f, %.0f show", at.origin.y, at.size.height, top,
                 gtk_adjustment_get_page_size(scroll));
  return at.origin.y >= top && at.origin.y + at.size.height <= top + gtk_adjustment_get_page_size(scroll);
}

/* Whether the list (data) has its rows' places and its height. */
static gboolean list_laid_out(gconstpointer data)
{
  GtkWidget *list = (GtkWidget *)data, *row = gtk_widget_get_last_child(list);

  return row && gtk_widget_get_height(row) > 0 && gtk_widget_get_height(gtk_widget_get_parent(list)) > 0;
}

/* The picker's list (the command palette, Go to File) scrolls with the row Up / Down / Page Down pick, and
 * starts at its top again when the text changes. */
static void test_picker_scrolls(void)
{
  GtkWidget *entry, *results;
  GtkListBox *list;

  picker_open(&app, "Rows", many_rows, no_choice);
  run_until(entry_focused, NULL);
  entry = focused_entry();
  results = find_widget(GTK_WIDGET(app.window), G_TYPE_NONE, NULL, "tcode-picker-list");
  list = GTK_LIST_BOX(find_widget(results, GTK_TYPE_LIST_BOX, NULL, NULL));
  GtkAdjustment *at = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(gtk_widget_get_parent(GTK_WIDGET(list))));
  run_until(list_laid_out, list);
  g_assert_true(picked_row_shows(list, at));
  for (int i = 0; i < 40; i++)
    picker_key(entry, GDK_KEY_Down);
  run_for(100);
  g_assert_cmpint(gtk_list_box_row_get_index(gtk_list_box_get_selected_row(list)), ==, 40);
  g_assert_true(picked_row_shows(list, at));
  for (int i = 0; i < 4; i++)
    picker_key(entry, GDK_KEY_Page_Down);
  run_for(100);
  g_assert_cmpint(gtk_list_box_row_get_index(gtk_list_box_get_selected_row(list)), ==, 79);
  g_assert_true(picked_row_shows(list, at));
  for (int i = 0; i < 70; i++)
    picker_key(entry, GDK_KEY_Up);
  run_for(100);
  g_assert_true(picked_row_shows(list, at));
  g_assert_cmpfloat(gtk_adjustment_get_value(at), >, 0);

  gtk_editable_set_text(GTK_EDITABLE(entry), "row");
  run_for(400); /* the search entry waits a moment before it searches */
  g_assert_cmpint(gtk_list_box_row_get_index(gtk_list_box_get_selected_row(list)), ==, 0);
  g_assert_cmpfloat(gtk_adjustment_get_value(at), ==, 0);
  g_signal_emit_by_name(entry, "stop-search");
}

/* A terminal that closes by itself leaves the keyboard in the editor; when it had the keyboard, the terminal
 * that comes up gets it. */
static void test_terminal_keeps_focus(void)
{
  TapiConn c = tapi_connect("hello tapi_1");
  int before = shell_count(&app);

  open_kept("focus.txt");
  for (int in_editor = 1; in_editor >= 0; in_editor--) {
    char *answer = tapi(&c, "terminal-open Echo -- cat"), *request;
    GtkWidget *text = GTK_WIDGET(current_tab(&app)->source);

    g_assert_true(g_str_has_prefix(answer, "ok "));
    run_for(100);
    gtk_widget_grab_focus(in_editor ? text : GTK_WIDGET(shell_at(&app, before)));
    request = g_strdup_printf("terminal-close %s", answer + 3);
    tapi_expect(&c, request, "ok");
    run_for(100);
    g_assert_cmpint(shell_count(&app), ==, before);
    g_assert_true(gtk_widget_has_focus(in_editor ? text : GTK_WIDGET(current_shell(&app))));
    g_free(request);
    g_free(answer);
  }

  /* it had the keyboard, and the user went to the editor right after it closed */
  VteTerminal *term = open_shell(&app, NULL);
  GtkWidget *text = GTK_WIDGET(current_tab(&app)->source);
  run_for(100);
  g_assert_true(gtk_widget_has_focus(GTK_WIDGET(term)));
  close_shell_tab(&app, term);
  gtk_widget_grab_focus(text);
  run_for(100);
  g_assert_true(gtk_widget_has_focus(text));

  tapi_close(&c);
  close_everything();
}

/* The drop markers: the cross over a group (its side squares only when the group has room), the edge
 * squares, and the space each would give the tab. */
static void test_drop_markers(void)
{
  graphene_rect_t group = GRAPHENE_RECT_INIT(0, 0, 400, 300), area = GRAPHENE_RECT_INIT(0, 0, 800, 600), out;
  graphene_rect_t small = GRAPHENE_RECT_INIT(0, 0, 100, 100);
  DropMarkers markers;

  drop_markers_place(&markers, &group, &area, TRUE, TRUE);
  g_assert_cmpint(drop_marker_at(&markers, 200, 150), ==, DROP_CENTER);
  g_assert_cmpint(drop_marker_at(&markers, 200 - 42, 150), ==, DROP_LEFT);
  g_assert_cmpint(drop_marker_at(&markers, 200 + 42, 150), ==, DROP_RIGHT);
  g_assert_cmpint(drop_marker_at(&markers, 200, 150 - 42), ==, DROP_TOP);
  g_assert_cmpint(drop_marker_at(&markers, 200, 150 + 42), ==, DROP_BOTTOM);
  g_assert_cmpint(drop_marker_at(&markers, 10 + 18, 300), ==, DROP_EDGE_LEFT);
  g_assert_cmpint(drop_marker_at(&markers, 400, 600 - 10 - 18), ==, DROP_EDGE_BOTTOM);
  g_assert_cmpint(drop_marker_at(&markers, 5, 5), ==, DROP_NONE);
  drop_zone_preview(DROP_RIGHT, &group, &area, &out);
  g_assert_true(graphene_rect_equal(&out, &GRAPHENE_RECT_INIT(200, 0, 200, 300)));
  drop_zone_preview(DROP_EDGE_BOTTOM, &group, &area, &out);
  g_assert_cmpfloat_with_epsilon(out.origin.y, 400, 0.01);
  g_assert_cmpfloat_with_epsilon(out.size.height, 200, 0.01);

  drop_markers_place(&markers, &small, &area, TRUE, FALSE); /* no room for the sides, no edges */
  g_assert_true(markers.shown[DROP_CENTER]);
  g_assert_false(markers.shown[DROP_LEFT]);
  g_assert_false(markers.shown[DROP_EDGE_LEFT]);
  drop_markers_place(&markers, &group, &area, FALSE, TRUE); /* the group's only tab: nothing to split off */
  g_assert_false(markers.shown[DROP_RIGHT]);
  g_assert_true(markers.shown[DROP_EDGE_RIGHT]);
}

/* A group laid out with room for the markers' cross. */
static gboolean has_room(gconstpointer widget)
{
  return gtk_widget_get_width((GtkWidget *)widget) > 150 && gtk_widget_get_height((GtkWidget *)widget) > 150;
}

/* A tab dropped on a marker: on a side square it gets a new group there; its own group's sides do not
 * show while it is that group's only tab. */
static void test_drop_split(void)
{
  GtkWidget *view = app.editors.view;
  graphene_rect_t room;
  double x, y;

  gtk_widget_set_size_request(view, 600, 400); /* the tests before may leave the side panels wide */
  open_kept("d1.txt");
  open_kept("d2.txt");
  run_until(has_room, tab_group_widget(window_first_group(&app, 0)));
  g_assert_true(gtk_widget_compute_bounds(tab_group_widget(window_first_group(&app, 0)), view, &room));
  g_assert_cmpint(drop_view_hover(view, named_tab("d2.txt"), room.origin.x + room.size.width / 2,
                                  room.origin.y + room.size.height / 2),
                  ==, DROP_CENTER);
  g_assert_true(drop_view_marker(view, DROP_RIGHT, &x, &y));
  g_assert_cmpint(drop_view_hover(view, named_tab("d2.txt"), x, y), ==, DROP_RIGHT);
  g_assert_true(drop_view_drop(view, named_tab("d2.txt"), x, y));
  run_for(50);
  g_assert_cmpint(group_count(&app), ==, 2);
  assert_shape("h(,g,g)");
  g_assert_cmpint(group_of("d2.txt"), ==, 1);
  g_assert_true(current_tab(&app) == named_tab("d2.txt"));

  GtkNotebook *side = tab_group(named_tab("d2.txt"));
  run_until(has_room, tab_group_widget(side));
  g_assert_true(gtk_widget_compute_bounds(tab_group_widget(side), view, &room));
  drop_view_hover(view, named_tab("d2.txt"), room.origin.x + room.size.width / 2, room.origin.y + room.size.height / 2);
  g_assert_false(drop_view_marker(view, DROP_LEFT, &x, &y)); /* alone in its group */
  g_assert_true(drop_view_marker(view, DROP_CENTER, &x, &y));
  drop_view_leave(view);
  /* not on a marker (nor a strip): nothing happens */
  g_assert_false(drop_view_drop(view, named_tab("d1.txt"), room.origin.x + room.size.width * 0.75,
                                room.origin.y + room.size.height - 15));
  g_assert_cmpint(group_count(&app), ==, 2);

  /* d1 dropped on the middle of d2's group joins it; its own group goes */
  g_assert_true(drop_view_drop(view, named_tab("d1.txt"), room.origin.x + room.size.width / 2,
                               room.origin.y + room.size.height / 2));
  run_until(groups_are, GINT_TO_POINTER(1));
  g_assert_cmpint(gtk_notebook_get_n_pages(window_first_group(&app, 0)), ==, 2);
  gtk_widget_set_size_request(view, -1, -1);
  close_everything();
}

/* The search bar has been laid out at the width it asks for now: a width it wanted earlier can still be
 * its allocation for a frame or two after the window's size settles. */
static gboolean search_bar_settled(gconstpointer bar)
{
  int natural = 0;

  gtk_widget_measure(GTK_WIDGET(bar), GTK_ORIENTATION_HORIZONTAL, -1, NULL, &natural, NULL, NULL);
  return gtk_widget_get_mapped(GTK_WIDGET(bar)) && gtk_widget_get_width(GTK_WIDGET(bar)) > 0 &&
         gtk_widget_get_width(GTK_WIDGET(bar)) <= natural;
}

/* The title bar's search, a third of the window wide, opens Go to File as its own dropdown; '#' first
 * finds commands, and Ctrl+Shift+P opens it with "# " typed. Enter on a command runs it. With the bar
 * off, the same picker opens over the window's content. */
static void test_search_bar(void)
{
  GtkWidget *entry, *bar = app.layout.search_bar, *popover = NULL;
  GtkListBox *list;
  GListModel *controllers = gtk_widget_observe_controllers(bar);
  GtkEventController *click = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !click; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller))
      click = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  for (GtkWidget *child = gtk_widget_get_first_child(bar); child; child = gtk_widget_get_next_sibling(child))
    if (GTK_IS_POPOVER(child))
      popover = child;

  /* the bar is the picker's entry, empty, a third of the window wide */
  run_for(100); /* its size after the window's */
  run_until(search_bar_settled, bar);
  g_assert_true(gtk_widget_get_visible(bar));
  entry = find_widget(bar, GTK_TYPE_SEARCH_ENTRY, NULL, NULL);
  g_assert_nonnull(entry);
  g_assert_nonnull(popover);
  g_assert_nonnull(click);
  list = GTK_LIST_BOX(find_widget(popover, GTK_TYPE_LIST_BOX, NULL, NULL));
  g_assert_nonnull(list);
  int width = gtk_widget_get_width(GTK_WIDGET(app.window)), bar_width = gtk_widget_get_width(bar);
  g_assert_cmpint(bar_width, <=, width / 3); /* a third at most, its border included */
  g_assert_cmpint(bar_width, >=, 160 - 2);   /* (the width here is without it) */
  /* only its natural width follows the window: its minimum stays small, so the window's does not grow
   * with it and the window can still be tiled to half the screen */
  int bar_min = 0, bar_natural = 0;
  gtk_widget_measure(bar, GTK_ORIENTATION_HORIZONTAL, -1, &bar_min, &bar_natural, NULL, NULL);
  g_assert_cmpint(bar_min, <=, 160 + 2); /* its border included */
  g_assert_cmpint(bar_natural, >=, bar_width);
  graphene_rect_t box, menus;
  g_assert_true(gtk_widget_compute_bounds(bar, GTK_WIDGET(app.window), &box));
  g_assert_true(gtk_widget_compute_bounds(app.layout.menu_bar, GTK_WIDGET(app.window), &menus));
  g_assert_cmpfloat(box.origin.x, >=, menus.origin.x + menus.size.width); /* beside the menus */
  g_assert_true(gtk_widget_compute_bounds(app.layout.side_buttons[0], GTK_WIDGET(app.window), &menus));
  g_assert_cmpfloat(box.origin.x + box.size.width, <=, menus.origin.x); /* and the buttons */

  /* a click: Go to File, typed into the bar, the results dropping down from it as wide as it */
  g_signal_emit_by_name(click, "pressed", 1, 10.0, 10.0);
  run_for(100);
  g_assert_true(focused_entry() == entry);
  g_assert_true(gtk_widget_get_visible(popover));
  g_assert_true(gtk_widget_has_css_class(bar, "open"));
  g_assert_cmpint(gtk_widget_get_width(gtk_popover_get_child(GTK_POPOVER(popover))), ==, bar_width - 8);
  g_signal_emit_by_name(entry, "stop-search");
  run_for(50);
  g_assert_false(gtk_widget_get_visible(popover));
  g_assert_false(gtk_widget_has_css_class(bar, "open"));

  /* a click anywhere else in the window closes it; one on the bar does not */
  GtkEventController *window_click = NULL;
  controllers = gtk_widget_observe_controllers(GTK_WIDGET(app.window));
  for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller) &&
        gtk_event_controller_get_propagation_phase(GTK_EVENT_CONTROLLER(controller)) == GTK_PHASE_CAPTURE &&
        gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(controller)) == 0)
      window_click = GTK_EVENT_CONTROLLER(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(window_click);
  graphene_point_t in_bar;
  g_assert_true(gtk_widget_compute_point(bar, GTK_WIDGET(app.window), &GRAPHENE_POINT_INIT(10, 10), &in_bar));
  run_command(&app, "Go to File…");
  run_for(50);
  g_signal_emit_by_name(window_click, "pressed", 1, (double)in_bar.x, (double)in_bar.y);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(popover));
  g_signal_emit_by_name(window_click, "pressed", 1, (double)width / 2, 400.0); /* the editors */
  run_for(50);
  g_assert_false(gtk_widget_get_visible(popover));
  g_assert_false(gtk_widget_has_css_class(bar, "open"));

  /* the bar off: the picker over the content, with its own entry */
  app.settings.search_bar = FALSE;
  apply_interface(&app);
  run_command(&app, "Go to File…");
  run_for(50);
  g_assert_false(gtk_widget_is_ancestor(focused_entry(), bar));
  g_assert_true(gtk_widget_get_ancestor(GTK_WIDGET(list), GTK_TYPE_POPOVER) == NULL);
  g_signal_emit_by_name(focused_entry(), "stop-search");
  run_for(50);
  app.settings.search_bar = TRUE;
  apply_interface(&app);
  run_for(50);
  g_assert_true(gtk_widget_is_ancestor(entry, bar));

  run_command(&app, "Command Palette…");
  run_for(50);
  entry = focused_entry();
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "# ");
  g_assert_cmpint(gtk_editable_get_position(GTK_EDITABLE(entry)), ==, 2); /* typing goes after it */
  g_assert_cmpstr(first_row_label(list), ==, "Save");                     /* the table's order */

  gtk_editable_set_text(GTK_EDITABLE(entry), "#toggle line comment");
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_cmpstr(first_row_label(list), ==, "Toggle Line Comment");
  gtk_editable_set_text(GTK_EDITABLE(entry), "# toggle line comment"); /* spaces after '#' are not searched */
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_cmpstr(first_row_label(list), ==, "Toggle Line Comment");

  gtk_editable_set_text(GTK_EDITABLE(entry), "toggle line comment"); /* without '#': files, none of them */
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_null(first_row_label(list));

  gtk_editable_set_text(GTK_EDITABLE(entry), "#Command Palette");
  g_signal_emit_by_name(entry, "search-changed");
  run_for(50);
  g_assert_cmpstr(first_row_label(list), ==, "Command Palette…");
  g_signal_emit_by_name(entry, "activate"); /* runs it: the palette opens again, "# " typed */
  run_for(50);
  entry = focused_entry();
  g_assert_nonnull(entry);
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "# ");
  g_signal_emit_by_name(entry, "stop-search");
  run_for(50);
}

/* One page fades into the next; a page asked for while the card is hidden is the one it opens with. */
static void test_panel_fades(void)
{
  Dock *dock = panel_dock(&app, "outline");
  gboolean shown = panel_shown(&app, "outline");

  g_assert_nonnull(dock);
  g_assert_cmpint(gtk_stack_get_transition_type(dock->stack), ==, GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  g_assert_cmpuint(gtk_stack_get_transition_duration(dock->stack), ==, PANEL_FADE_MS);
  hide_dock(dock);
  g_assert_cmpfloat(gtk_widget_get_opacity(dock->card), ==, 1); /* hidden in the middle of a fade or not */
  show_sidebar_page(&app, "outline");
  g_assert_true(panel_shown(&app, "outline"));
  g_assert_false(gtk_stack_get_transition_running(dock->stack));
  if (!shown)
    hide_dock(dock);
}

/* The Panels menu's action of page. */
static GAction *panel_action(const char *page)
{
  char *name = g_strconcat("panel-", page, NULL);
  GAction *action = g_action_map_lookup_action(G_ACTION_MAP(app.window), name);

  g_free(name);
  return action;
}

/* Whether the Panels menu checks page (turned on). */
static gboolean menu_checked(const char *action)
{
  GVariant *state = g_action_get_state(g_action_map_lookup_action(G_ACTION_MAP(app.window), action));
  gboolean on = g_variant_get_boolean(state);

  g_variant_unref(state);
  return on;
}

/* The Panels menu's checks follow in an idle: waited for (a fixed 50 ms was too short under ASan). */
static gboolean action_on(gconstpointer action)
{
  return menu_checked(action);
}

static gboolean action_off(gconstpointer action)
{
  return !menu_checked(action);
}

/* A panel's View command: hides it when it shows, else brings it from wherever it is. */
static void click_panel(const char *page)
{
  toggle_panel(&app, page);
  run_for(50);
}

static gboolean button_on(const char *page)
{
  return panel_shown(&app, page);
}

/* The interface uses t-code's own icons (assets/icons/ui, built in): the panels' tabs, the status
 * bar, the window controls GTK makes, whose theme icons titlebar.c swaps, and t-code's icon left of
 * the menus. */
static gboolean controls_owned(gconstpointer data G_GNUC_UNUSED)
{
  GtkWidget *close = find_widget(GTK_WIDGET(app.window), GTK_TYPE_BUTTON, NULL, "close");
  GtkWidget *image = close ? find_widget(close, GTK_TYPE_IMAGE, NULL, NULL) : NULL;

  return image && g_strcmp0(gtk_image_get_icon_name(GTK_IMAGE(image)), "tcode-window-close-symbolic") == 0;
}

/* How many docks a side has. */
static int dock_count(int side)
{
  GPtrArray *docks = side_docks(&app, side);
  int n = (int)docks->len;

  g_ptr_array_unref(docks);
  return n;
}

/* A side's tree as session.ini keeps it, without the shares: "v(,d,d)". */
static char *dock_shape(GKeyFile *kf, const char *side)
{
  char key[32], *layout, *shape;
  GString *out = g_string_new(NULL);

  g_snprintf(key, sizeof(key), "docks-%s", side);
  layout = g_key_file_get_string(kf, "window", key, NULL);
  for (const char *c = layout; c && *c; c++)
    if (!g_ascii_isdigit(*c))
      g_string_append_c(out, *c);
  g_free(layout);
  shape = g_string_free(out, FALSE);
  return shape;
}

static void assert_dock_shape(GKeyFile *kf, const char *side, const char *want)
{
  char *shape = dock_shape(kf, side);

  g_assert_cmpstr(shape, ==, want);
  g_free(shape);
}

/* The left side has count docks (an empty one goes in an idle, late on a busy computer). */
static gboolean left_docks(gconstpointer count)
{
  return dock_count(0) == GPOINTER_TO_INT(count);
}

/* Any number of docks on a side, split either way; a dock goes with its last panel, and session.ini
 * keeps the trees (an older one's twelve numbered docks are read too). */
static void test_dock_tree(void)
{
  GKeyFile *kf = g_key_file_new(), *old = g_key_file_new();
  char **names;

  reset_panel_layout(&app);
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(1));
  g_assert_cmpint(dock_count(0), ==, 1);
  move_panel_beside(&app, "search", side_first_dock(&app, 0), SPLIT_DOWN);
  move_panel_beside(&app, "run", panel_dock(&app, "search"), SPLIT_RIGHT);
  move_panel_edge(&app, "problems", 0); /* from the bottom to a new dock at the end of the left side */
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(4));
  g_assert_cmpint(dock_count(0), ==, 4);
  g_assert_cmpint(panel_side(&app, "problems"), ==, 0);
  docks_save(&app, kf);
  assert_dock_shape(kf, "left", "v(,v(,d,h(,d,d)),d)");
  names = g_key_file_get_string_list(kf, "window", "dock-left-0", NULL, NULL);
  char *joined = g_strjoinv(";", names);
  g_assert_cmpstr(joined, ==, "files;scm;plugins");
  g_free(joined);
  g_strfreev(names);

  /* its dock's only panel: nothing to split off; moved away, its dock goes */
  move_panel_beside(&app, "run", panel_dock(&app, "run"), SPLIT_UP);
  g_assert_cmpint(dock_count(0), ==, 4);
  move_panel_to_side(&app, "problems", 1);
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(3));
  g_assert_cmpint(dock_count(0), ==, 3);
  g_assert_cmpint(dock_count(1), ==, 1);

  /* the session puts the trees back */
  docks_save(&app, kf);
  reset_panel_layout(&app);
  run_for(50);
  run_until(left_docks, GINT_TO_POINTER(1));
  g_assert_cmpint(dock_count(0), ==, 1);
  GtkWidget *held = g_object_ref(side_first_dock(&app, 0)->card); /* outlives the tree it leaves (a11y may) */
  docks_restore(&app, kf);
  run_for(50); /* the queued prune leaves it alone */
  run_until(left_docks, GINT_TO_POINTER(3));
  g_object_unref(held);
  g_assert_cmpint(dock_count(0), ==, 3);
  g_assert_true(panel_dock(&app, "run") != panel_dock(&app, "search"));
  g_assert_cmpint(panel_side(&app, "search"), ==, 0);
  g_assert_true(panel_dock(&app, "files") == side_first_dock(&app, 0));

  /* an older session.ini: twelve numbered docks, a chain on each side */
  g_key_file_set_integer(old, "window", "dock-layout", 12);
  g_key_file_set_integer(old, "window", "dock-files", 0);
  g_key_file_set_integer(old, "window", "dock-scm", 1);
  g_key_file_set_integer(old, "window", "dock-shell", 4);
  g_key_file_set_integer(old, "window", "dock-debug", 5);
  g_key_file_set_integer(old, "window", "dock-outline", 8);
  g_key_file_set_string_list(old, "window", "panel-order",
                             (const char *const[]){ "files", "scm", "shell", "debug", "outline" }, 5);
  docks_restore(&app, old);
  run_for(50);
  g_assert_cmpint(dock_count(0), ==, 2); /* files (with the panels it did not name), scm */
  g_assert_cmpint(dock_count(1), ==, 2);
  g_assert_cmpint(dock_count(2), ==, 1);
  g_assert_true(panel_dock(&app, "scm") != panel_dock(&app, "files"));
  g_assert_cmpint(panel_side(&app, "search"), ==, 0);
  g_assert_cmpint(panel_side(&app, "hierarchy"), ==, 2);

  reset_panel_layout(&app);
  run_for(50);
  g_key_file_free(kf);
  g_key_file_free(old);
}

/* Room for the edge squares (dropzone.c: twice the cross's). */
static gboolean roomy(gconstpointer widget)
{
  return gtk_widget_get_width((GtkWidget *)widget) >= 300 && gtk_widget_get_height((GtkWidget *)widget) >= 300;
}

static gboolean is_mapped(gconstpointer widget)
{
  return gtk_widget_get_mapped((GtkWidget *)widget);
}

/* A panel icon dragged over the window: the cross over a dock splits it (or adds the panel to it),
 * the squares along the editor area's edges put it into a new dock on that side. */
static void test_panel_drop(void)
{
  GtkWidget *view = gtk_overlay_get_child(GTK_OVERLAY(gtk_window_get_child(app.window)));
  graphene_rect_t room;
  double x, y;

  reset_panel_layout(&app);
  run_until(is_mapped, side_first_dock(&app, 2)->card); /* picked under the pointer: on the screen */
  run_until(has_room, side_first_dock(&app, 2)->card);
  run_for(100);
  g_assert_true(gtk_widget_compute_bounds(side_first_dock(&app, 2)->card, view, &room));
  g_assert_cmpint(
      docks_drop_hover(&app, "testing", room.origin.x + room.size.width / 2, room.origin.y + room.size.height / 2), ==,
      DROP_CENTER);
  g_assert_true(docks_drop_marker(&app, DROP_BOTTOM, &x, &y));
  g_assert_true(docks_drop(&app, "testing", x, y));
  run_for(50);
  g_assert_cmpint(dock_count(2), ==, 2);
  g_assert_true(panel_dock(&app, "testing") != panel_dock(&app, "outline"));

  GtkWidget *editors = gtk_widget_get_ancestor(app.editors.view, GTK_TYPE_SCROLLED_WINDOW);
  run_until(roomy, editors);
  g_assert_true(gtk_widget_compute_bounds(editors, view, &room));
  g_assert_cmpint(
      docks_drop_hover(&app, "hierarchy", room.origin.x + room.size.width / 2, room.origin.y + room.size.height / 2),
      ==, DROP_NONE); /* no middle square over the editors */
  g_assert_true(docks_drop_marker(&app, DROP_EDGE_LEFT, &x, &y));
  g_assert_false(docks_drop_marker(&app, DROP_EDGE_TOP, &x, &y));
  g_assert_true(docks_drop_marker(&app, DROP_EDGE_LEFT, &x, &y));
  g_assert_true(docks_drop(&app, "hierarchy", x, y));
  run_for(50);
  g_assert_cmpint(panel_side(&app, "hierarchy"), ==, 0);
  g_assert_cmpint(dock_count(0), ==, 2);
  g_assert_false(docks_drop(&app, "outline", 1, 1)); /* not on a marker: nothing happens */

  reset_panel_layout(&app);
  run_for(50);
}

static void test_own_icons(void)
{
  GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
  GtkWidget *problems = find_widget(GTK_WIDGET(app.window), GTK_TYPE_BOX, NULL, "problems");

  for (int i = 0; i < PANELS; i++)
    g_assert_true(gtk_icon_theme_has_icon(theme, panel_icon(panel_names[i])));
  g_assert_nonnull(problems);
  g_assert_cmpstr(gtk_image_get_icon_name(GTK_IMAGE(find_widget(problems, GTK_TYPE_IMAGE, NULL, NULL))), ==,
                  "tcode-error-symbolic");
  g_assert_true(gtk_icon_theme_has_icon(theme, "tcode-error-symbolic"));
  run_until(controls_owned, NULL);
  g_assert_true(controls_owned(NULL));

  GtkWidget *titlebar = gtk_window_get_titlebar(app.window);
  GtkWidget *logo = find_widget(titlebar, GTK_TYPE_IMAGE, "t-code", NULL);
  GtkWidget *menus = find_widget(titlebar, GTK_TYPE_POPOVER_MENU_BAR, NULL, NULL);
  graphene_point_t logo_at, menus_at;
  g_assert_nonnull(logo);
  g_assert_nonnull(menus);
  g_assert_cmpstr(gtk_image_get_icon_name(GTK_IMAGE(logo)), ==, "tcode-logo");
  g_assert_true(gtk_icon_theme_has_icon(theme, "tcode-logo"));
  g_assert_true(gtk_widget_compute_point(logo, titlebar, &GRAPHENE_POINT_INIT(0, 0), &logo_at));
  g_assert_true(gtk_widget_compute_point(menus, titlebar, &GRAPHENE_POINT_INIT(0, 0), &menus_at));
  g_assert_cmpfloat(logo_at.x, <, menus_at.x);

  /* A desktop whose layout shows the window icon (Debian): the logo is not shown twice. */
  char *old_layout = NULL, *own;
  GtkSettings *settings = gtk_widget_get_settings(titlebar);
  g_object_get(settings, "gtk-decoration-layout", &old_layout, NULL);
  g_object_set(settings, "gtk-decoration-layout", "icon,menu:minimize,maximize,close", NULL);
  g_assert_cmpstr(gtk_header_bar_get_decoration_layout(GTK_HEADER_BAR(titlebar)), ==, "menu:minimize,maximize,close");
  g_object_set(settings, "gtk-decoration-layout", old_layout, NULL);
  g_free(old_layout);
  /* clang-format off */
  const char *layouts[][2] = {
    {"icon:close", ":close"}, {"close:icon", "close:"}, {"menu, icon ,appmenu:icon", "menu,appmenu:"},
    {"appmenu:close", "appmenu:close"}, {"", ""}, {NULL, ""},
  };
  /* clang-format on */
  for (gsize i = 0; i < G_N_ELEMENTS(layouts); i++) {
    own = title_bar_layout_without_icon(layouts[i][0]);
    g_assert_cmpstr(own, ==, layouts[i][1]);
    g_free(own);
  }
}

/* The first terminal tab's folder (shell_folders lists the others) is where dir is. */
static gboolean second_shell_in(gconstpointer dir)
{
  char **names = NULL, **folders = shell_folders(&app, &names);
  gboolean in = folders[0] && strcmp(folders[0], dir) == 0;

  g_strfreev(names);
  g_strfreev(folders);
  return in;
}

#ifdef G_OS_WIN32
static gboolean third_shell_in(gconstpointer dir)
{
  char **names = NULL, **folders = shell_folders(&app, &names);
  gboolean in = folders[0] && folders[1] && strcmp(folders[1], dir) == 0;

  g_strfreev(names);
  g_strfreev(folders);
  return in;
}

/* PowerShell says its folder at each prompt: a split terminal opens where cd went. */
static void test_terminal_powershell_folder(void)
{
  char *made = g_dir_make_tmp("t-code powershell-XXXXXX", NULL), *dir = realpath(made, NULL);
  char *sub = g_build_path("/", dir, "a b", NULL), *shell = g_strdup(g_getenv("SHELL"));

  g_assert_cmpint(g_mkdir(sub, 0700), ==, 0);
  g_setenv("SHELL", "powershell.exe", TRUE);
  VteTerminal *second = open_shell(&app, dir);
  run_until(second_shell_in, dir);
  vte_terminal_feed_child(second, "cd 'a b'\r", -1);
  run_until(second_shell_in, sub);
  g_assert_true(second_shell_in(sub));
  split_current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 3);
  run_until(third_shell_in, sub);
  g_assert_true(third_shell_in(sub));

  close_current_shell(&app);
  close_shell_tab(&app, second);
  g_assert_cmpint(shell_count(&app), ==, 1);
  if (shell)
    g_setenv("SHELL", shell, TRUE);
  else
    g_unsetenv("SHELL");
  g_rmdir(sub);
  g_rmdir(made);
  g_free(shell);
  g_free(sub);
  free(dir);
  g_free(made);
}
#endif

/* Terminal tabs: + opens a shell in a folder, named after the lowest free number; a tab renames
 * from its entry; × and exit close it but the first one stays; Build goes to the first, the
 * session keeps the others' folders and names, and a project switch closes them. */
static void test_terminal_tabs(void)
{
  char *made = g_dir_make_tmp("t-code-terminal-XXXXXX", NULL), *dir = realpath(made, NULL);
  char **names = NULL, **folders;
  VteTerminal *second, *third;
  GtkWidget *entry;

  g_assert_cmpint(shell_count(&app), ==, 1);
  g_assert_true(current_shell(&app) == app.shell.term);
  second = open_shell(&app, dir);
  g_assert_cmpint(shell_count(&app), ==, 2);
  g_assert_true(current_shell(&app) == second);
  g_assert_cmpstr(shell_name(second), ==, "Terminal 2");
  run_until(second_shell_in, dir);
  g_assert_true(second_shell_in(dir));

  rename_current_shell(&app);
  entry = find_widget(app.shell.strip, GTK_TYPE_ENTRY, NULL, NULL);
  g_assert_nonnull(entry);
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(entry)), ==, "Terminal 2");
  gtk_editable_set_text(GTK_EDITABLE(entry), "  Server ");
  g_signal_emit_by_name(entry, "activate");
  g_assert_cmpstr(shell_name(second), ==, "Server");
  shell_rename(second, "   "); /* blank: kept */
  g_assert_cmpstr(shell_name(second), ==, "Server");

  run_command(&app, "Terminal: New Terminal");
  third = current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 3);
  g_assert_cmpstr(shell_name(third), ==, "Terminal 2"); /* free again since the rename */
  close_current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 2);

  /* Build types into the first tab and shows it; the first one does not close. */
  run_in_shell(&app, " true");
  g_assert_true(current_shell(&app) == app.shell.term);
  close_current_shell(&app);
  g_assert_cmpint(shell_count(&app), ==, 2);

  folders = shell_folders(&app, &names);
  g_assert_cmpstr(folders[0], ==, dir);
  g_assert_cmpstr(names[0], ==, "Server");
  g_assert_null(folders[1]);

  /* exit in its shell closes the tab. */
  vte_terminal_feed_child(second, " exit\r", -1);
  run_until(shells_are, GINT_TO_POINTER(1));
  g_assert_cmpint(shell_count(&app), ==, 1);

  /* What the session kept comes back behind the current tab; a project switch closes it. */
  shell_restore(&app, folders, names);
  g_assert_cmpint(shell_count(&app), ==, 2);
  g_assert_true(current_shell(&app) == app.shell.term);
  g_assert_cmpstr(shell_name(shell_at(&app, 1)), ==, "Server");
  run_until(second_shell_in, dir);
  restart_shell_pane(&app);
  g_assert_cmpint(shell_count(&app), ==, 1);

  g_strfreev(names);
  g_strfreev(folders);
  g_rmdir(made);
  free(dir);
  g_free(made);
}

/* The names on the strip in order, "|" between two panes, "*" before the one with the keys. */
static char *terminals_text(void)
{
  GString *text = g_string_new(NULL);

  for (GtkWidget *w = gtk_widget_get_first_child(GTK_WIDGET(app.shell.strip_tabs)); w;
       w = gtk_widget_get_next_sibling(w)) {
    if (GTK_IS_SEPARATOR(w)) {
      g_string_append(text, " |");
      continue;
    }
    gboolean checked = gtk_widget_get_state_flags(w) & GTK_STATE_FLAG_CHECKED;
    g_string_append_printf(text, "%s%s%s", text->len ? " " : "", checked ? "*" : "",
                           shell_name(g_object_get_data(G_OBJECT(w), "t-code-terminal")));
  }
  return g_string_free(text, FALSE);
}

static void assert_terminals(const char *expected)
{
  char *text = terminals_text();

  g_assert_cmpstr(text, ==, expected);
  g_free(text);
}

static gboolean wide_enough(gconstpointer term)
{
  return gtk_widget_get_mapped(GTK_WIDGET(term)) && gtk_widget_get_width(GTK_WIDGET(term)) > 200;
}

static gboolean shows_kept_text(gconstpointer term)
{
  char *text = vte_terminal_get_text_format(VTE_TERMINAL((gpointer)term), VTE_FORMAT_TEXT);
  gboolean kept = text && strstr(text, "kept text");

  g_free(text);
  return kept;
}

/* Drops term on zone's marker over the terminal at. */
static gboolean drop_term(VteTerminal *term, VteTerminal *at, DropZone zone)
{
  GtkWidget *view = gtk_widget_get_parent(app.shell.root);
  graphene_rect_t r;
  double x, y;

  g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(at), view, &r));
  panes_hover(&app, term, r.origin.x + 20, r.origin.y + 20);
  return panes_marker(&app, zone, &x, &y) && panes_drop(&app, term, x, y);
}

static gboolean columns_below(gconstpointer n)
{
  return vte_terminal_get_column_count(app.shell.term) < GPOINTER_TO_INT(n);
}

static gboolean columns_are(gconstpointer n)
{
  return vte_terminal_get_column_count(app.shell.term) == GPOINTER_TO_INT(n);
}

/* The text's scale grows (another screen's): the terminal has fewer, wider cells, and as many again after. */
static void test_terminal_text_scale(void)
{
  GtkSettings *settings = gtk_settings_get_default();
  int dpi = 0;

  set_pane_visible(&app, app.shell.panel, TRUE);
  run_for(200);
  int columns = (int)vte_terminal_get_column_count(app.shell.term);
  g_object_get(settings, "gtk-xft-dpi", &dpi, NULL);
  g_object_set(settings, "gtk-xft-dpi", 144 * 1024, NULL);
  run_until(columns_below, GINT_TO_POINTER(columns * 9 / 10));
  g_assert_cmpint(vte_terminal_get_column_count(app.shell.term), <, columns * 9 / 10);
  g_object_set(settings, "gtk-xft-dpi", dpi, NULL);
  run_until(columns_are, GINT_TO_POINTER(columns));
  g_assert_cmpint(vte_terminal_get_column_count(app.shell.term), ==, columns);
}

/* The divider over the bottom panel does not take the pointer from the terminals' tabs under it (a press on their
 * top half resized the panel), and can still be grabbed, also as a thin line. */
static void test_terminal_tab_top(void)
{
  GtkWidget *paned = GTK_WIDGET(app.layout.vpaned), *handle = gtk_widget_get_first_child(paned);
  int size = app.settings.divider_size;

  while (handle && g_strcmp0(gtk_widget_get_css_name(handle), "separator") != 0)
    handle = gtk_widget_get_next_sibling(handle);
  g_assert_nonnull(handle);
  set_pane_visible(&app, app.shell.panel, TRUE);
  for (int gap = 0; gap <= 1; gap++) { /* the theme's own, then 1 px */
    graphene_rect_t line, tab;
    int grab = 0;

    app.settings.divider_size = gap;
    apply_theme(&app);
    run_for(200);
    g_assert_true(gtk_widget_compute_bounds(handle, paned, &line));
    g_assert_true(gtk_widget_compute_bounds(gtk_widget_get_first_child(GTK_WIDGET(app.shell.strip_tabs)), paned, &tab));
    /* where GtkPaned's own gesture takes a press, before any child: the handle, 6 px more unless it is wide */
    double end = line.origin.y + line.size.height + (gtk_paned_get_wide_handle(app.layout.vpaned) ? 0 : 6);
    for (int y = -20; y < 40; y++)
      grab += gtk_widget_pick(paned, 200, line.origin.y + y + 0.5, GTK_PICK_DEFAULT) == handle;
    g_test_message("divider %d: taken until %g, tab at %g + %g, cursor over %d px", gap, end, tab.origin.y,
                   tab.size.height, grab);
    g_assert_cmpfloat(end, <=, tab.origin.y + gap); /* a line's room may touch the tab's edge */
    g_assert_cmpint(grab, >=, 4);
  }
  app.settings.divider_size = size;
  apply_theme(&app);
}

/* Terminals side by side: dragged onto the markers and along the strip, split off by command, their text kept;
 * a pane goes with its last terminal; the session keeps them. */
static void test_terminal_panes(void)
{
  VteTerminal *first = app.shell.term, *two, *three;
  char *text, **names = NULL, **folders;
  graphene_rect_t r;

  set_pane_visible(&app, app.shell.panel, TRUE);
  g_assert_null(shell_panes(&app));
  two = open_shell(&app, NULL);
  shell_rename(two, "b");
  three = open_shell(&app, NULL);
  shell_rename(three, "c");
  shell_rename(first, "a");
  assert_terminals("a b *c");
  run_until(wide_enough, three);
#ifdef G_OS_WIN32 /* cmd has no printf */
  shell_type(three, "echo kept text\r", -1);
#else
  shell_type(three, " printf 'kept %s\\n' text\r", -1);
#endif
  run_until(shows_kept_text, three);
  g_assert_true(shows_kept_text(three));

  g_assert_true(drop_term(three, three, DROP_RIGHT));
  assert_terminals("a b | *c");
  g_assert_cmpint(panes_count(&app), ==, 2);
  run_until(wide_enough, three);
  g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(two))); /* both show */
  run_until(shows_kept_text, three);                     /* Windows' console draws it all again at the new size */
  g_assert_true(shows_kept_text(three));
  g_assert_false(drop_term(three, three, DROP_LEFT)); /* alone in its pane: nothing to split off */

  /* the first one moves as well, and Build still finds it */
  run_until(wide_enough, two);
  g_assert_true(drop_term(first, three, DROP_CENTER));
  assert_terminals("b | c *a");
  panes_show(&app, two);
  assert_terminals("*b | c a");
  run_in_shell(&app, " true");
  assert_terminals("b | c *a");

  /* along the strip: before "b" */
  g_assert_true(gtk_widget_compute_bounds(panes_tab(two), GTK_WIDGET(app.shell.strip_tabs), &r));
  g_assert_true(panes_drop_on_strip(&app, first, r.origin.x + 2));
  assert_terminals("*a b | c");
  run_for(50);
  g_assert_true(gtk_widget_compute_bounds(panes_tab(two), GTK_WIDGET(app.shell.strip_tabs), &r));
  g_assert_true(panes_drop_on_strip(&app, first, r.origin.x + r.size.width - 2));
  assert_terminals("b *a | c");

  /* kept for the next time */
  text = shell_panes(&app);
  g_assert_nonnull(text);
  g_assert_true(g_str_has_suffix(text, " 1,0 2"));
  folders = shell_folders(&app, &names);
  restart_shell_pane(&app);
  assert_terminals("*a");
  g_assert_cmpint(panes_count(&app), ==, 1);
  shell_restore(&app, folders, names);
  assert_terminals("*a b c");
  shell_restore_panes(&app, "h(500,x,x) 1,0 7"); /* not these terminals */
  shell_restore_panes(&app, "h(500,x,x) 1,0 1");
  shell_restore_panes(&app, "h(500,x) 1,0 2");
  shell_restore_panes(&app, "");
  assert_terminals("*a b c");
  shell_restore_panes(&app, text);
  g_assert_cmpint(panes_count(&app), ==, 2);
  assert_terminals("*b a | c");
  g_free(text);

  /* a pane goes with its last terminal; the split one opens beside */
  close_shell_tab(&app, shell_at(&app, 2));
  assert_terminals("*b a");
  close_shell_tab(&app, shell_at(&app, 1));
  run_command(&app, "Terminal: Split Terminal");
  assert_terminals("a | *Terminal 2");
  close_current_shell(&app);
  assert_terminals("*a");
  g_assert_cmpint(panes_count(&app), ==, 1);
  shell_rename(first, "Terminal");
  g_strfreev(names);
  g_strfreev(folders);
}

static void nothing(gpointer data G_GNUC_UNUSED)
{
}

static gboolean has_image(gconstpointer widget)
{
  return find_widget((GtkWidget *)widget, GTK_TYPE_IMAGE, NULL, NULL) != NULL;
}

/* The thin layout: the terminals' tabs in the bottom dock's header row, the left docks' tab bar as a
 * column, the menu bar's titles as icons, menus with icons for the often used items and their whole height. */
static void test_thin_layout(void)
{
  Dock *shell_dock = panel_dock(&app, "shell");
  int tabs;
  GtkWidget *strip_card, *current_tab;
  VteTerminal *added;

  /* the strip sits in the header of the dock showing the Terminal panel, one tab per terminal */
  set_pane_visible(&app, app.shell.panel, TRUE);
  run_for(50);
  strip_card = gtk_widget_get_ancestor(app.shell.strip, GTK_TYPE_BOX);
  g_assert_true(gtk_widget_is_ancestor(app.shell.strip, shell_dock->header));
  g_assert_nonnull(strip_card);
  tabs = count_of(GTK_WIDGET(app.shell.strip_tabs), GTK_TYPE_LABEL);
  g_assert_cmpint(tabs, ==, shell_count(&app));
  added = open_shell(&app, NULL);
  run_for(50);
  g_assert_cmpint(count_of(GTK_WIDGET(app.shell.strip_tabs), GTK_TYPE_LABEL), ==, tabs + 1);
  current_tab = g_object_get_data(G_OBJECT(added), "t-code-tab");
  g_assert_true(gtk_widget_get_state_flags(current_tab) & GTK_STATE_FLAG_CHECKED);
  close_shell_tab(&app, added);
  run_for(50);
  g_assert_cmpint(count_of(GTK_WIDGET(app.shell.strip_tabs), GTK_TYPE_LABEL), ==, tabs);

  /* the left docks' tab bar as a column and back; the bottom and right stay rows */
  app.settings.left_vertical = TRUE;
  docks_apply_orientation(&app);
  g_assert_true(side_first_dock(&app, 0)->vertical);
  g_assert_true(gtk_widget_has_css_class(side_first_dock(&app, 0)->card, "tcode-vertical"));
  g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(side_first_dock(&app, 0)->switcher)), ==,
                  GTK_ORIENTATION_VERTICAL);
  g_assert_false(side_first_dock(&app, 1)->vertical);
  g_assert_false(gtk_widget_has_css_class(side_first_dock(&app, 1)->card, "tcode-vertical"));
  g_assert_false(side_first_dock(&app, 2)->vertical);
  g_assert_false(gtk_widget_has_css_class(side_first_dock(&app, 2)->card, "tcode-vertical"));
  /* the Source Control icon in a column: no number, the warning color while there are changes */
  GtkStackPage *scm_page = gtk_stack_get_page(panel_dock(&app, "scm")->stack,
                                              gtk_stack_get_child_by_name(panel_dock(&app, "scm")->stack, "scm"));
  char *scm_title = g_strdup(gtk_stack_page_get_title(scm_page));
  gtk_stack_page_set_title(scm_page, "SOURCE CONTROL  7");
  gboolean changed = FALSE;
  for (GtkWidget *b = gtk_widget_get_first_child(panel_dock(&app, "scm")->switcher); b;
       b = gtk_widget_get_next_sibling(b))
    changed |= gtk_widget_has_css_class(b, "tcode-scm-changed");
  g_assert_true(panel_dock(&app, "scm")->vertical); /* Source Control is a left panel */
  g_assert_null(find_widget(panel_dock(&app, "scm")->switcher, GTK_TYPE_LABEL, NULL, "tcode-scm-badge"));
  g_assert_true(changed);
  /* its title stays English inside, where the count is read from; the tooltip is in the language in use */
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) {
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    gtk_stack_page_set_title(scm_page, "SOURCE CONTROL  8");
    i18n_load_file(NULL);
    g_assert_nonnull(
        find_widget(panel_dock(&app, "scm")->switcher, GTK_TYPE_TOGGLE_BUTTON, "KAYNAK DENETİMİ  8", NULL));
  }
  gtk_stack_page_set_title(scm_page, scm_title);
  g_free(scm_title);
  app.settings.left_vertical = FALSE;
  docks_apply_orientation(&app);
  g_assert_false(side_first_dock(&app, 0)->vertical);
  g_assert_false(gtk_widget_has_css_class(side_first_dock(&app, 0)->card, "tcode-vertical"));
  g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(side_first_dock(&app, 0)->switcher)), ==,
                  GTK_ORIENTATION_HORIZONTAL);

  /* icons alone: the titles go, their tooltips name them; names again */
  app.settings.menu_titles = 1;
  title_bar_apply(&app);
  g_assert_cmpstr(gtk_widget_get_tooltip_text(gtk_widget_get_first_child(app.layout.menu_bar)), ==, "File");
  GtkWidget *title = find_widget(gtk_widget_get_first_child(app.layout.menu_bar), GTK_TYPE_LABEL, NULL, NULL);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "");
  app.settings.menu_titles = 0;
  title_bar_apply(&app);
  title = find_widget(gtk_widget_get_first_child(app.layout.menu_bar), GTK_TYPE_LABEL, NULL, NULL);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "File");
  g_assert_null(gtk_widget_get_tooltip_text(gtk_widget_get_first_child(app.layout.menu_bar)));
  GtkWidget *second = gtk_widget_get_next_sibling(gtk_widget_get_first_child(app.layout.menu_bar));
  g_assert_nonnull(second);
  title = find_widget(second, GTK_TYPE_LABEL, NULL, NULL);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(title)), ==, "Settings");

  /* the dividers and the compact sizes load whatever the settings say */
  for (int divider = DIVIDER_THEME; divider <= DIVIDER_LINE; divider++) {
    app.settings.divider = divider;
    app.settings.compact = divider % 2;
    apply_theme(&app);
  }
  app.settings.divider = DIVIDER_THEME;
  app.settings.compact = TRUE;
  apply_theme(&app);

  /* a right-click menu: the known item's icon shows beside its label, the other lines up; all its size */
  g_assert_cmpstr(menu_icon_for("Copy Relative Path"), ==, "tcode-copy-symbolic");
  g_assert_cmpstr(menu_icon_for("Close"), ==, "tcode-close-symbolic");
  g_assert_null(menu_icon_for("Something Else"));
  g_assert_null(menu_icon_for(""));
  static const MenuItem items[] = {
    { "Copy Relative Path", nothing }, /* the widest: its icon needs room too */
    { "Something Else", nothing },
    { NULL, NULL },
    { "Open File", nothing },
    { "Close", nothing },
    { "Rename…", nothing },
    { "Paste", nothing },
    { NULL, NULL },
    { "Delete", nothing },
    { "Cut", nothing },
    { "Stage Changes", nothing },
  };
  context_menu(GTK_WIDGET(current_shell(&app)), 10, 10, items, G_N_ELEMENTS(items), NULL, NULL);
  run_for(100);
  GtkWidget *popover = find_widget(GTK_WIDGET(current_shell(&app)), GTK_TYPE_POPOVER_MENU, NULL, NULL);
  g_assert_nonnull(popover);
  run_until(has_image, popover); /* the icons come once it shows */
  GtkWidget *image = find_widget(popover, GTK_TYPE_IMAGE, NULL, NULL);
  g_assert_nonnull(image);
  g_assert_true(gtk_widget_get_visible(image));
  GtkWidget *scrolled = find_widget(popover, GTK_TYPE_SCROLLED_WINDOW, NULL, NULL);
  g_assert_nonnull(scrolled);
  run_until(has_height, scrolled); /* laid out: a slow runner takes more than the 100 ms above */
  int natural = 0;                 /* the whole menu shows: its list is not cut to a scrolling box */
  gtk_widget_measure(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scrolled)), GTK_ORIENTATION_VERTICAL, -1, NULL,
                     &natural, NULL, NULL);
  g_test_message("menu: list %d of %d px", gtk_widget_get_height(scrolled), natural);
  g_assert_cmpint(gtk_scrolled_window_get_min_content_height(GTK_SCROLLED_WINDOW(scrolled)), >, 0);
  g_assert_cmpint(gtk_widget_get_height(scrolled), >=, natural);
  gtk_widget_measure(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scrolled)), GTK_ORIENTATION_HORIZONTAL, -1, NULL,
                     &natural, NULL, NULL);
  g_test_message("menu: list %d of %d px wide", gtk_widget_get_width(scrolled), natural);
  g_assert_cmpint(gtk_widget_get_width(scrolled), >=, natural); /* no label cut at the right */
  gtk_popover_popdown(GTK_POPOVER(popover));
  run_for(50);

  /* Ctrl+Alt+L: relative line numbers on and off again */
  run_command(&app, "Toggle Relative Line Numbers");
  g_assert_true(app.settings.relative_numbers);
  run_command(&app, "Toggle Relative Line Numbers");
  g_assert_false(app.settings.relative_numbers);
}

/* Each panel's View command hides a shown panel and brings a hidden one back from wherever it is, also
 * from a side squeezed to nothing (a size saved on a bigger screen), which Ctrl+J then shows too
 * instead of hiding it. "View: Reset Panel Layout" puts everything back. */
static void test_panel_buttons(void)
{
  int h = gtk_widget_get_height(GTK_WIDGET(app.layout.vpaned));

  reset_panel_layout(&app);
  run_for(50);
  g_assert_true(button_on("files"));
  g_assert_false(button_on("scm")); /* a tab behind Files */
  g_assert_true(button_on("shell"));

  click_panel("scm");
  g_assert_true(panel_shown(&app, "scm"));
  g_assert_true(button_on("scm"));
  g_assert_false(button_on("files"));
  click_panel("scm"); /* shown: hidden */
  g_assert_false(panel_shown(&app, "scm"));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  click_panel("files");
  g_assert_true(panel_shown(&app, "files"));
  g_assert_true(gtk_widget_get_visible(app.layout.left));

  g_assert_cmpint(h, >, 200);
  gtk_paned_set_position(app.layout.vpaned, h - 10); /* the bottom squeezed to nothing */
  run_for(50);
  g_assert_false(panel_shown(&app, "shell"));
  g_assert_false(button_on("shell"));
  click_panel("shell");
  g_assert_true(panel_shown(&app, "shell"));
  g_assert_cmpint(gtk_paned_get_position(app.layout.vpaned), <=, h - 48);
  gtk_paned_set_position(app.layout.vpaned, h - 10);
  toggle_pane(&app, app.layout.bottom); /* Ctrl+J's side toggle: shown, not hidden */
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));
  g_assert_true(panel_shown(&app, "shell"));

  toggle_pane(&app, app.layout.left); /* Ctrl+B, then Ctrl+J: the left side stays hidden */
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  toggle_pane(&app, app.shell.panel);
  g_assert_false(panel_shown(&app, "shell"));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  toggle_pane(&app, app.shell.panel);
  g_assert_true(panel_shown(&app, "shell"));
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  toggle_pane(&app, app.layout.left);
  g_assert_true(panel_shown(&app, "files"));

  move_panel_to_side(&app, "files", 2); /* moved right, its dock hidden, the bottom collapsed */
  click_panel("files");
  g_assert_false(panel_shown(&app, "files"));
  click_panel("shell");
  reset_panel_layout(&app);
  run_for(50);
  for (int i = 0; i < PANELS; i++)
    g_assert_true(panel_dock(&app, panel_names[i]) == side_first_dock(&app, panel_default_sides[i]));
  g_assert_true(panel_shown(&app, "files"));
  g_assert_true(panel_shown(&app, "shell"));
  g_assert_true(gtk_widget_get_visible(app.layout.right)); /* Outline, Hierarchy, Testing */
  g_assert_true(button_on("files"));
}

/* The Panels menu turns panels and parts of the window off and on. A panel turned off opens nowhere
 * (its command, its shortcut's show_sidebar_page), its icon is gone and a dock left with nothing else
 * hides; Source Control off runs no git (no branch). Turned on, it shows where it was. The menu bar
 * off: t-code's icon opens the same menus. */
static void test_interface_off(void)
{
  reset_panel_layout(&app);
  run_for(50);
  for (int i = 0; i < PANELS; i++) {
    char *name = g_strconcat("panel-", panel_names[i], NULL);
    g_assert_true(menu_checked(name));
    g_free(name);
  }
  g_assert_true(panel_shown(&app, "outline"));

  g_action_activate(panel_action("scm"), NULL);
  run_until(action_off, "panel-scm");
  g_assert_false(panel_enabled(&app, "scm"));
  g_assert_false(menu_checked("panel-scm"));
  g_assert_true(app.settings.panels_off & PANEL_SCM_OFF);
  show_sidebar_page(&app, "scm");
  click_panel("scm");
  g_assert_false(panel_shown(&app, "scm"));
  g_assert_true(panel_shown(&app, "files"));
  GtkWidget *scm = gtk_stack_get_child_by_name(panel_stack(&app, "scm"), "scm");
  g_assert_false(gtk_widget_get_visible(scm));
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.branch))));
  g_assert_null(app.project.repo_top);

  /* the right side's panels all off: its dock and the side hide; one back on shows them */
  set_panel_enabled(&app, "outline", FALSE);
  set_panel_enabled(&app, "hierarchy", FALSE);
  set_panel_enabled(&app, "testing", FALSE);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.right));
  g_assert_false(side_has_pages(&app, 2));
  set_panel_enabled(&app, "outline", TRUE);
  run_for(50);
  g_assert_true(panel_shown(&app, "outline"));
  g_assert_true(panel_side(&app, "outline") == 2);
  set_panel_enabled(&app, "hierarchy", TRUE);
  set_panel_enabled(&app, "testing", TRUE);
  set_panel_enabled(&app, "scm", TRUE);
  run_until(action_on, "panel-scm");
  g_assert_true(gtk_widget_get_visible(scm));
  g_assert_true(panel_shown(&app, "scm"));
  g_assert_true(menu_checked("panel-scm"));

  /* the window's parts */
  g_assert_true(gtk_widget_get_visible(app.layout.menu_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.logo_menu));
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-menu-bar"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-status-bar"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-build-buttons"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-side-buttons"), NULL);
  g_action_activate(g_action_map_lookup_action(G_ACTION_MAP(app.window), "ui-search-bar"), NULL);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.search_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.menu_bar));
  g_assert_false(gtk_widget_get_visible(app.layout.logo));
  g_assert_true(gtk_widget_get_visible(app.layout.logo_menu));
  g_assert_true(GTK_IS_POPOVER_MENU(gtk_menu_button_get_popover(GTK_MENU_BUTTON(app.layout.logo_menu))));
  g_assert_cmpint(
      gtk_popover_menu_get_flags(GTK_POPOVER_MENU(gtk_menu_button_get_popover(GTK_MENU_BUTTON(app.layout.logo_menu)))),
      ==, GTK_POPOVER_MENU_NESTED); /* each submenu as wide as its items */
  g_assert_false(gtk_widget_get_visible(app.status.bar));
  g_assert_false(gtk_widget_get_visible(gtk_widget_get_parent(app.status.build_buttons[0])));
  g_assert_false(gtk_widget_get_visible(app.layout.side_buttons[0]));
  g_assert_false(menu_checked("ui-status-bar"));
  app.settings.menu_bar = app.settings.status_bar = app.settings.build_buttons = app.settings.side_buttons = TRUE;
  app.settings.search_bar = TRUE;
  apply_interface(&app);
  g_assert_true(gtk_widget_get_visible(app.layout.search_bar));
  g_assert_true(menu_checked("ui-search-bar"));
  session_save_settings(&app);
  g_assert_true(gtk_widget_get_visible(app.layout.menu_bar));
  g_assert_true(gtk_widget_get_visible(app.status.bar));
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(app.status.build_buttons[1])));
  g_assert_true(gtk_widget_get_visible(app.layout.side_buttons[2]));
  g_assert_true(menu_checked("ui-menu-bar"));

  /* the tab bar's right-click menu: the Panels menu's actions, and its own dock's */
  Dock *dock = panel_dock(&app, "shell");
  GtkWidget *header = gtk_widget_get_first_child(dock->card);
  g_assert_true(gtk_widget_has_css_class(header, "tcode-dock-header"));
  g_assert_true(gtk_widget_activate_action(header, "dock.collapse", NULL));
  g_assert_true(dock->collapsed);
  g_assert_true(gtk_widget_activate_action(header, "dock.collapse", NULL));
  g_assert_false(dock->collapsed);
  g_assert_true(gtk_widget_activate_action(header, "win.panel-problems", NULL));
  g_assert_false(panel_enabled(&app, "problems"));
  g_assert_true(gtk_widget_activate_action(header, "dock.hide", NULL));
  g_assert_false(gtk_widget_get_visible(dock->card));
  set_panel_enabled(&app, "problems", TRUE);

  /* the left dock's tab bar right-click menu toggles horizontal/vertical */
  Dock *left_dock = side_first_dock(&app, 0);
  GtkWidget *left_header = left_dock->header;
  gboolean was_vertical = app.settings.left_vertical;
  g_assert_true(gtk_widget_activate_action(left_header, "dock.vertical", NULL));
  g_assert_cmpint(app.settings.left_vertical, ==, !was_vertical);
  g_assert_cmpint(left_dock->vertical, ==, !was_vertical);
  g_assert_true(gtk_widget_activate_action(left_header, "dock.vertical", NULL));
  g_assert_cmpint(app.settings.left_vertical, ==, was_vertical);
  g_assert_cmpint(left_dock->vertical, ==, was_vertical);

  /* the title bar's empty middle: the Panels menu instead of the window manager's (headless, its
   * buttons get no size here: that they keep their own clicks is not checked) */
  GtkWidget *titlebar = gtk_window_get_titlebar(app.window);
  GListModel *controllers = gtk_widget_observe_controllers(titlebar);
  GtkGesture *right = NULL;
  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !right; i++) {
    GObject *controller = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_CLICK(controller) &&
        gtk_gesture_single_get_button(GTK_GESTURE_SINGLE(controller)) == GDK_BUTTON_SECONDARY &&
        gtk_event_controller_get_propagation_phase(GTK_EVENT_CONTROLLER(controller)) == GTK_PHASE_CAPTURE)
      right = GTK_GESTURE(controller);
    g_object_unref(controller);
  }
  g_object_unref(controllers);
  g_assert_nonnull(right);
  g_signal_emit_by_name(right, "pressed", 1, gtk_widget_get_width(titlebar) / 2.0,
                        gtk_widget_get_height(titlebar) / 2.0);
  run_for(50);
  GtkWidget *title_pop = g_object_get_data(G_OBJECT(titlebar), "t-code-panels-pop");
  g_assert_true(GTK_IS_POPOVER_MENU(title_pop));
  g_assert_true(gtk_widget_get_visible(title_pop));
  gtk_popover_popdown(GTK_POPOVER(title_pop));

  /* the status bar's items one by one (its right-click menu): their slots hide, a plugin's item too,
   * also one that comes after the setting */
  GtkWidget *position = gtk_widget_get_parent(GTK_WIDGET(app.status.position));
  status_plugin_set(&app, "demo/one", "One");
  GtkWidget *one = find_widget(app.status.bar, GTK_TYPE_LABEL, "One", NULL);
  g_assert_nonnull(one);
  g_assert_true(gtk_widget_get_visible(position));
  g_strfreev(app.settings.status_off);
  app.settings.status_off = g_strdupv((char *[]){ "position", "plugin:demo/one", "plugin:demo/two", NULL });
  status_bar_apply(&app);
  g_assert_false(gtk_widget_get_visible(position));
  g_assert_false(gtk_widget_get_visible(one));
  g_assert_true(gtk_widget_get_visible(gtk_widget_get_parent(GTK_WIDGET(app.status.build))));
  status_plugin_set(&app, "demo/two", "Two");
  g_assert_false(gtk_widget_get_visible(find_widget(app.status.bar, GTK_TYPE_LABEL, "Two", NULL)));
  g_clear_pointer(&app.settings.status_off, g_strfreev);
  status_bar_apply(&app);
  g_assert_true(gtk_widget_get_visible(position));
  g_assert_true(gtk_widget_get_visible(one));
  status_plugin_clear(&app, "demo/one");
  status_plugin_clear(&app, "demo/two");
  session_save_settings(&app);
  reset_panel_layout(&app);
  run_for(50);
}

/* Shows an edge strip being dragged inwards by (dx, dy). */
static void drag_edge(int side, double dx, double dy)
{
  GListModel *controllers = gtk_widget_observe_controllers(app.layout.edges[side]);
  GObject *drag = NULL;

  for (guint i = 0; i < g_list_model_get_n_items(controllers) && !drag; i++) {
    GObject *c = g_list_model_get_item(controllers, i);
    if (GTK_IS_GESTURE_DRAG(c))
      drag = c;
    else
      g_object_unref(c);
  }
  g_object_unref(controllers);
  g_assert_nonnull(drag);
  g_signal_emit_by_name(drag, "drag-update", dx, dy);
  g_object_unref(drag);
}

static gboolean more_shown(gconstpointer more)
{
  return gtk_widget_get_visible(GTK_WIDGET(more));
}

static gboolean more_hidden(gconstpointer more)
{
  return !gtk_widget_get_visible(GTK_WIDGET(more));
}

/* Resizing the sides: the panels on the sides fit in a side's smallest width (shorter buttons, no
 * cut-off rows); dragged smaller than that, a side squeezes to nothing and hides on release (to open
 * at its last size), dragged back out first it stays; a hidden side's edge strip opens it when
 * dragged inwards. A dock's icons that do not fit its tab bar go into its "more" menu. */
/* The right side at about the width it opens at (its default or the last one dragged), not more. */
static gboolean right_side_usual(gconstpointer data G_GNUC_UNUSED)
{
  int max = 0, size;

  g_object_get(app.layout.rpaned, "max-position", &max, NULL);
  size = max - gtk_paned_get_position(app.layout.rpaned);
  return size >= 270 && size <= 320;
}

static gboolean right_side_wide(gconstpointer data G_GNUC_UNUSED)
{
  return gtk_widget_get_width(app.layout.right) >= 290;
}

static void test_panel_resize(void)
{
  int w = gtk_widget_get_width(GTK_WIDGET(app.layout.rpaned));
  int max = 0;
  GtkWidget *more, *switcher;
  gboolean hidden_icon = FALSE;

  reset_panel_layout(&app);
  run_for(100);
  for (int i = 0; i < PANELS; i++) {
    int side = panel_side(&app, panel_names[i]), min = 0;
    GtkWidget *child = gtk_stack_get_child_by_name(panel_stack(&app, panel_names[i]), panel_names[i]);

    if (side == 1 && strcmp(panel_names[i], "debug") != 0) /* the bottom's are as wide as the window; */
      continue;                                            /* the Debug panel often moves to a side */
    if (GTK_IS_SCROLLED_WINDOW(child))
      child = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
    if (GTK_IS_VIEWPORT(child))
      child = gtk_viewport_get_child(GTK_VIEWPORT(child));
    gtk_widget_measure(child, GTK_ORIENTATION_HORIZONTAL, -1, &min, NULL, NULL, NULL);
    if (min > 170) /* the smallest side */
      g_test_message("%s is at least %d wide", panel_names[i], min);
    g_assert_cmpint(min, <=, 170);
  }
  /* Nor does the editor area's hint ask for a whole sentence's width (shown here: nothing is open),
   * nor the editor area as the bottom side's neighbour for any height. */
  {
    int min = 0, min_height = 0;
    gtk_widget_measure(GTK_WIDGET(app.editors.area), GTK_ORIENTATION_HORIZONTAL, -1, &min, NULL, NULL, NULL);
    g_assert_cmpint(min, <=, 170);
    gtk_widget_measure(gtk_paned_get_start_child(app.layout.vpaned), GTK_ORIENTATION_VERTICAL, -1, &min_height, NULL,
                       NULL, NULL);
    g_assert_cmpint(min_height, ==, 0);
  }

  /* The left side: dragged below its smallest width, out again, below again, released. */
  app.layout.pressed = TRUE;
  gtk_paned_set_position(app.layout.hpaned, 240);
  gtk_paned_set_position(app.layout.hpaned, 120);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 0);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  gtk_paned_set_position(app.layout.hpaned, 200);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 200);
  gtk_paned_set_position(app.layout.hpaned, 60);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 0);
  end_pane_drag(&app);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 200);
  g_assert_true(gtk_widget_get_visible(app.layout.edges[0]));

  /* Its edge strip: a twitch does nothing, a drag opens it as wide as the pointer came. */
  app.layout.pressed = TRUE;
  drag_edge(0, 2, 0);
  g_assert_false(gtk_widget_get_visible(app.layout.left));
  drag_edge(0, 90, 0);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 0); /* too narrow yet */
  drag_edge(0, 260, 0);
  g_assert_cmpint(gtk_paned_get_position(app.layout.hpaned), ==, 260);
  end_pane_drag(&app);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(app.layout.left));
  g_assert_false(gtk_widget_get_visible(app.layout.edges[0]));

  /* The right side and the bottom the same way. */
  g_object_get(app.layout.rpaned, "max-position", &max, NULL);
  g_assert_cmpint(max, >, 600);
  app.layout.pressed = TRUE;
  gtk_paned_set_position(app.layout.rpaned, max - 100);
  g_assert_cmpint(gtk_paned_get_position(app.layout.rpaned), ==, max);
  end_pane_drag(&app);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.right));
  g_assert_true(gtk_widget_get_visible(app.layout.edges[2]));
  app.layout.pressed = TRUE;
  drag_edge(2, -300, 0);
  end_pane_drag(&app);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(app.layout.right));
  assert_soon(right_side_wide, NULL);

  g_object_get(app.layout.vpaned, "max-position", &max, NULL);
  app.layout.pressed = TRUE;
  gtk_paned_set_position(app.layout.vpaned, max - 60);
  end_pane_drag(&app);
  run_for(50);
  g_assert_false(gtk_widget_get_visible(app.layout.bottom));
  g_assert_true(gtk_widget_get_visible(app.layout.edges[1]));
  app.layout.pressed = TRUE;
  drag_edge(1, 0, -200);
  end_pane_drag(&app);
  run_for(50);
  g_assert_true(gtk_widget_get_visible(app.layout.bottom));
  g_assert_false(gtk_widget_get_visible(app.layout.edges[1]));

  /* Seven icons in a narrow dock: some go into "more", which shows them. */
  for (int i = 0; i < PANELS; i++)
    if (panel_default_sides[i] == 2)
      move_panel_to_side(&app, panel_names[i], 0);
  gtk_paned_set_position(app.layout.hpaned, 180);
  more = find_widget(side_first_dock(&app, 0)->card, GTK_TYPE_MENU_BUTTON, "More Panels", NULL);
  g_assert_nonnull(more);
  run_until(more_shown, more);
  g_assert_true(gtk_widget_get_visible(more));
  switcher = side_first_dock(&app, 0)->switcher;
  for (GtkWidget *icon = gtk_widget_get_first_child(switcher); icon; icon = gtk_widget_get_next_sibling(icon))
    hidden_icon |= gtk_widget_get_opacity(icon) == 0;
  g_assert_true(hidden_icon);
  gtk_menu_button_popup(GTK_MENU_BUTTON(more));
  run_for(50);
  g_assert_nonnull(label_under(GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(more))), "Testing"));
  gtk_menu_button_popdown(GTK_MENU_BUTTON(more));
  gtk_paned_set_position(app.layout.hpaned, MIN(w - 300, 700));
  run_until(more_hidden, more);
  g_assert_false(gtk_widget_get_visible(more));

  /* Reset from a wide left side: the right side keeps its width, the room the left gives back goes to the editors */
  reset_panel_layout(&app);
  run_until(right_side_usual, NULL);
  g_assert_true(right_side_usual(NULL));
  run_for(50);
}

/* A folder whose name holds a control character (Ctrl+C, a carriage return) is not typed into the
 * shell: it would act on the line, not be part of it. */
static void test_shell_control_chars(void)
{
  status_say(&app, "");
  cd_in_shell(&app, "/tmp/a\003b");
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==,
                  "A name with a control character in it is not typed into the terminal");
  status_say(&app, "");
  cd_in_shell(&app, "/tmp/a\rrm -rf x");
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==,
                  "A name with a control character in it is not typed into the terminal");
  status_say(&app, "");
  cd_in_shell(&app, "/tmp/naïve dir"); /* only control characters: the rest goes, quoted */
  g_assert_cmpstr(gtk_label_get_text(app.status.build), ==, "");
}

static void add_tests(void)
{
  g_test_add_func("/window/panel-menu", test_panel_buttons);
  g_test_add_func("/window/interface-off", test_interface_off);
  g_test_add_func("/window/search-bar", test_search_bar);
  g_test_add_func("/window/panel-resize", test_panel_resize);
  g_test_add_func("/window/own-icons", test_own_icons);
  g_test_add_func("/window/dock-tree", test_dock_tree);
  g_test_add_func("/window/panel-drop", test_panel_drop);
  g_test_add_func("/window/terminal-tabs", test_terminal_tabs);
#ifdef G_OS_WIN32
  g_test_add_func("/window/terminal-powershell-folder", test_terminal_powershell_folder);
#endif
  g_test_add_func("/window/terminal-panes", test_terminal_panes);
  g_test_add_func("/window/terminal-tab-top", test_terminal_tab_top);
  g_test_add_func("/window/terminal-text-scale", test_terminal_text_scale);
  g_test_add_func("/window/thin-layout", test_thin_layout);
  g_test_add_func("/window/shell-control-chars", test_shell_control_chars);
  g_test_add_func("/window/frames", test_frames);
  g_test_add_func("/window/picker-scrolls", test_picker_scrolls);
  g_test_add_func("/window/terminal-keeps-focus", test_terminal_keeps_focus);
  g_test_add_func("/window/drop-markers", test_drop_markers);
  g_test_add_func("/window/drop-split", test_drop_split);
  g_test_add_func("/window/panel-fades", test_panel_fades);
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
