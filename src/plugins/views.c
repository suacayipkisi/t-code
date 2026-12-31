/*
 * Plugins' views (see views.h): a page (a vertical box) holding the text (a GtkTextView in a scrolled
 * window, or a Markdown text's preview), and for a view with an input its prompts, busy line and input
 * box under it. The page is the panel of a dock (window.h's add_panel) or of a TAB_VIEW tab. Each is
 * kept by its name, "view:<plugin>/<id>", until its page goes.
 */
#include "plugins/views.h"

#include "application/i18n.h"
#include "editor/preview/preview.h"
#include "plugins/webview.h"
#include "editor/tabs.h"
#include "ipc/socket.h"
#include "window/palette.h"
#include "window/window.h"

#include <glib/gstdio.h>
#include <string.h>

typedef struct {
  App *t;
  char *owner, *id, *name, *title;
  GtkWidget *page;     /* the panel or the tab's page */
  GtkTextView *text;   /* a plain view's text, or NULL */
  Preview *markdown;   /* a Markdown view's, or NULL */
  GtkWidget *web;      /* a web view's (webview.h), or NULL */
  char *base;          /* the web view's folder for its text pages (ViewOptions.base), or NULL */
  GtkWidget *prompts;  /* the prompts' box above the input, or NULL without an input */
  GtkWidget *busy;     /* the busy line, hidden when not busy */
  GtkLabel *busy_text; /* its text */
  GtkTextView *input;  /* the input box, or NULL */
  GtkWidget *hint;     /* the input's placeholder, shown while it is empty */
  GtkDropDown *modes;  /* the modes beside the input, or NULL */
  GPtrArray *selects;  /* GtkDropDown: the selects beside it (their ids in "t-code-select"), or NULL */
  GPtrArray *attached; /* char *: the files to go with the next input (absolute paths), or NULL without attach */
  GtkWidget *chips;    /* a flow box showing them over the input, or NULL */
  gboolean in_dock;
} View;

static GHashTable *views; /* name → View */

static const char *const css =
    ".tcode-view-input { border: 1px solid var(--tc-border); border-radius: 6px; background: var(--tc-frame);"
    "  padding: 4px 4px 4px 8px; margin: 8px; }"
    ".tcode-view-input textview, .tcode-view-input textview text { background: transparent; }"
    ".tcode-view-input button { min-width: 24px; min-height: 24px; padding: 0 4px; border-radius: 4px; }"
    ".tcode-view-input dropdown > button { padding: 0 8px; }"
    ".tcode-view-input flowboxchild { padding: 0; }"
    ".tcode-view-hint { color: var(--tc-fg-faint); }"
    ".tcode-view-prompt { border: 1px solid var(--tc-border); border-radius: 6px; padding: 8px;"
    "  margin: 8px 8px 0; background: var(--tc-raised); }"
    ".tcode-view-busy { margin: 8px 8px 0; color: var(--tc-fg-dim); }"
    ".tcode-view-detail { color: var(--tc-fg-faint); font-size: 0.85em; }"
    ".tcode-view-chip { border: 1px solid var(--tc-border); border-radius: 4px; padding: 0 0 0 8px;"
    "  background: var(--tc-raised); }"
    ".tcode-view-chip button { min-width: 18px; min-height: 18px; padding: 0; }"
    ".tcode-view-chips { margin: 2px 0 0; }"
    ".tcode-view-icon-menu > button { min-width: 24px; min-height: 24px; padding: 0 4px; }";

static char *view_name(const char *owner, const char *id)
{
  return g_strdup_printf("view:%s/%s", owner, id);
}

static View *find_view(const char *owner, const char *id)
{
  char *name = view_name(owner, id);
  View *view = views ? g_hash_table_lookup(views, name) : NULL;

  g_free(name);
  return view;
}

gboolean view_place(const char *word, ViewPlace *place)
{
  static const char *const words[] = { "left", "bottom", "right", "editor", "side" };

  for (size_t i = 0; i < G_N_ELEMENTS(words); i++)
    if (g_strcmp0(word, words[i]) == 0) {
      *place = (ViewPlace)i;
      return TRUE;
    }
  return FALSE;
}

/* The view's page went (its panel taken away, its tab closed, the window gone). */
static void on_view_destroy(GtkWidget *widget G_GNUC_UNUSED, View *view)
{
  if (!view->in_dock && !view->t->closing && g_hash_table_lookup(views, view->name) == view)
    socket_view_closed(view->t, view->owner, view->id);
  g_hash_table_remove(views, view->name);
}

static void view_free(View *view)
{
  if (view->selects)
    g_ptr_array_free(view->selects, TRUE);
  if (view->attached)
    g_ptr_array_free(view->attached, TRUE);
  g_free(view->owner);
  g_free(view->id);
  g_free(view->name);
  g_free(view->title);
  g_free(view->base);
  g_free(view);
}

/* Plain text ---------------------------------------------------------------------------------- */

/* A line was activated: the plugin hears which (from 1) and its text. */
static void activate_line(View *view, GtkTextIter *at)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view->text);
  GtkTextIter start = *at, end;
  char *text;

  gtk_text_iter_set_line_offset(&start, 0);
  end = start;
  if (!gtk_text_iter_ends_line(&end))
    gtk_text_iter_forward_to_line_end(&end);
  text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
  socket_view_activated(view->t, view->owner, view->id, gtk_text_iter_get_line(&start) + 1, text);
  g_free(text);
}

