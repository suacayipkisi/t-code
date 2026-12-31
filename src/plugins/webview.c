/*
 * Web views for plugins (see webview.h): a WebKitWebView in one of two shared ephemeral sessions, one
 * with the network and one whose proxy is a closed local port, made with the first web view and dropped
 * with the last. The open ones are listed for the zoom.
 */
#include "plugins/webview.h"

#include "application/i18n.h"
#include "editor/editor.h"
#include "editor/preview/preview.h"
#include "window/statusbar.h"

#include <string.h>

#ifdef HAVE_WEBKIT

#include <webkit/webkit.h>

#define NOWHERE_PROXY "http://127.0.0.1:9" /* the discard port: refused at once, nothing listens there */

static WebKitNetworkSession *open_session, *closed_session;
static GSList *views; /* WebKitWebView: the web views open */

typedef struct {
  App *t;
  WebViewLinkFunc on_link;
  gpointer data;
} Web;

gboolean webview_available(void)
{
  return TRUE;
}

guint webview_count(void)
{
  return g_slist_length(views);
}

static void on_destroy(GtkWidget *widget, gpointer data G_GNUC_UNUSED)
{
  gboolean listed = g_slist_find(views, widget) != NULL;

  views = g_slist_remove(views, widget);
  if (listed && !views) { /* no web view left: the sessions' processes may end */
    g_clear_object(&open_session);
    g_clear_object(&closed_session);
  }
}

static WebKitNetworkSession *session_for(gboolean network)
{
  if (network) {
    if (!open_session)
      open_session = webkit_network_session_new_ephemeral();
    return open_session;
  }
  if (!closed_session) {
    WebKitNetworkProxySettings *proxy = webkit_network_proxy_settings_new(NOWHERE_PROXY, NULL);
    closed_session = webkit_network_session_new_ephemeral();
    webkit_network_session_set_proxy_settings(closed_session, WEBKIT_NETWORK_PROXY_MODE_CUSTOM, proxy);
    webkit_network_proxy_settings_free(proxy);
  }
  return closed_session;
}

/* The local file a file:// address stands for, without its #fragment and ?query, or NULL. */
static char *uri_path(const char *uri)
{
  if (!uri || g_ascii_strncasecmp(uri, "file:", 5) != 0)
    return NULL;
  char *bare = g_strndup(uri, strcspn(uri, "#?"));
  char *path = g_filename_from_uri(bare, NULL, NULL);
  g_free(bare);
  return path;
}

static gboolean launchable(const char *uri)
{
  const char *scheme = g_uri_peek_scheme(uri);
  return scheme && (strcmp(scheme, "http") == 0 || strcmp(scheme, "https") == 0 || strcmp(scheme, "mailto") == 0);
}

/* Links clicked and pages asking for a new window: "view:" goes to the plugin, a local HTML file opens in
 * the view, another local file in an editor, web and mail addresses in the default app. The page's own
 * loads (the first one, its frames and scripts, a reload) go on as they are. */
static gboolean on_decide_policy(WebKitWebView *view G_GNUC_UNUSED, WebKitPolicyDecision *decision,
                                 WebKitPolicyDecisionType type, Web *web)
{
  if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE)
    return FALSE;

  WebKitNavigationAction *action =
      webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
  gboolean in_view = type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION;
  const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));

  if (uri && g_str_has_prefix(uri, "view:")) {
    webkit_policy_decision_ignore(decision);
    if (web->on_link)
      web->on_link(uri + strlen("view:"), web->data);
    return TRUE;
  }
  if (in_view && webkit_navigation_action_get_navigation_type(action) != WEBKIT_NAVIGATION_TYPE_LINK_CLICKED)
    return FALSE;

  char *path = uri_path(uri);
  if (in_view && path && is_html(path)) {
    g_free(path);
    return FALSE; /* followed in the view, anchors included */
  }
  webkit_policy_decision_ignore(decision);
  if (path && g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
    open_file(web->t, path);
  } else if (!path && uri && launchable(uri)) {
    GtkUriLauncher *launcher = gtk_uri_launcher_new(uri);
    gtk_uri_launcher_launch(launcher, web->t->window, NULL, NULL, NULL);
    g_object_unref(launcher);
  } else if (!path) {
    status_say(web->t, _("Only web, mail and view: links open from a web view"));
  }
  g_free(path);
  return TRUE;
}

GtkWidget *webview_new(App *t, gboolean network, WebViewLinkFunc on_link, gpointer data)
{
  Web *web = g_new0(Web, 1);
  GtkWidget *view = g_object_new(WEBKIT_TYPE_WEB_VIEW, "network-session", session_for(network), NULL);

  views = g_slist_prepend(views, view);
  web->t = t;
  web->on_link = on_link;
  web->data = data;
  g_object_set_data_full(G_OBJECT(view), "t-code-web", web, g_free);
  gtk_widget_set_hexpand(view, TRUE);
  gtk_widget_set_vexpand(view, TRUE);
  webkit_web_view_set_zoom_level(WEBKIT_WEB_VIEW(view), t->settings.html_preview_scale);
  g_signal_connect(view, "decide-policy", G_CALLBACK(on_decide_policy), web);
  g_signal_connect(view, "destroy", G_CALLBACK(on_destroy), NULL);
  return view;
}

void webview_set_html(GtkWidget *web, const char *html, const char *base)
{
  char *folder = base ? g_filename_to_uri(base, NULL, NULL) : NULL;
  char *uri = folder && !g_str_has_suffix(folder, "/") ? g_strconcat(folder, "/", NULL) : g_strdup(folder);

  webkit_web_view_load_html(WEBKIT_WEB_VIEW(web), html ? html : "", uri);
  g_free(uri);
  g_free(folder);
}

void webview_load_file(GtkWidget *web, const char *path)
{
  char *uri = g_filename_to_uri(path, NULL, NULL);

  if (uri)
    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(web), uri);
  g_free(uri);
}

gboolean webview_inside(GtkWidget *widget)
{
  for (GSList *l = views; l; l = l->next)
    if (gtk_widget_is_ancestor(l->data, widget))
      return TRUE;
  return FALSE;
}

void webview_zoom_all(double scale)
{
  for (GSList *l = views; l; l = l->next)
    webkit_web_view_set_zoom_level(WEBKIT_WEB_VIEW(l->data), scale);
}

#else /* no WebKitGTK: no web views */

gboolean webview_available(void)
{
  return FALSE;
}

guint webview_count(void)
{
  return 0;
}

GtkWidget *webview_new(App *t G_GNUC_UNUSED, gboolean network G_GNUC_UNUSED, WebViewLinkFunc on_link G_GNUC_UNUSED,
                       gpointer data G_GNUC_UNUSED)
{
  return NULL;
}

void webview_set_html(GtkWidget *web G_GNUC_UNUSED, const char *html G_GNUC_UNUSED, const char *base G_GNUC_UNUSED)
{
}

void webview_load_file(GtkWidget *web G_GNUC_UNUSED, const char *path G_GNUC_UNUSED)
{
}

gboolean webview_inside(GtkWidget *widget G_GNUC_UNUSED)
{
  return FALSE;
}

void webview_zoom_all(double scale G_GNUC_UNUSED)
{
}

#endif
