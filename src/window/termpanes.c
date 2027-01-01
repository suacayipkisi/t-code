/*
 * The Terminal panel's panes (see termpanes.h). A pane is a GtkNotebook without tabs of its own; the tabs in
 * the strip follow the tree (arrange).
 */
#include "window/termpanes.h"

#include <stdlib.h>
#include <string.h>

/* One Terminal panel per process. */
static struct {
  GtkWidget *view, *hint;
  DropMarkers markers;
  GtkNotebook *pane; /* under the pointer */
  graphene_rect_t preview;
  DropZone zone;
} drop;

static gboolean is_pane(GtkWidget *widget)
{
  return gtk_widget_has_css_class(widget, "tcode-terminals");
}

/* The panes in the tree's order (a new array). */
static GPtrArray *panes_of(App *t)
{
  GPtrArray *panes = g_ptr_array_new();

  if (t->shell.root)
    split_collect(t->shell.root, is_pane, panes);
  return panes;
}

int panes_count(App *t)
{
  GPtrArray *panes = panes_of(t);
  int n = (int)panes->len;

  g_ptr_array_unref(panes);
  return n;
}

static GtkNotebook *pane_of(VteTerminal *term)
{
  return GTK_NOTEBOOK(gtk_widget_get_ancestor(GTK_WIDGET(term), GTK_TYPE_NOTEBOOK));
}

static VteTerminal *shown_in(GtkNotebook *pane)
{
  int i = gtk_notebook_get_current_page(pane);

  return i >= 0 ? VTE_TERMINAL(gtk_notebook_get_nth_page(pane, i)) : NULL;
}

GtkWidget *panes_tab(VteTerminal *term)
{
  return g_object_get_data(G_OBJECT(term), "t-code-tab");
}

VteTerminal *panes_current(App *t)
{
  VteTerminal *term = t->shell.active ? shown_in(t->shell.active) : NULL;

  return term ? term : t->shell.term;
}

/* The strip ----------------------------------------------------------------------------------- */

/* The tabs in the panes' order with a line between two panes. The active pane's shown terminal is checked,
 * the other panes' ones are marked as shown. */
static void arrange(App *t)
{
  GtkBox *strip = t->shell.strip_tabs;
  GPtrArray *panes = panes_of(t);
  GtkWidget *last = NULL, *next;

  for (GtkWidget *w = gtk_widget_get_first_child(GTK_WIDGET(strip)); w; w = next) {
    next = gtk_widget_get_next_sibling(w);
    if (GTK_IS_SEPARATOR(w))
      gtk_box_remove(strip, w);
  }
  for (guint i = 0; i < panes->len; i++) {
    GtkNotebook *pane = panes->pdata[i];
    if (i > 0) {
      GtkWidget *line = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
      gtk_box_insert_child_after(strip, line, last);
      last = line;
    }
    for (int n = 0; n < gtk_notebook_get_n_pages(pane); n++) {
      VteTerminal *term = VTE_TERMINAL(gtk_notebook_get_nth_page(pane, n));
      GtkWidget *tab = panes_tab(term);
      gboolean shown = term == shown_in(pane), active = pane == t->shell.active;
      gtk_box_reorder_child_after(strip, tab, last);
      last = tab;
      if (shown && active)
        gtk_widget_set_state_flags(tab, GTK_STATE_FLAG_CHECKED, FALSE);
      else
        gtk_widget_unset_state_flags(tab, GTK_STATE_FLAG_CHECKED);
      if (shown && !active)
        gtk_widget_add_css_class(tab, "shown");
      else
        gtk_widget_remove_css_class(tab, "shown");
    }
  }
  g_ptr_array_unref(panes);
}

static gboolean focus_current(gpointer data)
{
  App *t = data;

  if (!t->closing && t->shell.root && gtk_widget_get_mapped(t->shell.panel))
    gtk_widget_grab_focus(GTK_WIDGET(panes_current(t)));
  return G_SOURCE_REMOVE;
}

void panes_focus_later(App *t)
{
  if (gtk_widget_get_mapped(t->shell.panel))
    g_idle_add(focus_current, t);
}

/* Panes --------------------------------------------------------------------------------------- */

/* Whether the keyboard is in the terminals, or nowhere. */
static gboolean keys_in_terminals(App *t)
{
  GtkRoot *window = gtk_widget_get_root(t->shell.panel);
  GtkWidget *focus = window ? gtk_root_get_focus(window) : NULL;

  return !focus || gtk_widget_is_ancestor(focus, t->shell.panel);
}