static void on_double_click(GtkGestureClick *gesture, int n_press, double x, double y, View *view)
{
  GtkTextIter at;
  int bx, by;

  if (n_press != 2)
    return;
  gtk_text_view_window_to_buffer_coords(view->text, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
  gtk_text_view_get_iter_at_location(view->text, &at, bx, by);
  activate_line(view, &at);
  gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
}

static gboolean on_key(GtkEventControllerKey *keys G_GNUC_UNUSED, guint keyval, guint code G_GNUC_UNUSED,
                       GdkModifierType state G_GNUC_UNUSED, View *view)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view->text);
  GtkTextIter at;

  if (keyval != GDK_KEY_Return && keyval != GDK_KEY_KP_Enter)
    return FALSE;
  gtk_text_buffer_get_iter_at_mark(buffer, &at, gtk_text_buffer_get_insert(buffer));
  activate_line(view, &at);
  return TRUE;
}

/* The plain text in a scrolled window. */
static GtkWidget *plain_text(View *view)
{
  GtkGesture *click = gtk_gesture_click_new();
  GtkEventController *keys = gtk_event_controller_key_new();
  GtkWidget *scrolled = gtk_scrolled_window_new();

  view->text = GTK_TEXT_VIEW(gtk_text_view_new());
  gtk_text_view_set_editable(view->text, FALSE);
  gtk_text_view_set_monospace(view->text, TRUE);
  gtk_text_view_set_left_margin(view->text, 8);
  gtk_text_view_set_top_margin(view->text, 6);
  gtk_widget_add_css_class(GTK_WIDGET(view->text), "tcode-view");
  g_signal_connect(click, "pressed", G_CALLBACK(on_double_click), view);
  gtk_widget_add_controller(GTK_WIDGET(view->text), GTK_EVENT_CONTROLLER(click));
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), view);
  gtk_widget_add_controller(GTK_WIDGET(view->text), keys);
  gtk_widget_set_vexpand(scrolled, TRUE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(view->text));
  return scrolled;
}

/* The input ----------------------------------------------------------------------------------- */

/* The item picked in a drop-down of strings, or NULL. */
static const char *picked(GtkDropDown *menu)
{
  GtkStringObject *item = menu ? gtk_drop_down_get_selected_item(menu) : NULL;

  return item ? gtk_string_object_get_string(item) : NULL;
}

/* The selects' ids and values, id, value, ..., NULL (free the array, not the strings); NULL without selects. */
static const char **picked_selects(View *view)
{
  const char **pairs;

  if (!view->selects || view->selects->len == 0)
    return NULL;
  pairs = g_new0(const char *, 2 * view->selects->len + 1);
  for (guint i = 0; i < view->selects->len; i++) {
    GtkDropDown *menu = g_ptr_array_index(view->selects, i);
    pairs[2 * i] = g_object_get_data(G_OBJECT(menu), "t-code-select");
    pairs[2 * i + 1] = picked(menu);
  }
  return pairs;
}

/* The input's text goes to the plugin (view_input) and the box empties; a blank one goes nowhere. */
static void send_input(View *view)
{
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(view->input);
  GtkTextIter start, end;
  char *text;

  gtk_text_buffer_get_bounds(buffer, &start, &end);
  text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
  g_strstrip(text);
  if (*text || (view->attached && view->attached->len > 0)) {
    const char **selects = picked_selects(view);
    if (view->attached)
      g_ptr_array_add(view->attached, NULL);
    socket_view_input(view->t, view->owner, view->id, text, picked(view->modes), selects,
                      view->attached ? (const char *const *)view->attached->pdata : NULL);
    g_free(selects);
    if (view->markdown) /* what comes next is the answer to it: shown from the end */
      preview_text_follow(view->markdown);
    gtk_text_buffer_set_text(buffer, "", 0);
    if (view->attached) {
      g_ptr_array_set_size(view->attached, 0);
      for (GtkWidget *chip; (chip = gtk_widget_get_first_child(view->chips));)
        gtk_flow_box_remove(GTK_FLOW_BOX(view->chips), chip);
      gtk_widget_set_visible(view->chips, FALSE);
    }
  }
  g_free(text);
}

/* Enter sends; Shift+Enter starts a new line. */
static gboolean on_input_key(GtkEventControllerKey *keys G_GNUC_UNUSED, guint keyval, guint code G_GNUC_UNUSED,
                             GdkModifierType state, View *view)
{
  if ((keyval != GDK_KEY_Return && keyval != GDK_KEY_KP_Enter) || (state & GDK_SHIFT_MASK))
    return FALSE;
  send_input(view);
  return TRUE;
}

static void on_input_changed(GtkTextBuffer *buffer, View *view)
{
  gtk_widget_set_visible(view->hint, gtk_text_buffer_get_char_count(buffer) == 0);
}

static void on_stop(GtkButton *button G_GNUC_UNUSED, View *view)
{
  socket_view_stop(view->t, view->owner, view->id);
}

static void on_select_changed(GtkDropDown *menu, GParamSpec *pspec G_GNUC_UNUSED, View *view)
{
  socket_view_select(view->t, view->owner, view->id, g_object_get_data(G_OBJECT(menu), "t-code-select"), picked(menu));
}

