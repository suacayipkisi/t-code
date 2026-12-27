/*
 * The corner (see corner.h). GtkSourceView places its popovers (the completion list, the hover) at the
 * text by pointing them there again and again; each time, "notify::pointing-to" points them to the corner
 * before they are presented, so they never show at the text first.
 */
#include "lsp/inline/corner.h"

#include "lsp/inline/signature.h"

#define MARGIN_X 14 /* the scrollbar's side */
#define MARGIN_Y 8
#define TYPING 60 /* room after the cursor for what is being typed */

void corner_place(Tab *tab, int width, int height, GdkRectangle *place)
{
  GtkTextView *view = GTK_TEXT_VIEW(tab->source);
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  int view_width = gtk_widget_get_width(GTK_WIDGET(view)), view_height = gtk_widget_get_height(GTK_WIDGET(view));
  GdkRectangle cursor;
  GtkTextIter iter;

  gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
  gtk_text_view_get_iter_location(view, &iter, &cursor);
  gtk_text_view_buffer_to_window_coords(view, GTK_TEXT_WINDOW_WIDGET, cursor.x, cursor.y, &cursor.x, &cursor.y);
  place->width = width;
  place->height = height;
  place->x = MAX(view_width - width - MARGIN_X, 0);
  place->y = MAX(view_height - height - MARGIN_Y, 0);
  if (cursor.x + TYPING > place->x && cursor.y + cursor.height > place->y)
    place->y = MARGIN_Y;
}

/* Where popover goes: its right end and the edge it grows from (its bottom, at the top right its top),
 * over or under the parameter hint. */
static GtkPositionType corner_point(Tab *tab, GtkWidget *popover, GdkRectangle *point)
{
  GtkRequisition size;
  GdkRectangle place, hint;
  gboolean hinted = signature_place(tab, &hint);

  gtk_widget_get_preferred_size(popover, NULL, &size);
  corner_place(tab, size.width, size.height + (hinted ? hint.height + MARGIN_Y : 0), &place);
  gboolean top = place.y == MARGIN_Y && size.height + 2 * MARGIN_Y < gtk_widget_get_height(GTK_WIDGET(tab->source));
  int y = top ? MARGIN_Y : gtk_widget_get_height(GTK_WIDGET(tab->source)) - MARGIN_Y;
  if (hinted && top == (hint.y == MARGIN_Y))
    y = top ? hint.y + hint.height + MARGIN_Y : hint.y - MARGIN_Y;
  *point = (GdkRectangle){ MAX(gtk_widget_get_width(GTK_WIDGET(tab->source)) - MARGIN_X, 1), MAX(y, 1), 1, 1 };
  return top ? GTK_POS_BOTTOM : GTK_POS_TOP;
}

/* The completion list's details (a popover on the list) open on side of it: in the corner there is no room
 * at its right. */
static void place_details(GtkWidget *widget, GtkPositionType side)
{
  for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    if (g_str_equal(G_OBJECT_TYPE_NAME(child), "GtkSourceCompletionInfo"))
      gtk_popover_set_position(GTK_POPOVER(child), side);
    else
      place_details(child, side);
}

/* GtkSourceView pointed the popover at the text (or corner_changed() asks): to the corner instead. */
static void on_pointing(GtkPopover *popover, GParamSpec *spec G_GNUC_UNUSED, Tab *tab)
{
  GdkRectangle now, point;

  if (!gtk_widget_get_root(GTK_WIDGET(popover))) /* the editor is closing: its Tab may be gone */
    return;
  if (!tab->app->settings.minimal) {
    gtk_widget_set_halign(GTK_WIDGET(popover), GTK_ALIGN_START); /* GtkSourceView's */
    place_details(GTK_WIDGET(popover), GTK_POS_RIGHT);
    return;
  }
  if (!gtk_popover_get_pointing_to(popover, &now)) /* it hid */
    return;
  GtkPositionType position = corner_point(tab, GTK_WIDGET(popover), &point);
  gtk_widget_set_halign(GTK_WIDGET(popover), GTK_ALIGN_END);
  place_details(GTK_WIDGET(popover), GTK_POS_LEFT);
  gtk_popover_set_offset(popover, 0, 0);
  gtk_popover_set_position(popover, position);
  if (!gdk_rectangle_equal(&now, &point))
    gtk_popover_set_pointing_to(popover, &point); /* comes back here, equal */
}

void corner_keep(Tab *tab, GtkWidget *popover)
{
  if (!popover || g_object_get_data(G_OBJECT(popover), "t-code-corner"))
    return;
  g_object_set_data(G_OBJECT(popover), "t-code-corner", tab);
  g_signal_connect(popover, "notify::pointing-to", G_CALLBACK(on_pointing), tab);
  on_pointing(GTK_POPOVER(popover), NULL, tab);
}

void corner_changed(Tab *tab)
{
  if (!tab->app->settings.minimal)
    return;
  for (GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(tab->source)); child;
       child = gtk_widget_get_next_sibling(child))
    if (g_object_get_data(G_OBJECT(child), "t-code-corner") && gtk_widget_get_visible(child))
      on_pointing(GTK_POPOVER(child), NULL, tab);
}
