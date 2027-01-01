/*
 * The tabs and the tab groups (see tabs.h; the groups' trees are in groups.c). What an editor tab does is in editor.c; its page
 * is built in editorview.c.
 */
#include "editor/tabs.h"

#include "application/application.h"
#include "application/i18n.h"
#include "editor/gutter/diffgutter.h"
#include "editor/editor.h"
#include "editor/editorview.h"
#include "editor/preview/preview.h"
#include "editor/tabmenu.h"
#include "files/files.h"
#include "files/icons.h"
#include "files/opentabs.h"
#include "git/compare.h"
#include "ipc/socket.h"
#include "popups/contextmenu.h"
#include "project/project.h"
#include "project/session.h"
#include "window/hints.h"
#include "window/palette.h"
#include "window/statusbar.h"
#include "lsp/problems.h"
#include "lsp/symbols/outline.h"
#include "plugins/views.h"

#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <string.h>

/* The page went (its tab closed, or t-code quits): frees everything the tab holds. */
static void tab_free(Tab *tab)
{
  socket_editor_closed(tab);
  if (tab->kind == TAB_EDITOR && tab->path && !tab->compare.with && tab->view)
    socket_did_close(tab->app, tab->path);
  if (tab->preview)
    preview_free(tab->preview);
  editor_view_free(tab->view);
  g_clear_object(&tab->item);
  g_free(tab->compare.with);
  g_free(tab->compare.title);
  g_free(tab->path);
  g_free(tab);
#ifdef __GLIBC__
  malloc_trim(0); /* glibc keeps what the tab freed: give it back to the system */
#endif
}

/* add_tab() hangs the Tab on its page. */
Tab *tab_of(GtkWidget *page)
{
  return g_object_get_data(G_OBJECT(page), "t-code-tab");
}

/* The group n of the list. */
static GtkNotebook *nth_group(App *t, guint n)
{
  return g_ptr_array_index(t->editors.groups, n);
}

int tab_count(App *t)
{
  int n = 0;

  for (guint g = 0; t->editors.groups && g < t->editors.groups->len; g++)
    n += gtk_notebook_get_n_pages(nth_group(t, g));
  return n;
}

Tab *tab_nth(App *t, int index)
{
  for (guint g = 0; t->editors.groups && g < t->editors.groups->len; g++) {
    int pages = gtk_notebook_get_n_pages(nth_group(t, g));
    if (index < pages)
      return tab_of(gtk_notebook_get_nth_page(nth_group(t, g), index));
    index -= pages;
  }
  return NULL;
}

/* The tab's notebook page: its own, or the comparison holding both sides. */
static GtkWidget *frame_of(Tab *tab)
{
  return tab->frame ? tab->frame : tab->page;
}

GtkNotebook *tab_group(Tab *tab)
{
  App *t = tab->app;

  for (guint g = 1; g < t->editors.groups->len; g++)
    if (gtk_notebook_page_num(nth_group(t, g), frame_of(tab)) >= 0)
      return nth_group(t, g);
  return nth_group(t, 0);
}

gboolean tab_shown(Tab *tab)
{
  GtkNotebook *group = tab_group(tab);

  return gtk_notebook_get_nth_page(group, gtk_notebook_get_current_page(group)) == frame_of(tab);
}

GtkWindow *tab_window(Tab *tab)
{
  GtkRoot *root = gtk_widget_get_root(frame_of(tab));

  return GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : tab->app->window;
}

/* The group's current tab, or NULL. */
static Tab *group_current(GtkNotebook *group)
{
  int current = group ? gtk_notebook_get_current_page(group) : -1;

  return current >= 0 ? tab_of(gtk_notebook_get_nth_page(group, current)) : NULL;
}

Tab *current_tab(App *t)
{
  Tab *tab = group_current(t->editors.active);

  for (guint g = 0; t->editors.groups && g < t->editors.groups->len && !tab; g++)
    tab = group_current(nth_group(t, g));
  return tab;
}

/* path as t-code writes paths (g_free): on Windows with '/' and a capital drive letter, as a debugger
 * or a language server may give it "c:\\dir\\file.py" for the file open as "C:/dir/file.py". */
static char *tab_path(const char *path)
{
#ifdef G_OS_WIN32
  return win32_slashes(g_strdup(path));
#else
  return g_strdup(path);
#endif
}

Tab *find_tab(App *t, TabKind kind, const char *path)
{
  int n = tab_count(t);
  char *wanted = tab_path(path);
  Tab *found = NULL;

  for (int i = 0; i < n && !found; i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind == kind && g_strcmp0(tab->path, wanted) == 0)
      found = tab;
  }
  g_free(wanted);
  return found;
}

gboolean any_unsaved(App *t)
{
  int n = tab_count(t);

  for (int i = 0; i < n; i++)
    if (tab_nth(t, i)->modified)
      return TRUE;
  return FALSE;
}