/* How a menu of items with icons looks: an icon alone in the panel, with its name in the tooltip; in the open list
 * each item's icon, name and detail. */
typedef struct {
  char *label;    /* what it is ("Model"), for the tooltip */
  char *icon;     /* for an item without one ("" none) */
  char **icons;   /* each item's ("" none), or NULL */
  char **details; /* each item's line under its name ("" none), or NULL */
} MenuLook;

static void menu_look_free(MenuLook *look)
{
  g_free(look->label);
  g_free(look->icon);
  g_strfreev(look->icons);
  g_strfreev(look->details);
  g_free(look);
}

/* An icon by its name, or by its absolute path (a plugin's own picture). */
static void set_icon(GtkImage *image, const char *icon)
{
  if (icon && g_path_is_absolute(icon))
    gtk_image_set_from_file(image, icon);
  else
    gtk_image_set_from_icon_name(image, icon && *icon ? icon : NULL);
}

static const char *item_icon(const MenuLook *look, guint position)
{
  const char *icon = look->icons && position < g_strv_length(look->icons) ? look->icons[position] : "";

  return *icon ? icon : look->icon;
}

static const char *item_detail(const MenuLook *look, guint position)
{
  return look->details && position < g_strv_length(look->details) ? look->details[position] : "";
}

static void on_button_setup(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item,
                            gpointer data G_GNUC_UNUSED)
{
  gtk_list_item_set_child(item, gtk_image_new());
}

static void on_button_bind(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item, MenuLook *look)
{
  set_icon(GTK_IMAGE(gtk_list_item_get_child(item)), item_icon(look, gtk_list_item_get_position(item)));
}

static void on_row_setup(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item,
                         gpointer data G_GNUC_UNUSED)
{
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8), *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *name = gtk_label_new(NULL), *detail = gtk_label_new(NULL);

  gtk_label_set_xalign(GTK_LABEL(name), 0);
  gtk_label_set_xalign(GTK_LABEL(detail), 0);
  gtk_widget_add_css_class(detail, "tcode-view-detail");
  gtk_label_set_wrap(GTK_LABEL(detail), TRUE); /* a long description stays inside the window */
  gtk_label_set_width_chars(GTK_LABEL(detail), 30);
  gtk_label_set_max_width_chars(GTK_LABEL(detail), 40);
  gtk_box_append(GTK_BOX(words), name);
  gtk_box_append(GTK_BOX(words), detail);
  gtk_box_append(GTK_BOX(row), gtk_image_new());
  gtk_box_append(GTK_BOX(row), words);
  gtk_list_item_set_child(item, row);
}

static void on_row_bind(GtkSignalListItemFactory *factory G_GNUC_UNUSED, GtkListItem *item, MenuLook *look)
{
  GtkWidget *row = gtk_list_item_get_child(item), *image = gtk_widget_get_first_child(row);
  GtkWidget *words = gtk_widget_get_next_sibling(image), *name = gtk_widget_get_first_child(words);
  guint position = gtk_list_item_get_position(item);
  const char *detail = item_detail(look, position);

  set_icon(GTK_IMAGE(image), item_icon(look, position));
  gtk_label_set_text(GTK_LABEL(name), gtk_string_object_get_string(gtk_list_item_get_item(item)));
  gtk_label_set_text(GTK_LABEL(gtk_widget_get_next_sibling(name)), detail);
  gtk_widget_set_visible(gtk_widget_get_next_sibling(name), *detail != '\0');
}

/* An icon menu's tooltip: what it is and what is picked ("Model: Claude Opus 5.5"). */
static void on_icon_menu_selected(GtkDropDown *menu, GParamSpec *pspec G_GNUC_UNUSED, MenuLook *look)
{
  const char *value = picked(menu);
  char *tip = g_strdup_printf("%s: %s", look->label, value ? value : "");

  gtk_widget_set_tooltip_text(GTK_WIDGET(menu), tip);
  g_free(tip);
}

static GtkListItemFactory *menu_factory(GCallback setup, GCallback bind, MenuLook *look)
{
  GtkListItemFactory *factory = gtk_signal_list_item_factory_new();

  g_signal_connect(factory, "setup", setup, NULL);
  g_signal_connect(factory, "bind", bind, look);
  return factory;
}

/* A drop-down of items with value picked (NULL, or not among them: the first). With an icon (icon, or one of
 * icons), it shows only the picked item's icon, its name in the tooltip after label, and the open list shows
 * icons, names and details. */