/* The keyboard may have gone elsewhere since the page changed (a busy main loop): it stays there. */
static gboolean focus_shown(gpointer data)
{
  App *t = data;

  return !t->closing && t->shell.root && keys_in_terminals(t) ? focus_current(t) : G_SOURCE_REMOVE;
}

/* Another terminal came up in a pane: in the active one it takes the keys, when they were in the terminals:
 * one that closes by itself leaves them in the editor. */
static void on_switch_page(GtkNotebook *pane, GtkWidget *page G_GNUC_UNUSED, guint n G_GNUC_UNUSED, App *t)
{
  if (pane == t->shell.active && gtk_widget_get_mapped(t->shell.panel) && keys_in_terminals(t))
    g_idle_add(focus_shown, t);
}

/* After the page changed: the strip shows which one. */
static void on_page_changed(GtkNotebook *pane G_GNUC_UNUSED, GParamSpec *spec G_GNUC_UNUSED, App *t)
{
  if (t->shell.terms && !t->closing)
    arrange(t);
}

/* The keyboard went into a pane. */
static void on_pane_focus(GtkEventControllerFocus *focus, App *t)
{
  GtkNotebook *pane = GTK_NOTEBOOK(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(focus)));

  if (!t->shell.terms || t->closing || t->shell.active == pane)
    return;
  t->shell.active = pane;
  arrange(t);
}

static GtkWidget *new_pane(gpointer data)
{
  App *t = data;
  GtkWidget *pane = gtk_notebook_new();
  GtkEventController *focus = gtk_event_controller_focus_new();

  gtk_notebook_set_show_tabs(GTK_NOTEBOOK(pane), FALSE);
  gtk_notebook_set_show_border(GTK_NOTEBOOK(pane), FALSE);
  gtk_widget_add_css_class(pane, "tcode-terminals");
  gtk_widget_set_hexpand(pane, TRUE);
  gtk_widget_set_vexpand(pane, TRUE);
  g_signal_connect(pane, "switch-page", G_CALLBACK(on_switch_page), t);
  g_signal_connect(pane, "notify::page", G_CALLBACK(on_page_changed), t);
  g_signal_connect(focus, "enter", G_CALLBACK(on_pane_focus), t);
  gtk_widget_add_controller(pane, focus);
  return pane;
}

static GtkNotebook *split_pane(App *t, GtkNotebook *beside, SplitSide side)
{
  GtkWidget *pane = new_pane(t);

  split_beside(t->shell.root, GTK_WIDGET(beside), pane, side, 0);
  return GTK_NOTEBOOK(pane);
}

/* An empty pane goes, unless it is the only one; the pane beside it becomes the active one when it was. */
static void drop_empty(App *t, GtkNotebook *pane)
{
  GtkWidget *other = split_other(GTK_WIDGET(pane));

  if (gtk_notebook_get_n_pages(pane) > 0 || !other)
    return;
  if (t->shell.active == pane) {
    GPtrArray *near = g_ptr_array_new();
    split_collect(other, is_pane, near);
    t->shell.active = near->pdata[0];
    g_ptr_array_unref(near);
  }
  split_remove(GTK_WIDGET(pane));
}

void panes_add(App *t, VteTerminal *term, GtkWidget *tab, gboolean apart)
{
  g_object_set_data(G_OBJECT(term), "t-code-tab", tab); /* the strip holds it until panes_remove() */
  gtk_box_append(t->shell.strip_tabs, tab);
  if (apart)
    t->shell.active = split_pane(t, t->shell.active, SPLIT_RIGHT);
  gtk_notebook_append_page(t->shell.active, GTK_WIDGET(term), NULL);
  arrange(t);
}

void panes_remove(App *t, VteTerminal *term)
{
  GtkNotebook *pane = pane_of(term);
  GtkWidget *tab = panes_tab(term);

  g_object_set_data(G_OBJECT(term), "t-code-tab", NULL);
  gtk_box_remove(t->shell.strip_tabs, tab);
  gtk_notebook_remove_page(pane, gtk_notebook_page_num(pane, GTK_WIDGET(term)));
  drop_empty(t, pane);
  arrange(t);
}

void panes_show(App *t, VteTerminal *term)
{
  GtkNotebook *pane = pane_of(term);

  t->shell.active = pane;
  gtk_notebook_set_current_page(pane, gtk_notebook_page_num(pane, GTK_WIDGET(term)));
  arrange(t);
}