/* The widget that takes the keyboard in a tab: an editor's text, not the box around it. */
static GtkWidget *focus_widget(Tab *tab)
{
  if (tab->compare.folded)
    tab = tab->compare.folded;
  return tab->source ? GTK_WIDGET(tab->source) : tab->page;
}

/* What an empty group shows, or NULL while it is hidden: the group has tabs, or goes in a moment. */
static GtkWidget *empty_page(GtkNotebook *group)
{
  GtkWidget *page = group ? g_object_get_data(G_OBJECT(group), "t-code-empty") : NULL;

  return page && gtk_widget_get_visible(page) ? page : NULL;
}

void focus_current_tab(App *t)
{
  Tab *tab = current_tab(t);
  GtkWidget *empty = group_count(t) > 1 ? empty_page(t->editors.active) : NULL;

  if (empty)
    gtk_widget_grab_focus(empty);
  else if (tab)
    gtk_widget_grab_focus(focus_widget(tab));
  else
    files_focus(t);
}

void focus_group(App *t, GtkNotebook *group)
{
  if (!group)
    return;
  GtkRoot *window = gtk_widget_get_root(GTK_WIDGET(group));

  t->editors.active = group;
  if (GTK_IS_WINDOW(window) && !gtk_window_is_active(GTK_WINDOW(window)))
    gtk_window_present(GTK_WINDOW(window));
  focus_current_tab(t);
}

void select_tab(Tab *tab)
{
  App *t = tab->app;
  GtkNotebook *group = tab_group(tab);

  gtk_notebook_set_current_page(group, gtk_notebook_page_num(group, frame_of(tab)));
  t->editors.active = group;
  if (!gtk_window_is_active(tab_window(tab)))
    gtk_window_present(tab_window(tab));
  gtk_widget_grab_focus(focus_widget(tab));
}

void step_tab(App *t, int step)
{
  Tab *tab = current_tab(t);

  if (!tab)
    return;
  GtkNotebook *group = tab_group(tab);
  int n = gtk_notebook_get_n_pages(group);
  gtk_notebook_set_current_page(group, (gtk_notebook_get_current_page(group) + step + n) % n);
  focus_current_tab(t);
}

static gboolean drop_buffer(gpointer buffer)
{
  g_object_unref(buffer);
  return G_SOURCE_REMOVE;
}

static void drop_buffer_later(gpointer buffer)
{
  g_idle_add(drop_buffer, buffer);
}

/* A comparison is taken apart before its sides go: neither may reach the other once freed. The completion
 * ends, and the buffer stays until the completion is finalized: a provider's answer still on its way
 * (they come back from the main loop, also an error at once) lets go of the last completion context
 * after the tab, and that context deletes its marks just after letting go of the completion; with the
 * buffer gone GTK found them deleted ("assertion '!gtk_text_mark_get_deleted (mark)' failed", a tab closed
 * right after typing). Not a weak reference: those are told at dispose, which the view runs early. */
static void unpair(Tab *tab)
{
  if (tab->kind == TAB_EDITOR && tab->source) {
    GtkSourceCompletion *completion = gtk_source_view_get_completion(tab->source);
    gtk_source_completion_hide(completion);
    g_object_set_data_full(G_OBJECT(completion), "t-code-buffer", g_object_ref(tab->buffer), drop_buffer_later);
  }
  if (!tab->compare.old_side)
    return;
  unsync_scroll(tab);
  diff_gutter_pair(tab, NULL);
}

void remove_tab(Tab *tab)
{
  App *t = tab->app;
  GtkNotebook *group = tab_group(tab);

  unpair(tab);
  gtk_notebook_remove_page(group, gtk_notebook_page_num(group, frame_of(tab))); /* both sides of a comparison */
  problems_update(t);
  focus_current_tab(t);
}

/* Editors ask about unsaved changes first. */
static void close_tab(Tab *tab)
{
  if (tab->kind != TAB_EDITOR) {
    remove_tab(tab);
    return;
  }
  select_tab(tab);
  quit_editor(tab);
}

void close_all_tabs(App *t)
{
  gboolean closing = t->closing;

  t->closing = TRUE; /* quiet while the tabs go */
  for (guint g = 0; g < t->editors.groups->len; g++)
    while (gtk_notebook_get_n_pages(nth_group(t, g)) > 0) {
      unpair(tab_of(gtk_notebook_get_nth_page(nth_group(t, g), 0)));
      gtk_notebook_remove_page(nth_group(t, g), 0);
    }
  t->closing = closing;
  open_tabs_changed(t); /* it was quiet meanwhile */
  if (!closing)
    problems_update(t);
  if (!closing && t->editors.second) /* empty now */
    gtk_window_close(t->editors.second);
}