static GtkDropDown *string_menu(char *const *items, const char *value, const char *label, const char *icon,
                                char *const *icons, char *const *details)
{
  GtkDropDown *menu = GTK_DROP_DOWN(gtk_drop_down_new_from_strings((const char *const *)items));
  gboolean iconic = icon && *icon;

  for (guint i = 0; icons && icons[i] && !iconic; i++)
    iconic = *icons[i] != '\0';
  for (guint i = 0; value && items[i]; i++)
    if (strcmp(items[i], value) == 0)
      gtk_drop_down_set_selected(menu, i);
  gtk_widget_set_tooltip_text(GTK_WIDGET(menu), label);
  if (iconic) {
    MenuLook *look = g_new0(MenuLook, 1);
    look->label = g_strdup(label);
    look->icon = g_strdup(icon ? icon : "");
    look->icons = icons ? g_strdupv((char **)icons) : NULL;
    look->details = details ? g_strdupv((char **)details) : NULL;
    g_object_set_data_full(G_OBJECT(menu), "t-code-look", look, (GDestroyNotify)menu_look_free);
    GtkListItemFactory *button = menu_factory(G_CALLBACK(on_button_setup), G_CALLBACK(on_button_bind), look);
    GtkListItemFactory *list = menu_factory(G_CALLBACK(on_row_setup), G_CALLBACK(on_row_bind), look);
    gtk_drop_down_set_factory(menu, button);
    gtk_drop_down_set_list_factory(menu, list);
    g_object_unref(button);
    g_object_unref(list);
    gtk_drop_down_set_show_arrow(menu, FALSE); /* an icon alone: a small square, all of them on one line */
    gtk_widget_add_css_class(GTK_WIDGET(menu), "tcode-view-icon-menu");
    g_signal_connect(menu, "notify::selected", G_CALLBACK(on_icon_menu_selected), look);
    on_icon_menu_selected(menu, NULL, look);
  }
  gtk_widget_set_valign(GTK_WIDGET(menu), GTK_ALIGN_END);
  gtk_widget_set_halign(GTK_WIDGET(menu), GTK_ALIGN_START); /* in the flow box: its own width, not the line's */
  return menu;
}

/* Attachments --------------------------------------------------------------------------------- */

#define PASTED_KEEP_DAYS 7 /* pasted pictures older than this are deleted when another is pasted */

static void on_chip_remove(GtkButton *button, View *view)
{
  GtkWidget *chip = gtk_widget_get_ancestor(GTK_WIDGET(button), GTK_TYPE_FLOW_BOX_CHILD);
  const char *path = g_object_get_data(G_OBJECT(button), "t-code-path");

  for (guint i = 0; i < view->attached->len; i++)
    if (g_strcmp0(g_ptr_array_index(view->attached, i), path) == 0) {
      g_ptr_array_remove_index(view->attached, i);
      break;
    }
  gtk_flow_box_remove(GTK_FLOW_BOX(view->chips), chip);
  gtk_widget_set_visible(view->chips, view->attached->len > 0);
}

/* Whether path is a picture, by its name and first bytes. */
static gboolean is_picture(const char *path)
{
  char *type = g_content_type_guess(path, NULL, 0, NULL);
  gboolean picture = type && g_str_has_prefix(type, "image/");

  g_free(type);
  return picture;
}

/* path (absolute) goes with the next input, shown as a chip over it; one already there is not added again. */
static void attach_file(View *view, const char *path)
{
  if (!view->attached || !path || !g_path_is_absolute(path) || !g_file_test(path, G_FILE_TEST_IS_REGULAR))
    return;
  for (guint i = 0; i < view->attached->len; i++)
    if (strcmp(g_ptr_array_index(view->attached, i), path) == 0)
      return;
  g_ptr_array_add(view->attached, g_strdup(path));

  GtkWidget *chip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4),
            *remove = gtk_button_new_from_icon_name("tcode-close-symbolic");
  char *name = g_path_get_basename(path);
  GtkWidget *label = gtk_label_new(name);

  gtk_box_append(GTK_BOX(chip),
                 gtk_image_new_from_icon_name(is_picture(path) ? "tcode-image-symbolic" : "tcode-attach-symbolic"));
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 24);
  gtk_box_append(GTK_BOX(chip), label);
  gtk_button_set_has_frame(GTK_BUTTON(remove), FALSE);
  gtk_widget_set_tooltip_text(remove, _("Remove"));
  g_object_set_data_full(G_OBJECT(remove), "t-code-path", g_strdup(path), g_free);
  g_signal_connect(remove, "clicked", G_CALLBACK(on_chip_remove), view);
  gtk_box_append(GTK_BOX(chip), remove);
  gtk_widget_set_tooltip_text(chip, path);
  gtk_widget_add_css_class(chip, "tcode-view-chip");
  gtk_flow_box_append(GTK_FLOW_BOX(view->chips), chip);
  gtk_widget_set_visible(view->chips, TRUE);
  g_free(name);
}

/* The view an async answer is for, looked up again by its name (it may have gone meanwhile). */
static View *view_named(const char *name)
{
  return views ? g_hash_table_lookup(views, name) : NULL;
}

static void on_files_picked(GObject *source, GAsyncResult *result, gpointer data)
{
  char *name = data;
  GListModel *files = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), result, NULL);
  View *view = view_named(name);

  for (guint i = 0; files && view && i < g_list_model_get_n_items(files); i++) {
    GFile *file = g_list_model_get_item(files, i);
    char *path = g_file_get_path(file);
    attach_file(view, path);
    g_free(path);
    g_object_unref(file);
  }
  g_clear_object(&files);
  g_free(name);
}

/* What the picture button offers: what the agents read. */
static const char *const picture_types[] = { "image/png", "image/jpeg", "image/gif", "image/webp" };