/* term goes to position (-1: the end) in pane to, its shell and what it shows as they are. */
static void place(App *t, VteTerminal *term, GtkNotebook *to, int position)
{
  GtkNotebook *from = pane_of(term);

  if (from == to) {
    gtk_notebook_reorder_child(to, GTK_WIDGET(term), position);
    return;
  }
  GtkWidget *focus = split_hold_focus(t->shell.root);
  g_object_ref(term);
  gtk_notebook_detach_tab(from, GTK_WIDGET(term));
  gtk_notebook_insert_page(to, GTK_WIDGET(term), NULL, position);
  g_object_unref(term);
  drop_empty(t, from);
  split_give_back_focus(focus);
}

/* Dragging over the panes ---------------------------------------------------------------------- */

/* Only a terminal that is still open. */
static VteTerminal *open_term(App *t, gpointer term)
{
  return term && t->shell.terms && g_ptr_array_find(t->shell.terms, term, NULL) ? term : NULL;
}

DropZone panes_hover(App *t, VteTerminal *term, double x, double y)
{
  graphene_rect_t area, room;
  GtkWidget *under = gtk_widget_pick(drop.view, x, y, GTK_PICK_DEFAULT);

  while (under && under != drop.view && !is_pane(under))
    under = gtk_widget_get_parent(under);
  drop.zone = DROP_NONE;
  drop.pane = under && under != drop.view ? GTK_NOTEBOOK(under) : NULL;
  if (!drop.pane) { /* between two panes: the markers stay where they are */
    gtk_widget_queue_draw(drop.hint);
    return DROP_NONE;
  }
  if (!gtk_widget_compute_bounds(t->shell.root, drop.view, &area) ||
      !gtk_widget_compute_bounds(under, drop.view, &room))
    return DROP_NONE;
  /* splitting off a pane's only terminal would leave an empty one behind */
  gboolean alone = term && pane_of(term) == drop.pane && gtk_notebook_get_n_pages(drop.pane) == 1;
  drop_markers_place(&drop.markers, &room, &area, !alone, panes_count(t) > 1);
  drop.zone = drop_marker_at(&drop.markers, x, y);
  if (drop.zone != DROP_NONE)
    drop_zone_preview(drop.zone, &room, &area, &drop.preview);
  gtk_widget_set_visible(drop.hint, TRUE);
  gtk_widget_queue_draw(drop.hint);
  return drop.zone;
}

static void hide_markers(void)
{
  drop.zone = DROP_NONE;
  drop.markers = (DropMarkers){ 0 };
  gtk_widget_set_visible(drop.hint, FALSE);
}

gboolean panes_drop(App *t, VteTerminal *term, double x, double y)
{
  DropZone zone = (term = open_term(t, term)) ? panes_hover(t, term, x, y) : DROP_NONE;
  GtkNotebook *to = drop.pane;

  hide_markers();
  if (zone == DROP_NONE)
    return FALSE;
  if (zone >= DROP_EDGE_LEFT) {
    GtkWidget *pane = new_pane(t);
    split_beside(t->shell.root, split_root_child(t->shell.root), pane, drop_zone_side(zone), 1.0 / 3);
    to = GTK_NOTEBOOK(pane);
  } else if (zone != DROP_CENTER) {
    to = split_pane(t, to, drop_zone_side(zone));
  }
  place(t, term, to, -1);
  panes_show(t, term);
  panes_focus_later(t);
  return TRUE;
}

gboolean panes_marker(App *t G_GNUC_UNUSED, DropZone zone, double *x, double *y)
{
  graphene_point_t middle;

  if (zone < DROP_CENTER || zone >= DROP_MARKERS || !drop.markers.shown[zone])
    return FALSE;
  graphene_rect_get_center(&drop.markers.rect[zone], &middle);
  *x = middle.x;
  *y = middle.y;
  return TRUE;
}

static void draw(GtkDrawingArea *area, cairo_t *cr, int width G_GNUC_UNUSED, int height G_GNUC_UNUSED,
                 gpointer data G_GNUC_UNUSED)
{
  drop_markers_draw(GTK_WIDGET(area), cr, &drop.markers, drop.zone, &drop.preview);
}

/* The terminal being dragged, once its value has come (NULL before). */
static VteTerminal *dragged(GtkDropTarget *target, App *t)
{
  const GValue *value = gtk_drop_target_get_value(target);

  return value ? open_term(t, g_value_get_object(value)) : NULL;
}