/* Labels ------------------------------------------------------------------------------------- */

void update_tab_label(Tab *tab)
{
  char *name;

  if (!tab->label) /* a comparison's right side: the left one's label is the page's */
    return;
  name = view_title(tab)      ? g_strdup(view_title(tab))
         : tab->compare.title ? g_strdup(tab->compare.title)
                              : g_path_get_basename(tab->path);
  if (tab->compare.old_side) { /* "editor.c ↔ a86a89b" */
    const char *other = tab->compare.old_side->compare.title ? tab->compare.old_side->compare.title : "";
    const char *at = strstr(other, " @ ");
    char *both = g_strdup_printf("%s ↔ %s", name, at ? at + 3 : other);
    g_free(name);
    name = both;
  }
  char *text = tab->kind == TAB_VIEW                              ? g_strdup(name)
               : tab->kind == TAB_PREVIEW && !is_image(tab->path) ? g_strdup_printf(_("Preview %s"), name)
               : tab->kind == TAB_PREVIEW ? g_strdup(name)
                                          : g_strdup_printf("%s%s%s", tab->modified ? "● " : "", name,
                                                            tab->view && tab->view->deleted ? _(" (deleted)") : "");

  gtk_label_set_text(tab->label, text);
  if (tab->icon) { /* the file's, in the color theme's light or dark set; none for a plugin's view */
    char *base = g_path_get_basename(tab->compare.with ? tab->compare.with : tab->path);
    gtk_image_set_from_icon_name(tab->icon, file_icon(base, FALSE, FALSE)->name[palette_light()]);
    gtk_widget_set_visible(GTK_WIDGET(tab->icon), tab->kind != TAB_VIEW);
    g_free(base);
  }
  if (tab->temporary)
    gtk_widget_add_css_class(GTK_WIDGET(tab->label), "temporary"); /* in italics */
  else
    gtk_widget_remove_css_class(GTK_WIDGET(tab->label), "temporary");
  gtk_widget_set_tooltip_text(gtk_widget_get_parent(GTK_WIDGET(tab->label)), tab->path);
  open_tabs_changed(tab->app);      /* "●", italics */
  if (tab->app->project.files_only) /* the title bar shows a single file's tab text */
    update_editor_area(tab->app);
  g_free(text);
  g_free(name);
}

/* A middle click on a tab's label closes it, like in a browser. */
static void on_tab_middle_click(GtkGestureClick *gesture G_GNUC_UNUSED, int n_press G_GNUC_UNUSED,
                                double x G_GNUC_UNUSED, double y G_GNUC_UNUSED, Tab *tab)
{
  close_tab(tab);
}

/* A click on a tab shows it; a double click on a temporary one keeps it. */
static void on_tab_click(GtkGestureClick *gesture G_GNUC_UNUSED, int n_press, double x G_GNUC_UNUSED,
                         double y G_GNUC_UNUSED, Tab *tab)
{
  if (n_press == 1)
    select_tab(tab);
  else if (n_press == 2)
    keep_tab(tab);
}

/* A tab is dragged: what is carried is the Tab itself (drops look it up among the open tabs). */
static GdkContentProvider *on_tab_drag(GtkDragSource *source, double x G_GNUC_UNUSED, double y G_GNUC_UNUSED, Tab *tab)
{
  GdkPaintable *icon = gtk_widget_paintable_new(tab->item);

  gtk_drag_source_set_icon(source, icon, 0, 0);
  g_object_unref(icon);
  return gdk_content_provider_new_typed(G_TYPE_POINTER, tab);
}

/* A right click on a tab: its menu (tabmenu.c). */
static void on_tab_menu(GtkWidget *widget, double x, double y, gpointer tab)
{
  tab_menu(tab, widget, x, y);
}

/* A tab in the strip: its name (update_tab_label fills it) and a close button. */
static GtkWidget *tab_label(Tab *tab)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  GtkWidget *close = gtk_button_new_from_icon_name("tcode-close-symbolic");
  GtkGesture *middle = gtk_gesture_click_new(), *click = gtk_gesture_click_new();
  GtkDragSource *drag = gtk_drag_source_new();

  gtk_widget_add_css_class(box, "tcode-tab");
  tab->icon = GTK_IMAGE(gtk_image_new());
  gtk_box_append(GTK_BOX(box), GTK_WIDGET(tab->icon));
  tab->label = GTK_LABEL(gtk_label_new(NULL));
  gtk_box_append(GTK_BOX(box), GTK_WIDGET(tab->label));
  gtk_button_set_has_frame(GTK_BUTTON(close), FALSE);
  gtk_widget_set_focusable(close, FALSE);
  gtk_widget_set_valign(close, GTK_ALIGN_CENTER);
  g_signal_connect_swapped(close, "clicked", G_CALLBACK(close_tab), tab);
  gtk_box_append(GTK_BOX(box), close);

  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), GDK_BUTTON_MIDDLE);
  g_signal_connect(middle, "pressed", G_CALLBACK(on_tab_middle_click), tab);
  gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(middle));
  g_signal_connect(click, "pressed", G_CALLBACK(on_tab_click), tab);
  gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(click));
  gtk_drag_source_set_actions(drag, GDK_ACTION_MOVE);
  g_signal_connect(drag, "prepare", G_CALLBACK(on_tab_drag), tab);
  gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(drag));
  context_menu_attach(box, on_tab_menu, tab);
  return box;
}