/* The picture or file button: a file dialog (pictures only for the first). */
static void pick_files(View *view, gboolean pictures)
{
  GtkFileDialog *dialog = gtk_file_dialog_new();

  gtk_file_dialog_set_title(dialog, pictures ? _("Attach Pictures") : _("Attach Files"));
  if (view->t->project.root) {
    GFile *folder = g_file_new_for_path(view->t->project.root);
    gtk_file_dialog_set_initial_folder(dialog, folder);
    g_object_unref(folder);
  }
  if (pictures) {
    GtkFileFilter *filter = gtk_file_filter_new();
    GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    gtk_file_filter_set_name(filter, _("Pictures"));
    for (guint i = 0; i < G_N_ELEMENTS(picture_types); i++)
      gtk_file_filter_add_mime_type(filter, picture_types[i]);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    g_object_unref(filters);
    g_object_unref(filter);
  }
  gtk_file_dialog_open_multiple(dialog, GTK_WINDOW(view->t->window), NULL, on_files_picked, g_strdup(view->name));
  g_object_unref(dialog);
}

static void on_attach_pictures(GtkButton *button G_GNUC_UNUSED, View *view)
{
  pick_files(view, TRUE);
}

static void on_attach_files(GtkButton *button G_GNUC_UNUSED, View *view)
{
  pick_files(view, FALSE);
}

/* Files dropped on the input go with it. */
static gboolean on_drop(GtkDropTarget *target G_GNUC_UNUSED, const GValue *value, double x G_GNUC_UNUSED,
                        double y G_GNUC_UNUSED, View *view)
{
  GSList *files = G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST) ? gdk_file_list_get_files(g_value_get_boxed(value)) : NULL;

  for (GSList *l = files; l; l = l->next) {
    char *path = g_file_get_path(l->data);
    attach_file(view, path);
    g_free(path);
  }
  g_slist_free(files);
  return files != NULL;
}

/* The folder pasted pictures are saved in, made when missing; old ones in it deleted. */
static char *pasted_folder(void)
{
  char *folder = g_build_filename(g_get_user_cache_dir(), "t-code", "attachments", NULL);
  GDir *dir;
  const char *name;
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;

  g_mkdir_with_parents(folder, 0700);
  dir = g_dir_open(folder, 0, NULL);
  while (dir && (name = g_dir_read_name(dir))) {
    char *path = g_build_filename(folder, name, NULL);
    GStatBuf st;
    if (g_stat(path, &st) == 0 && now - st.st_mtime > PASTED_KEEP_DAYS * 24 * 3600)
      g_unlink(path);
    g_free(path);
  }
  if (dir)
    g_dir_close(dir);
  return folder;
}

/* A pasted picture is saved as a PNG and goes with the input. */
static void attach_texture(View *view, GdkTexture *texture)
{
  static guint count;
  char *folder = pasted_folder();
  GDateTime *now = g_date_time_new_now_local();
  char *stamp = g_date_time_format(now, "%Y%m%d-%H%M%S");
  char *name = g_strdup_printf("pasted-%s-%u.png", stamp, ++count);
  char *path = g_build_filename(folder, name, NULL);

  if (gdk_texture_save_to_png(texture, path))
    attach_file(view, path);
  g_free(path);
  g_free(name);
  g_free(stamp);
  g_date_time_unref(now);
  g_free(folder);
}

static void on_texture_read(GObject *source, GAsyncResult *result, gpointer data)
{
  char *name = data;
  GdkTexture *texture = gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(source), result, NULL);
  View *view = view_named(name);

  if (texture && view)
    attach_texture(view, texture);
  g_clear_object(&texture);
  g_free(name);
}

static void on_files_read(GObject *source, GAsyncResult *result, gpointer data)
{
  char *name = data;
  const GValue *value = gdk_clipboard_read_value_finish(GDK_CLIPBOARD(source), result, NULL);
  View *view = view_named(name);

  if (value && view)
    on_drop(NULL, value, 0, 0, view);
  g_free(name);
}

/* Ctrl+V with a picture (and no text) or copied files on the clipboard attaches them; text pastes as text. */
static void on_paste(GtkTextView *input, View *view)
{
  GdkClipboard *clipboard = gtk_widget_get_clipboard(GTK_WIDGET(input));
  GdkContentFormats *formats = gdk_clipboard_get_formats(clipboard);

  if (gdk_content_formats_contain_gtype(formats, GDK_TYPE_FILE_LIST)) {
    gdk_clipboard_read_value_async(clipboard, GDK_TYPE_FILE_LIST, G_PRIORITY_DEFAULT, NULL, on_files_read,
                                   g_strdup(view->name));
    g_signal_stop_emission_by_name(input, "paste-clipboard");
  } else if (gdk_content_formats_contain_gtype(formats, GDK_TYPE_TEXTURE) &&
             !gdk_content_formats_contain_gtype(formats, G_TYPE_STRING)) {
    gdk_clipboard_read_texture_async(clipboard, NULL, on_texture_read, g_strdup(view->name));
    g_signal_stop_emission_by_name(input, "paste-clipboard");
  }
}

static GtkWidget *attach_button(const char *icon, const char *tip, GCallback clicked, View *view)
{
  GtkWidget *button = gtk_button_new_from_icon_name(icon);

  gtk_widget_set_tooltip_text(button, tip);
  gtk_widget_set_valign(button, GTK_ALIGN_END);
  gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
  g_signal_connect(button, "clicked", clicked, view);
  return button;
}

