/*
 * Web views for plugins (tapi_1_3, view-open's "web"): HTML a plugin gives, as text or as a file, shown in
 * WebKitGTK inside its view (views.c), such as a coverage report, Doxygen pages or a benchmark's charts.
 *
 * Pages load in an ephemeral session (nothing is written to disk). A plugin without the "network"
 * permission gets a session whose proxy goes nowhere: its pages reach no web address. A "view:" link
 * goes to the plugin (view_link); web and mail links open in the default app, a local HTML file in the
 * view, another local file in an editor. A browser engine costs memory (its web process), so at most
 * WEBVIEW_MOST are open at once. They follow the HTML previews' zoom. Built without WebKitGTK (make WEBKIT=0),
 * there are none.
 */
#pragma once

#include "app.h"

#define WEBVIEW_MOST 4 /* web views open at once, over all plugins */

/* A "view:" link clicked in the page, without "view:". */
typedef void (*WebViewLinkFunc)(const char *link, gpointer data);

/* Whether this t-code has web views (built with WebKitGTK). */
gboolean webview_available(void);

/* How many web views are open. */
guint webview_count(void);

/* A new web view (a widget to put in a page; NULL without WebKitGTK). network: its pages may reach the
 * network. on_link: called with data for "view:" links while the widget lives. */
GtkWidget *webview_new(App *t, gboolean network, WebViewLinkFunc on_link, gpointer data);

/* Shows html in the web view. base: the absolute folder its relative addresses (pictures, styles, scripts)
 * are read from; NULL: none, it loads no local files. */
void webview_set_html(GtkWidget *web, const char *html, const char *base);

/* Shows the HTML file at path (absolute) in the web view, with what it loads from beside it. */
void webview_load_file(GtkWidget *web, const char *path);

/* Whether a web view is inside widget (a view's tab page). */
gboolean webview_inside(GtkWidget *widget);

/* Every open web view at scale (the HTML previews' zoom, set_html_preview_zoom_scale). */
void webview_zoom_all(double scale);