/* Adding and moving -------------------------------------------------------------------------- */

/* Puts a page into a group at position (-1: the end) and shows it; its tab goes into the group's
 * strip (sync_strip, from page-added). */
static void insert_page(GtkNotebook *group, GtkWidget *page, int position)
{
  gtk_notebook_set_current_page(group, gtk_notebook_insert_page(group, page, NULL, position));
}

/* Adds page as a tab of the active group, right after its current tab, and switches to it. */
Tab *add_tab(App *t, TabKind kind, GtkWidget *page, const char *path)
{
  GtkNotebook *group = t->editors.active;
  Tab *tab = g_new0(Tab, 1);

  tab->app = t;
  tab->kind = kind;
  tab->page = page;
  tab->path = tab_path(path);
  g_object_set_data_full(G_OBJECT(page), "t-code-tab", tab, (GDestroyNotify)tab_free);
  tab->item = g_object_ref_sink(tab_label(tab)); /* the tab's: it moves between strips */
  update_tab_label(tab);
  insert_page(group, page, gtk_notebook_get_current_page(group) + 1);
  application_trim_later(); /* what loading it frees */
  return tab;
}

Tab *temporary_tab(App *t G_GNUC_UNUSED, GtkNotebook *group)
{
  for (int i = 0; i < gtk_notebook_get_n_pages(group); i++) {
    Tab *tab = tab_of(gtk_notebook_get_nth_page(group, i));
    if (tab->temporary)
      return tab;
  }
  return NULL;
}

void keep_tab(Tab *tab)
{
  if (!tab->temporary)
    return;
  tab->temporary = FALSE;
  update_tab_label(tab);
}

int tab_position(Tab *tab)
{
  return gtk_notebook_page_num(tab_group(tab), frame_of(tab));
}

void set_tab_position(Tab *tab, int position)
{
  gtk_notebook_reorder_child(tab_group(tab), frame_of(tab), position);
}

/* The two sides share the width until the user moves the handle. */
static void on_max_position(GtkPaned *paned, GParamSpec *pspec G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  int max = 0;

  g_object_get(paned, "max-position", &max, NULL);
  if (max <= 0)
    return;
  gtk_paned_set_position(paned, max / 2);
  g_signal_handlers_disconnect_by_func(paned, on_max_position, NULL);
}

void join_tabs(Tab *left, Tab *right)
{
  GtkNotebook *group = tab_group(left), *right_group = tab_group(right);
  int position = tab_position(left);
  GtkPaned *paned = GTK_PANED(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL));

  g_object_ref(left->page);
  g_object_ref(right->page);
  gtk_notebook_remove_page(right_group, gtk_notebook_page_num(right_group, right->page));
  right->label = NULL; /* went with its notebook page */
  gtk_notebook_remove_page(group, gtk_notebook_page_num(group, left->page));
  gtk_paned_set_start_child(paned, left->page);
  gtk_paned_set_end_child(paned, right->page);
  gtk_paned_set_shrink_start_child(paned, FALSE);
  gtk_paned_set_shrink_end_child(paned, FALSE);
  g_signal_connect(paned, "notify::max-position", G_CALLBACK(on_max_position), NULL);
  g_object_set_data(G_OBJECT(paned), "t-code-tab", left); /* tab_of(): the left side */
  left->frame = GTK_WIDGET(paned);
  left->compare.old_side = right;
  insert_page(group, left->frame, position);
  update_tab_label(left);
  g_object_unref(right->page);
  g_object_unref(left->page);
}

Tab *detached_tab(App *t, TabKind kind, GtkWidget *page)
{
  Tab *tab = g_new0(Tab, 1);

  tab->app = t;
  tab->kind = kind;
  tab->page = page;
  g_object_set_data_full(G_OBJECT(page), "t-code-tab", tab, (GDestroyNotify)tab_free);
  return tab;
}

#define SIDES "t-code-sides" /* a comparison's frame: its sides' pages while others show */