/* The prompts' box, the busy line and the input box with its selects, modes and Send, appended to the page. */
static void add_input(View *view, const ViewOptions *options)
{
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4), *overlay = gtk_overlay_new();
  GtkWidget *scrolled = gtk_scrolled_window_new(), *send, *stop;
  GtkEventController *keys = gtk_event_controller_key_new();

  view->prompts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append(GTK_BOX(view->page), view->prompts);

  view->busy = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(view->busy, "tcode-view-busy");
  view->busy_text = GTK_LABEL(gtk_label_new(""));
  gtk_label_set_xalign(view->busy_text, 0);
  gtk_label_set_ellipsize(view->busy_text, PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(GTK_WIDGET(view->busy_text), TRUE);
  stop = gtk_button_new_from_icon_name("tcode-stop-symbolic");
  gtk_widget_set_tooltip_text(stop, _("Stop"));
  gtk_button_set_has_frame(GTK_BUTTON(stop), FALSE);
  g_signal_connect(stop, "clicked", G_CALLBACK(on_stop), view);
  gtk_box_append(GTK_BOX(view->busy), GTK_WIDGET(view->busy_text));
  gtk_box_append(GTK_BOX(view->busy), stop);
  gtk_widget_set_visible(view->busy, FALSE);
  gtk_box_append(GTK_BOX(view->page), view->busy);

  view->input = GTK_TEXT_VIEW(gtk_text_view_new());
  gtk_text_view_set_wrap_mode(view->input, GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_accepts_tab(view->input, FALSE);
  gtk_text_view_set_top_margin(view->input, 4);
  gtk_text_view_set_bottom_margin(view->input, 4);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_input_key), view);
  gtk_widget_add_controller(GTK_WIDGET(view->input), keys);
  g_signal_connect(gtk_text_view_get_buffer(view->input), "changed", G_CALLBACK(on_input_changed), view);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 160);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(view->input));
  gtk_overlay_set_child(GTK_OVERLAY(overlay), scrolled);
  view->hint = gtk_label_new(options->input);
  gtk_label_set_xalign(GTK_LABEL(view->hint), 0);
  gtk_label_set_ellipsize(GTK_LABEL(view->hint), PANGO_ELLIPSIZE_END);
  gtk_widget_set_halign(view->hint, GTK_ALIGN_FILL);
  gtk_widget_set_valign(view->hint, GTK_ALIGN_START);
  gtk_widget_set_margin_top(view->hint, 4);
  gtk_widget_set_can_target(view->hint, FALSE);
  gtk_widget_add_css_class(view->hint, "tcode-view-hint");
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), view->hint);
  gtk_widget_set_hexpand(overlay, TRUE);
  gtk_widget_set_valign(overlay, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(box), overlay);

  /* the menus go on a row of their own under the text, Send at its end: beside it they leave the text no room
   * in a narrow panel. They wrap (a flow box), so the panel can be as narrow as its widest menu. */
  GtkWidget *row = box, *menus = NULL;
  if (options->n_selects > 0 || (options->modes && options->modes[0]) || options->attach) {
    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_append(GTK_BOX(frame), box);
    row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    menus = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(menus), GTK_SELECTION_NONE);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(menus), FALSE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(menus), 8);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(menus), 4);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(menus), 4);
    gtk_widget_set_hexpand(menus, TRUE);
    gtk_widget_set_valign(menus, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(row), menus);
    gtk_box_append(GTK_BOX(frame), row);
    box = frame;
  }
  for (guint i = 0; i < options->n_selects; i++) {
    const ViewSelect *select = &options->selects[i];
    GtkDropDown *menu = string_menu(select->items, select->value, select->label ? select->label : select->id,
                                    select->icon, select->icons, select->details);
    g_object_set_data_full(G_OBJECT(menu), "t-code-select", g_strdup(select->id), g_free);
    g_signal_connect(menu, "notify::selected", G_CALLBACK(on_select_changed), view);
    if (!view->selects)
      view->selects = g_ptr_array_new();
    g_ptr_array_add(view->selects, menu);
    gtk_flow_box_append(GTK_FLOW_BOX(menus), GTK_WIDGET(menu));
  }
  if (options->modes && options->modes[0]) {
    view->modes =
        string_menu(options->modes, options->mode, _("Mode"), NULL, options->mode_icons, options->mode_details);
    gtk_flow_box_append(GTK_FLOW_BOX(menus), GTK_WIDGET(view->modes));
  }
  if (options->attach) {
    GtkDropTarget *drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    view->attached = g_ptr_array_new_with_free_func(g_free);
    view->chips = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(view->chips), GTK_SELECTION_NONE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(view->chips), 8);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(view->chips), 4);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(view->chips), 4);
    gtk_widget_add_css_class(view->chips, "tcode-view-chips");
    gtk_widget_set_visible(view->chips, FALSE);
    gtk_box_prepend(GTK_BOX(box), view->chips);
    gtk_box_append(GTK_BOX(row),
                   attach_button("tcode-image-symbolic", _("Attach Pictures (or paste one, or drop it here)"),
                                 G_CALLBACK(on_attach_pictures), view));
    gtk_box_append(GTK_BOX(row), attach_button("tcode-attach-symbolic", _("Attach Files (or drop them here)"),
                                               G_CALLBACK(on_attach_files), view));
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drop), GTK_PHASE_CAPTURE);
    g_signal_connect(drop, "drop", G_CALLBACK(on_drop), view);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(drop));
    g_signal_connect(view->input, "paste-clipboard", G_CALLBACK(on_paste), view);
  }
  send = gtk_button_new_from_icon_name("tcode-arrow-up-symbolic");
  gtk_widget_set_tooltip_text(send, _("Send (Enter; Shift+Enter: a new line)"));
  gtk_widget_set_valign(send, GTK_ALIGN_END);
  g_signal_connect_swapped(send, "clicked", G_CALLBACK(send_input), view);
  gtk_box_append(GTK_BOX(row), send);
  gtk_widget_add_css_class(box, "tcode-view-input");
  gtk_box_append(GTK_BOX(view->page), box);
}