static GdkDragAction on_motion(GtkDropTarget *target, double x, double y, App *t)
{
  return panes_hover(t, dragged(target, t), x, y) != DROP_NONE ? GDK_ACTION_MOVE : 0;
}

static void on_leave(GtkDropTarget *target G_GNUC_UNUSED, App *t G_GNUC_UNUSED)
{
  hide_markers();
}

static gboolean on_drop(GtkDropTarget *target G_GNUC_UNUSED, const GValue *value, double x, double y, App *t)
{
  return panes_drop(t, g_value_get_object(value), x, y);
}

/* Dragging along the strip --------------------------------------------------------------------- */

/* The tab a drop at x lands beside, and on which side of it. */
static VteTerminal *beside_at(App *t, double x, gboolean *after)
{
  VteTerminal *nearest = NULL;

  *after = FALSE;
  for (GtkWidget *w = gtk_widget_get_first_child(GTK_WIDGET(t->shell.strip_tabs)); w;
       w = gtk_widget_get_next_sibling(w)) {
    graphene_rect_t r;
    if (GTK_IS_SEPARATOR(w) || !gtk_widget_compute_bounds(w, GTK_WIDGET(t->shell.strip_tabs), &r))
      continue;
    if (nearest && x < r.origin.x)
      break;
    nearest = g_object_get_data(G_OBJECT(w), "t-code-terminal");
    *after = x >= r.origin.x + r.size.width / 2;
  }
  return nearest;
}

static void mark_strip(App *t, VteTerminal *beside, gboolean after)
{
  for (GtkWidget *w = gtk_widget_get_first_child(GTK_WIDGET(t->shell.strip_tabs)); w;
       w = gtk_widget_get_next_sibling(w)) {
    gtk_widget_remove_css_class(w, "drop-before");
    gtk_widget_remove_css_class(w, "drop-after");
  }
  if (beside)
    gtk_widget_add_css_class(panes_tab(beside), after ? "drop-after" : "drop-before");
}

gboolean panes_drop_on_strip(App *t, VteTerminal *term, double x)
{
  gboolean after;
  VteTerminal *beside = beside_at(t, x, &after);

  mark_strip(t, NULL, FALSE);
  if (!(term = open_term(t, term)) || !beside)
    return FALSE;
  if (beside != term) {
    GtkNotebook *to = pane_of(beside);
    int position = gtk_notebook_page_num(to, GTK_WIDGET(beside)) + after;
    if (pane_of(term) == to && gtk_notebook_page_num(to, GTK_WIDGET(term)) < position)
      position--; /* it leaves its place first */
    place(t, term, to, position);
  }
  panes_show(t, term);
  panes_focus_later(t);
  return TRUE;
}

static GdkDragAction on_strip_motion(GtkDropTarget *target G_GNUC_UNUSED, double x, double y G_GNUC_UNUSED, App *t)
{
  gboolean after;
  VteTerminal *beside = beside_at(t, x, &after);

  mark_strip(t, beside, after);
  return beside ? GDK_ACTION_MOVE : 0;
}

static void on_strip_leave(GtkDropTarget *target G_GNUC_UNUSED, App *t)
{
  mark_strip(t, NULL, FALSE);
}

static gboolean on_strip_drop(GtkDropTarget *target G_GNUC_UNUSED, const GValue *value, double x,
                              double y G_GNUC_UNUSED, App *t)
{
  return panes_drop_on_strip(t, g_value_get_object(value), x);
}