void comparison_show(Tab *left, GtkWidget *start, GtkWidget *end)
{
  GtkPaned *paned = GTK_PANED(left->frame);
  GPtrArray *sides = g_object_get_data(G_OBJECT(paned), SIDES);

  if (start && !sides) { /* the frame's references to the sides go with it, or when they come back */
    sides = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(sides, g_object_ref(left->page));
    g_ptr_array_add(sides, g_object_ref(left->compare.old_side->page));
    g_object_set_data_full(G_OBJECT(paned), SIDES, sides, (GDestroyNotify)g_ptr_array_unref);
  }
  if (!start && !sides)
    return;
  gtk_paned_set_start_child(paned, start ? start : left->page);
  gtk_paned_set_end_child(paned, start ? end : left->compare.old_side->page);
  if (!start)
    g_object_set_data(G_OBJECT(paned), SIDES, NULL);
}

/* Moves a tab (with its editor) to the end of another group. */
void move_tab(Tab *tab, GtkNotebook *to)
{
  GtkNotebook *from = tab_group(tab);
  GtkWidget *frame = frame_of(tab);

  if (from == to || !to)
    return;
  g_object_ref(frame);
  gtk_notebook_remove_page(from, gtk_notebook_page_num(from, frame));
  insert_page(to, frame, -1);
  g_object_unref(frame);
}

void shift_tab(App *t, int step)
{
  Tab *tab = current_tab(t);

  if (!tab)
    return;
  int position = tab_position(tab) + step;
  if (position >= 0 && position < gtk_notebook_get_n_pages(tab_group(tab)))
    set_tab_position(tab, position);
}

/* The group step places after the active one, going round. */
static GtkNotebook *group_after(App *t, int step)
{
  int groups = group_count(t);

  return groups ? group_nth(t, (group_index(t, t->editors.active) + step + groups) % groups) : NULL;
}

void step_group(App *t, int step)
{
  focus_group(t, group_after(t, step));
}

void move_tab_to_group(App *t, int step)
{
  GtkNotebook *group = t->editors.active;
  Tab *tab = group_current(group); /* not current_tab(): in an empty group that is another one's */

  if (!tab || (group_count(t) == 1 && gtk_notebook_get_n_pages(group) == 1))
    return;
  move_tab(tab, group_count(t) > 1 ? group_after(t, step) : split_group(group, step > 0 ? SPLIT_RIGHT : SPLIT_LEFT));
  select_tab(tab);
}

void last_tab(App *t)
{
  Tab *now = group_current(t->editors.active), *last = NULL;

  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    if (tab != now && (!now || frame_of(tab) != frame_of(now)) && (!last || tab->used > last->used))
      last = tab;
  }
  if (last)
    select_tab(last);
}

/* Groups ------------------------------------------------------------------------------------- */

/* A group's empty page shows while it has no tabs, unless the group goes in a moment (its last tab closed). */
static void show_empty_page(GtkNotebook *group)
{
  GtkWidget *page = g_object_get_data(G_OBJECT(group), "t-code-empty");

  if (page)
    gtk_widget_set_visible(page,
                           gtk_notebook_get_n_pages(group) == 0 && !g_object_get_data(G_OBJECT(group), "t-code-going"));
}

static void forget_empty_page(GtkNotebook *group)
{
  g_object_set_data(G_OBJECT(group), "t-code-empty", NULL);
}

/* A group without tabs goes once the change is over (another tab may come in first). */
static gboolean close_if_empty(gpointer data)
{
  g_object_set_data(G_OBJECT(data), "t-code-going", NULL);
  close_group_if_empty(data);
  show_empty_page(data); /* its window's only group stays */
  g_object_unref(data);
  return G_SOURCE_REMOVE;
}

/* The socket's subscribers hear which file is active now (tab: the active one). */
static void tell_active(App *t, Tab *tab)
{
  socket_active_changed(t, tab && tab->kind == TAB_EDITOR ? tab->path : NULL);
  preview_follow_editor(t, tab);
}

/* What follows the current tab hears of it. */
static void tell_current(App *t)
{
  update_status(t);
  update_title(t); /* files alone: the window is named after the current file */
  outline_show_tab(t);
  tell_active(t, current_tab(t));
  problems_update(t); /* the files on screen come first there */
}

void tabs_hold(App *t)
{
  t->editors.held++;
}

void tabs_release(App *t)
{
  if (--t->editors.held == 0 && !t->closing)
    tell_current(t);
}

/* A tab was added to or removed from a group. */
static void on_tabs_changed(GtkNotebook *group, GtkWidget *child G_GNUC_UNUSED, guint index G_GNUC_UNUSED, App *t)
{
  if (t->closing)
    return;
  session_save_later(t);
  update_editor_area(t);
  if (!t->editors.held) {
    update_status(t);
    outline_show_tab(t);
  }
  if (gtk_notebook_get_n_pages(group) == 0) {
    g_object_set_data(G_OBJECT(group), "t-code-going", GINT_TO_POINTER(1));
    g_idle_add(close_if_empty, g_object_ref(group));
  }
  show_empty_page(group);
}