/* A "view:" link in a Markdown view goes to its plugin (view_link) and nowhere else. */
static gboolean on_link(const char *url, gpointer data)
{
  View *view = data;

  if (!g_str_has_prefix(url, "view:"))
    return FALSE;
  socket_view_link(view->t, view->owner, view->id, url + strlen("view:"));
  return TRUE;
}

/* A "view:" link in a web view goes to its plugin (view_link). */
static void on_web_link(const char *link, gpointer data)
{
  View *view = data;

  socket_view_link(view->t, view->owner, view->id, link);
}

/* Making and showing views ------------------------------------------------------------------ */

static View *new_view(App *t, const char *owner, const char *id, const char *title, const ViewOptions *options)
{
  static gboolean styled;
  View *view = g_new0(View, 1);
  GtkWidget *content;

  if (!styled)
    palette_add_css(css);
  styled = TRUE;
  view->t = t;
  view->owner = g_strdup(owner);
  view->id = g_strdup(id);
  view->name = view_name(owner, id);
  view->title = g_strdup(title);
  view->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_hexpand(view->page, TRUE);
  gtk_widget_set_vexpand(view->page, TRUE);
  if (options && options->web && webview_available()) {
    content = view->web = webview_new(t, options->network, on_web_link, view);
  } else if (options && options->markdown) {
    view->markdown = preview_text_new(t, t->project.root, &content);
    preview_text_on_link(view->markdown, on_link, view);
    gtk_widget_set_vexpand(content, TRUE);
  } else {
    content = plain_text(view);
  }
  gtk_box_append(GTK_BOX(view->page), content);
  if (options && options->input)
    add_input(view, options);
  g_object_set_data_full(G_OBJECT(view->page), "t-code-view-title", g_strdup(title), g_free);
  g_signal_connect(view->page, "destroy", G_CALLBACK(on_view_destroy), view);
  if (!views)
    views = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)view_free);
  g_hash_table_insert(views, view->name, view);
  return view;
}

/* The tab showing a view, or NULL (it is in a dock). */
static Tab *view_tab(View *view)
{
  return find_tab(view->t, TAB_VIEW, view->name);
}

void view_open(App *t, const char *owner, const char *id, const char *title, ViewPlace place, const char *icon,
               const char *text, const ViewOptions *options)
{
  View *view = find_view(owner, id);
  gboolean hidden = options && options->hidden && place <= VIEW_RIGHT;

  if (!title || !*title)
    title = id;
  if (!view) {
    view = new_view(t, owner, id, title, options);
    if (place <= VIEW_RIGHT) {
      view->in_dock = TRUE;
      add_panel(t, view->name, title, icon && *icon ? icon : "tcode-plugins-symbolic", view->page, (int)place, !hidden);
    } else {
      if (place == VIEW_SIDE)
        side_group(t);
      Tab *tab = add_tab(t, TAB_VIEW, view->page, view->name);
      keep_tab(tab);
    }
  } else if (g_strcmp0(view->title, title) != 0) {
    g_set_str(&view->title, title);
    g_object_set_data_full(G_OBJECT(view->page), "t-code-view-title", g_strdup(title), g_free);
    if (view->in_dock) {
      GtkStack *stack = panel_stack(t, view->name);
      if (stack)
        gtk_stack_page_set_title(gtk_stack_get_page(stack, view->page), title);
    } else if (view_tab(view)) {
      update_tab_label(view_tab(view));
    }
  }
  if (view->web && options && options->base)
    g_set_str(&view->base, options->base);
  if (view->web && options && options->file)
    webview_load_file(view->web, options->file);
  else if (text)
    view_set_text(t, owner, id, text, VIEW_TEXT_SET);
  if (!hidden)
    view_show(t, owner, id);
}

gboolean view_exists(const char *owner, const char *id, gboolean *web)
{
  View *view = find_view(owner, id);

  if (web)
    *web = view && view->web;
  return view != NULL;
}

gboolean view_set_text(App *t G_GNUC_UNUSED, const char *owner, const char *id, const char *text, ViewTextChange change)
{
  View *view = find_view(owner, id);
  GtkTextBuffer *buffer;
  GtkTextIter end;

  if (!view)
    return FALSE;
  if (!text)
    text = "";
  if (view->web) { /* a page is replaced, never added to (the request refuses that) */
    if (change == VIEW_TEXT_SET)
      webview_set_html(view->web, text, view->base);
    return TRUE;
  }
  if (view->markdown) {
    gboolean line = change == VIEW_TEXT_APPEND && *preview_text(view->markdown);
    char *added = line ? g_strconcat("\n", text, NULL) : g_strdup(text);
    preview_text_set(view->markdown, added, change != VIEW_TEXT_SET);
    g_free(added);
    return TRUE;
  }
  buffer = gtk_text_view_get_buffer(view->text);
  if (change == VIEW_TEXT_SET) {
    gtk_text_buffer_set_text(buffer, text, -1);
    return TRUE;
  }
  gtk_text_buffer_get_end_iter(buffer, &end);
  if (change == VIEW_TEXT_APPEND && gtk_text_buffer_get_char_count(buffer) > 0)
    gtk_text_buffer_insert(buffer, &end, "\n", 1);
  gtk_text_buffer_insert(buffer, &end, text, -1);
  gtk_text_buffer_get_end_iter(buffer, &end); /* a log: its end in view */
  gtk_text_view_scroll_to_iter(view->text, &end, 0, FALSE, 0, 1);
  return TRUE;
}