GtkWidget *panes_new(App *t)
{
  GtkDropTarget *target = gtk_drop_target_new(VTE_TYPE_TERMINAL, GDK_ACTION_MOVE);
  GtkDropTarget *strip = gtk_drop_target_new(VTE_TYPE_TERMINAL, GDK_ACTION_MOVE);

  t->shell.root = split_root_new();
  t->shell.active = GTK_NOTEBOOK(new_pane(t));
  split_beside(t->shell.root, NULL, GTK_WIDGET(t->shell.active), SPLIT_RIGHT, 0);

  drop.view = gtk_overlay_new();
  gtk_widget_add_css_class(drop.view, "tcode-terminal-panes");
  drop.hint = gtk_drawing_area_new();
  gtk_overlay_set_child(GTK_OVERLAY(drop.view), t->shell.root);
  gtk_widget_add_css_class(drop.hint, "tcode-drop-hint");
  gtk_widget_set_can_target(drop.hint, FALSE);
  gtk_widget_set_visible(drop.hint, FALSE);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(drop.hint), draw, NULL, NULL);
  gtk_overlay_add_overlay(GTK_OVERLAY(drop.view), drop.hint);

  gtk_drop_target_set_preload(target, TRUE); /* the terminal is known while it moves: its own pane's sides */
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(target), GTK_PHASE_CAPTURE); /* before VTE's own */
  g_signal_connect(target, "enter", G_CALLBACK(on_motion), t);
  g_signal_connect(target, "motion", G_CALLBACK(on_motion), t);
  g_signal_connect(target, "leave", G_CALLBACK(on_leave), t);
  g_signal_connect(target, "drop", G_CALLBACK(on_drop), t);
  gtk_widget_add_controller(drop.view, GTK_EVENT_CONTROLLER(target));

  g_signal_connect(strip, "enter", G_CALLBACK(on_strip_motion), t);
  g_signal_connect(strip, "motion", G_CALLBACK(on_strip_motion), t);
  g_signal_connect(strip, "leave", G_CALLBACK(on_strip_leave), t);
  g_signal_connect(strip, "drop", G_CALLBACK(on_strip_drop), t);
  gtk_widget_add_controller(GTK_WIDGET(t->shell.strip_tabs), GTK_EVENT_CONTROLLER(strip));
  return drop.view;
}

/* Keeping them -------------------------------------------------------------------------------- */

char *panes_write(App *t, GPtrArray *terms)
{
  GPtrArray *panes = panes_of(t);
  char *tree = split_write(t->shell.root, is_pane, 'x');
  GString *text = g_string_new(tree);
  gboolean plain = panes->len == 1;
  guint expected = 0;

  for (guint i = 0; i < panes->len; i++) {
    GtkNotebook *pane = panes->pdata[i];
    const char *before = " ";
    for (int n = 0; n < gtk_notebook_get_n_pages(pane); n++) {
      guint at;
      if (!g_ptr_array_find(terms, gtk_notebook_get_nth_page(pane, n), &at))
        continue;
      plain = plain && at == expected++;
      g_string_append_printf(text, "%s%u", before, at);
      before = ",";
    }
    if (*before == ' ') /* only terminals that are not kept */
      g_string_append(text, " -");
  }
  g_free(tree);
  g_ptr_array_unref(panes);
  return g_string_free(text, plain);
}

void panes_read(App *t, GPtrArray *terms, const char *text)
{
  char **words = g_strsplit(text ? text : "", " ", -1);
  GtkWidget *root = g_object_ref_sink(split_root_new());
  GPtrArray *panes = g_ptr_array_new();
  gboolean *seen = g_new0(gboolean, terms->len + 1);
  guint placed = 0;
  gboolean ok = words[0] && split_read(root, words[0], 'x', new_pane, t);

  if (ok)
    split_collect(root, is_pane, panes);
  ok = ok && g_strv_length(words) == panes->len + 1;
  for (guint i = 0; ok && i < panes->len; i++) {
    char **places = g_strsplit(words[i + 1], ",", -1);
    for (guint j = 0; ok && places[j] && strcmp(places[j], "-") != 0; j++) {
      guint64 at;
      ok = g_ascii_string_to_unsigned(places[j], 10, 0, terms->len - 1, &at, NULL) && !seen[at];
      if (ok) {
        seen[at] = TRUE;
        placed++;
      }
    }
    g_strfreev(places);
  }
  if (ok && placed == terms->len && placed == t->shell.terms->len) {
    GtkWidget *tree = g_object_ref(split_root_child(root)), *old = split_root_child(t->shell.root);
    GtkWidget *focus = split_hold_focus(t->shell.root);
    /* the new tree beside the old one, whose panes go one by one as they empty */
    gtk_box_remove(GTK_BOX(root), tree);
    split_beside(t->shell.root, old, tree, SPLIT_RIGHT, 0);
    g_object_unref(tree);
    for (guint i = 0; i < panes->len; i++) {
      char **places = g_strsplit(words[i + 1], ",", -1);
      for (guint j = 0; places[j] && strcmp(places[j], "-") != 0; j++)
        place(t, terms->pdata[atoi(places[j])], panes->pdata[i], -1);
      g_strfreev(places);
      gtk_notebook_set_current_page(panes->pdata[i], 0);
    }
    for (guint i = 0; i < panes->len; i++)
      drop_empty(t, panes->pdata[i]);
    split_give_back_focus(focus);
    panes_show(t, shown_in(pane_of(t->shell.term)));
  }
  g_free(seen);
  g_ptr_array_unref(panes);
  g_object_unref(root);
  g_strfreev(words);
}