/* A group's notebook goes: it is no longer counted. */
static void on_group_destroy(GtkNotebook *group, App *t)
{
  if (!t->editors.groups)
    return;
  g_ptr_array_remove(t->editors.groups, group);
  if (t->editors.active == group)
    t->editors.active = t->editors.groups->len ? nth_group(t, 0) : NULL;
}

/* tab is the active one now: last_tab() goes by the order. A count, not a time: two in one tick differ. */
static void mark_used(Tab *tab)
{
  static gint64 count;

  if (tab)
    tab->used = ++count;
}

/* Another tab became the current one of a group: that group is the active one now. Connected after the
 * notebook's own handler, so that current_tab() is the new tab (the outline and status bar read it). */
static void on_tab_switched(GtkNotebook *group, GtkWidget *page, guint index G_GNUC_UNUSED, App *t)
{
  if (t->closing) /* the groups give up their pages as the window goes: the panels may be gone */
    return;
  Tab *tab = tab_of(page);
  t->editors.active = group;
  mark_used(tab);
  session_save_later(t);
  if (tab && tab->kind == TAB_EDITOR && !tab->view)
    return; /* open_editor is still building it (add_tab shows it first): it tells them once done */
  if (!t->editors.held)
    tell_current(t);
}

/* The keyboard went into a group, its tab or its empty page: it is the active one (new tabs go there). */
static void on_group_focus(GtkEventControllerFocus *focus, App *t)
{
  t->editors.active = g_object_get_data(G_OBJECT(focus), "t-code-group");
  mark_used(group_current(t->editors.active));
  if (t->editors.held)
    return;
  update_status(t);
  tell_active(t, current_tab(t));
}

/* The tab strip ------------------------------------------------------------------------------ */

/* GtkNotebook's own tabs scroll with arrows only: each group shows its notebook's pages in a strip of
 * its own instead, a box in a scrolled window (a thin scrollbar, the wheel scrolls it sideways). The
 * notebook keeps the pages and their order; the strip follows it. */

static GtkWidget *strip_of(GtkNotebook *group)
{
  return g_object_get_data(G_OBJECT(group), "t-code-strip");
}

/* Scrolls the strip to show the current tab (once the strip is laid out). */
static gboolean reveal_current(gpointer data)
{
  GtkNotebook *group = data;
  GtkWidget *strip = strip_of(group);
  int current = gtk_notebook_get_current_page(group);
  Tab *tab = current >= 0 ? tab_of(gtk_notebook_get_nth_page(group, current)) : NULL;
  graphene_rect_t bounds;

  g_object_set_data(G_OBJECT(group), "t-code-reveal", NULL);
  if (strip && tab && gtk_widget_compute_bounds(tab->item, strip, &bounds)) {
    GtkWidget *scrolled = gtk_widget_get_ancestor(strip, GTK_TYPE_SCROLLED_WINDOW);
    GtkAdjustment *sideways = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scrolled));
    double value = gtk_adjustment_get_value(sideways), page = gtk_adjustment_get_page_size(sideways);
    if (bounds.origin.x < value)
      gtk_adjustment_set_value(sideways, bounds.origin.x);
    else if (bounds.origin.x + bounds.size.width > value + page)
      gtk_adjustment_set_value(sideways, bounds.origin.x + bounds.size.width - page);
  }
  g_object_unref(group);
  return G_SOURCE_REMOVE;
}

/* Makes the strip hold the notebook's tabs in its order, the current one checked. */
static void sync_strip(GtkNotebook *group)
{
  GtkWidget *strip = strip_of(group), *previous = NULL;
  int n = gtk_notebook_get_n_pages(group), current = gtk_notebook_get_current_page(group);
  GHashTable *items = g_hash_table_new(NULL, NULL);

  if (!strip)
    return;
  for (int i = 0; i < n; i++)
    g_hash_table_add(items, tab_of(gtk_notebook_get_nth_page(group, i))->item);
  for (GtkWidget *w = gtk_widget_get_first_child(strip), *next; w; w = next) {
    next = gtk_widget_get_next_sibling(w);
    if (!g_hash_table_contains(items, w)) /* closed, or moved to another group */
      gtk_box_remove(GTK_BOX(strip), w);
  }
  for (int i = 0; i < n; i++) {
    GtkWidget *item = tab_of(gtk_notebook_get_nth_page(group, i))->item;
    if (gtk_widget_get_parent(item) != strip) {
      if (gtk_widget_get_parent(item)) /* still in the group it comes from */
        gtk_box_remove(GTK_BOX(gtk_widget_get_parent(item)), item);
      gtk_box_append(GTK_BOX(strip), item);
    }
    gtk_box_reorder_child_after(GTK_BOX(strip), item, previous);
    if (i == current)
      gtk_widget_set_state_flags(item, GTK_STATE_FLAG_CHECKED, FALSE);
    else
      gtk_widget_unset_state_flags(item, GTK_STATE_FLAG_CHECKED);
    previous = item;
  }
  g_hash_table_destroy(items);
  open_tabs_changed(g_object_get_data(G_OBJECT(group), "t-code-app"));
  if (!g_object_get_data(G_OBJECT(group), "t-code-reveal")) {
    g_object_set_data(G_OBJECT(group), "t-code-reveal", GINT_TO_POINTER(1));
    g_idle_add(reveal_current, g_object_ref(group));
  }
}