gboolean view_show(App *t, const char *owner, const char *id)
{
  View *view = find_view(owner, id);

  if (!view)
    return FALSE;
  if (view->in_dock) {
    show_sidebar_page(t, view->name);
  } else if (view_tab(view)) {
    Tab *tab = view_tab(view);
    gtk_notebook_set_current_page(tab_group(tab), tab_position(tab));
  }
  if (view->input)
    gtk_widget_grab_focus(GTK_WIDGET(view->input));
  return TRUE;
}

gboolean view_close(App *t, const char *owner, const char *id)
{
  View *view = find_view(owner, id);

  if (!view)
    return FALSE;
  g_signal_handlers_disconnect_by_func(view->page, on_view_destroy, view); /* no view_closed: the plugin did */
  if (view->in_dock)
    remove_panel(t, view->name);
  else if (view_tab(view))
    remove_tab(view_tab(view));
  g_hash_table_remove(views, view->name);
  return TRUE;
}

/* Prompts, busy, input ------------------------------------------------------------------------- */

/* The prompt named prompt, or NULL. */
static GtkWidget *find_prompt(View *view, const char *prompt)
{
  for (GtkWidget *card = gtk_widget_get_first_child(view->prompts); card; card = gtk_widget_get_next_sibling(card))
    if (g_strcmp0(g_object_get_data(G_OBJECT(card), "t-code-prompt"), prompt) == 0)
      return card;
  return NULL;
}

static void on_choice(GtkButton *button, View *view)
{
  GtkWidget *card = g_object_get_data(G_OBJECT(button), "t-code-card");
  char *prompt = g_strdup(g_object_get_data(G_OBJECT(card), "t-code-prompt"));

  socket_view_choice(view->t, view->owner, view->id, prompt, gtk_button_get_label(button));
  gtk_box_remove(GTK_BOX(view->prompts), card);
  if (view->input)
    gtk_widget_grab_focus(GTK_WIDGET(view->input));
  g_free(prompt);
}

gboolean view_prompt(App *t G_GNUC_UNUSED, const char *owner, const char *id, const char *prompt, const char *text,
                     char *const *choices)
{
  View *view = find_view(owner, id);
  GtkWidget *card, *message, *buttons;

  if (!view || !view->input)
    return FALSE;
  if ((card = find_prompt(view, prompt)))
    gtk_box_remove(GTK_BOX(view->prompts), card);
  if (!choices || !choices[0])
    return TRUE;
  card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class(card, "tcode-view-prompt");
  g_object_set_data_full(G_OBJECT(card), "t-code-prompt", g_strdup(prompt), g_free);
  message = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(message), 0);
  gtk_label_set_wrap(GTK_LABEL(message), TRUE);
  gtk_label_set_wrap_mode(GTK_LABEL(message), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_selectable(GTK_LABEL(message), TRUE);
  gtk_box_append(GTK_BOX(card), message);
  buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_halign(buttons, GTK_ALIGN_END);
  for (int i = 0; choices[i]; i++) {
    GtkWidget *button = gtk_button_new_with_label(choices[i]);
    if (i == 0)
      gtk_widget_add_css_class(button, "suggested-action");
    g_object_set_data(G_OBJECT(button), "t-code-card", card);
    g_signal_connect(button, "clicked", G_CALLBACK(on_choice), view);
    gtk_box_append(GTK_BOX(buttons), button);
  }
  gtk_box_append(GTK_BOX(card), buttons);
  gtk_box_append(GTK_BOX(view->prompts), card);
  return TRUE;
}

gboolean view_busy(App *t G_GNUC_UNUSED, const char *owner, const char *id, const char *text)
{
  View *view = find_view(owner, id);

  if (!view || !view->input)
    return FALSE;
  gtk_label_set_text(view->busy_text, text ? text : "");
  gtk_widget_set_visible(view->busy, text != NULL);
  return TRUE;
}

gboolean view_input(App *t, const char *owner, const char *id, const char *text)
{
  View *view = find_view(owner, id);
  GtkTextBuffer *buffer;
  GtkTextIter end;

  if (!view || !view->input)
    return FALSE;
  buffer = gtk_text_view_get_buffer(view->input);
  gtk_text_buffer_set_text(buffer, text ? text : "", -1);
  if (text && *text && !g_ascii_isspace(text[strlen(text) - 1])) { /* typing goes on after it */
    gtk_text_buffer_get_end_iter(buffer, &end);
    gtk_text_buffer_insert(buffer, &end, " ", 1);
  }
  gtk_text_buffer_get_end_iter(buffer, &end);
  gtk_text_buffer_place_cursor(buffer, &end);
  view_show(t, owner, id);
  return TRUE;
}

const char *view_title(Tab *tab)
{
  return tab->kind == TAB_VIEW ? g_object_get_data(G_OBJECT(tab->page), "t-code-view-title") : NULL;
}