static void on_strip_laid_out(GtkNotebook *group)
{
  if (!g_object_get_data(G_OBJECT(group), "t-code-reveal")) {
    g_object_set_data(G_OBJECT(group), "t-code-reveal", GINT_TO_POINTER(1));
    g_idle_add(reveal_current, g_object_ref(group));
  }
}

static void on_pages_changed(GtkNotebook *group)
{
  sync_strip(group);
}

/* The current page changes once the signal is done: the strip follows after it. */
static void on_page_switched(GtkNotebook *group)
{
  sync_strip(group);
}

/* The wheel scrolls the strip sideways (it has no vertical scrolling for the wheel to do). */
static gboolean on_strip_wheel(GtkEventControllerScroll *wheel, double dx, double dy, gpointer data G_GNUC_UNUSED)
{
  GtkWidget *scrolled = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(wheel));
  GtkAdjustment *sideways = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scrolled));
  double step = gtk_event_controller_scroll_get_unit(wheel) == GDK_SCROLL_UNIT_WHEEL ? 40 : 1;

  gtk_adjustment_set_value(sideways, gtk_adjustment_get_value(sideways) + (dy + dx) * step);
  return TRUE;
}

GtkWidget *strip_widget(GtkNotebook *group)
{
  GtkWidget *strip = strip_of(group);

  return strip ? gtk_widget_get_ancestor(strip, GTK_TYPE_SCROLLED_WINDOW) : NULL;
}

/* Before the first tab whose middle is right of x; line_x: where that is (the gap before it, or the
 * end of the last tab), in strip_widget()'s coordinates. */
int strip_drop_position(GtkNotebook *group, double x, double *line_x)
{
  GtkWidget *strip = strip_of(group), *scrolled = strip_widget(group);
  graphene_point_t at;
  int position = 0;
  double line = 0;

  if (!strip || !gtk_widget_compute_point(scrolled, strip, &GRAPHENE_POINT_INIT(x, 0), &at))
    return gtk_notebook_get_n_pages(group);
  for (GtkWidget *w = gtk_widget_get_first_child(strip); w; w = gtk_widget_get_next_sibling(w), position++) {
    graphene_rect_t bounds;
    if (!gtk_widget_compute_bounds(w, strip, &bounds))
      continue;
    line = bounds.origin.x;
    if (at.x < bounds.origin.x + bounds.size.width / 2)
      break;
    line = bounds.origin.x + bounds.size.width;
  }
  if (line_x) { /* back to the scrolled window's coordinates */
    graphene_point_t back;
    *line_x = gtk_widget_compute_point(strip, scrolled, &GRAPHENE_POINT_INIT(line, 0), &back) ? back.x : line;
  }
  return position;
}

/* The strip goes before its notebook when a window closes: the notebook's last page-removed signals
 * must not reach it. */
static void forget_strip(GtkNotebook *group)
{
  g_object_set_data(G_OBJECT(group), "t-code-strip", NULL);
}

GtkWidget *tab_group_widget(GtkNotebook *group)
{
  return g_object_get_data(G_OBJECT(group), "t-code-group");
}

GtkNotebook *group_of_widget(GtkWidget *widget)
{
  return g_object_get_data(G_OBJECT(widget), "t-code-notebook");
}

/* The keys in effect: looked up each time it shows. */
static void name_empty_keys(GtkLabel *label)
{
  char *open = command_key("Go to File…"), *close = command_key("Close Editor Group");
  GString *text = g_string_new(NULL);

  if (open)
    g_string_append_printf(text, _("%s opens a file here"), open);
  if (close) {
    g_string_append(text, text->len ? "\n" : "");
    g_string_append_printf(text, _("%s closes this group"), close);
  }
  gtk_label_set_text(label, text->len ? text->str : _("Empty editor group"));
  g_string_free(text, TRUE);
  g_free(open);
  g_free(close);
}

static void on_empty_pressed(GtkGestureClick *click)
{
  gtk_widget_grab_focus(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click)));
}

static void follow_focus(App *t, GtkWidget *widget, GtkNotebook *group)
{
  GtkEventController *focus = gtk_event_controller_focus_new();

  g_object_set_data(G_OBJECT(focus), "t-code-group", group);
  g_signal_connect(focus, "enter", G_CALLBACK(on_group_focus), t);
  gtk_widget_add_controller(widget, focus);
}

/* What a group without tabs shows: it takes the keyboard as a tab would, with a frame around it then
 * (window/theme.c), and tells how to fill or close the group. */
static GtkWidget *new_empty_page(App *t, GtkNotebook *group)
{
  GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), *label = gtk_label_new(NULL);
  GtkGesture *click = gtk_gesture_click_new();

  gtk_widget_add_css_class(page, "tcode-empty-group");
  gtk_widget_set_focusable(page, TRUE);
  gtk_widget_add_css_class(label, "dim-label");
  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
  gtk_widget_set_vexpand(label, TRUE);
  gtk_box_append(GTK_BOX(page), label);
  g_signal_connect(label, "map", G_CALLBACK(name_empty_keys), NULL);
  g_signal_connect(click, "pressed", G_CALLBACK(on_empty_pressed), NULL);
  gtk_widget_add_controller(page, GTK_EVENT_CONTROLLER(click));
  follow_focus(t, page, group);
  return page;
}

/* A tab group's notebook (its pages), under its own tab strip; tab_group_widget() holds both, shown
 * and hidden with the notebook. Tabs dragged onto a group land through its tree's drop markers
 * (dropzone.c). */
GtkNotebook *new_tab_group(App *t)
{
  GtkNotebook *group = GTK_NOTEBOOK(gtk_notebook_new());
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), *scrolled = gtk_scrolled_window_new();
  GtkWidget *pages = gtk_overlay_new(), *empty = new_empty_page(t, group);
  GtkWidget *strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkEventController *wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);

  gtk_notebook_set_show_tabs(group, FALSE);
  gtk_notebook_set_show_border(group, FALSE);
  gtk_widget_set_hexpand(GTK_WIDGET(group), TRUE);
  gtk_widget_set_vexpand(GTK_WIDGET(group), TRUE);
  g_object_set_data(G_OBJECT(group), "t-code-app", t);
  g_object_set_data(G_OBJECT(group), "t-code-strip", strip);
  g_object_set_data(G_OBJECT(group), "t-code-tab-bar", scrolled); /* hidden for a single file (groups.c) */
  g_signal_connect_object(strip, "destroy", G_CALLBACK(forget_strip), group, G_CONNECT_SWAPPED);
  g_object_set_data(G_OBJECT(group), "t-code-group", box);
  g_object_set_data(G_OBJECT(box), "t-code-notebook", group);
  g_signal_connect(group, "destroy", G_CALLBACK(on_group_destroy), t);

  gtk_widget_add_css_class(scrolled, "tcode-tabs");
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), strip);
  /* Laid out (tabs added, the window resized): the current tab stays in view. */
  g_signal_connect_object(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scrolled)), "changed",
                          G_CALLBACK(on_strip_laid_out), group, G_CONNECT_SWAPPED);
  gtk_event_controller_set_propagation_phase(wheel, GTK_PHASE_CAPTURE);
  g_signal_connect(wheel, "scroll", G_CALLBACK(on_strip_wheel), NULL);
  gtk_widget_add_controller(scrolled, wheel);
  gtk_box_append(GTK_BOX(box), scrolled);
  gtk_overlay_set_child(GTK_OVERLAY(pages), GTK_WIDGET(group));
  gtk_overlay_add_overlay(GTK_OVERLAY(pages), empty);
  g_object_set_data(G_OBJECT(group), "t-code-empty", empty);
  g_signal_connect_object(empty, "destroy", G_CALLBACK(forget_empty_page), group, G_CONNECT_SWAPPED);
  gtk_box_append(GTK_BOX(box), pages);
  gtk_widget_set_hexpand(box, TRUE);
  gtk_widget_set_vexpand(box, TRUE);
  g_object_bind_property(group, "visible", box, "visible", G_BINDING_SYNC_CREATE);

  g_signal_connect(group, "page-added", G_CALLBACK(on_pages_changed), NULL);
  g_signal_connect(group, "page-removed", G_CALLBACK(on_pages_changed), NULL);
  g_signal_connect(group, "page-reordered", G_CALLBACK(on_pages_changed), NULL);
  g_signal_connect_after(group, "switch-page", G_CALLBACK(on_page_switched), NULL);
  g_signal_connect(group, "page-added", G_CALLBACK(on_tabs_changed), t);
  g_signal_connect(group, "page-removed", G_CALLBACK(on_tabs_changed), t);
  g_signal_connect_after(group, "switch-page", G_CALLBACK(on_tab_switched), t);
  follow_focus(t, GTK_WIDGET(group), group);
  return group;
}
