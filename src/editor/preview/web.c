/*
 * HTML previews (see state.h): the file in a WebKitGTK view, as a browser shows it, styles and scripts
 * included. A browser engine costs memory (its web and network processes), so by default one tab shows
 * them all: a preview of another HTML file takes the tab over. "Open Preview in New Tab", or
 * settings.html_new_tabs, opens tabs of their own, which are never taken over. The view follows
 * the file as it is saved; a link to another local HTML file opens in it, other local files in an
 * editor, web and mail links in the default app. Pages load in an ephemeral session: nothing is
 * written to disk. Built without WebKitGTK (make WEBKIT=0, or no webkitgtk-6.0), HTML files have no
 * preview.
 */
#include "editor/preview/state.h"

#include "application/i18n.h"
#include "editor/editor.h"
#include "editor/tabs.h"
#include "window/statusbar.h"

#include <string.h>

#ifdef HAVE_WEBKIT

#include <webkit/webkit.h>

static WebKitNetworkSession *session; /* the views' own ephemeral session, while there are views */
static guint views;                   /* HTML previews open */

gboolean preview_web_available(void)
{
  return TRUE;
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

/* The preview shows path now: its tab is named after it and the monitor watches it. */
static void set_path(Preview *p, const char *path)
{
  if (g_strcmp0(p->path, path) == 0)
    return;
  g_set_str(&p->path, path);
  g_free(p->dir);
  p->dir = g_path_get_dirname(path);
  g_set_str(&p->tab->path, path);
  update_tab_label(p->tab);
  preview_watch(p);
}

/* A page loaded in the view (a link followed in it, or the file again): the tab follows a local file. */
static void on_load_changed(WebKitWebView *view, WebKitLoadEvent event, Preview *p)
{
  if (event != WEBKIT_LOAD_COMMITTED)
    return;
  char *path = uri_path(webkit_web_view_get_uri(view));
  if (path && is_html(path))
    set_path(p, path);
  g_free(path);
}

/* Links clicked, and pages asking for a new window: a local HTML file opens in the view (or, for a new
 * window, as a preview), another local file in an editor, web and mail addresses in the default app.
 * The page's own loads (its frames, scripts, a reload) go on as they are. */
static gboolean on_decide_policy(WebKitWebView *view G_GNUC_UNUSED, WebKitPolicyDecision *decision,
                                 WebKitPolicyDecisionType type, Preview *p)
{
  if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE)
    return FALSE;

  WebKitNavigationAction *action =
      webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
  gboolean in_view = type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION;

  if (in_view && webkit_navigation_action_get_navigation_type(action) != WEBKIT_NAVIGATION_TYPE_LINK_CLICKED)
    return FALSE;

  const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
  char *path = uri_path(uri);

  if (in_view && path && is_html(path)) {
    g_free(path);
    return FALSE; /* followed in the view, anchors included; on_load_changed renames the tab */
  }
  webkit_policy_decision_ignore(decision);
  if (path && is_html(path) && g_file_test(path, G_FILE_TEST_IS_REGULAR))
    open_preview(p->app, path);
  else if (path && g_file_test(path, G_FILE_TEST_IS_REGULAR))
    open_file(p->app, path);
  else if (!path && uri && preview_launchable(uri)) {
    GtkUriLauncher *launcher = gtk_uri_launcher_new(uri);
    gtk_uri_launcher_launch(launcher, p->app->window, NULL, NULL, NULL);
    g_object_unref(launcher);
  } else if (!path) {
    status_say(p->app, _("Only web and mail links open from a preview"));
  }
  g_free(path);
  return TRUE;
}

/* The page's right-click menu (Back, Reload, Copy, ...) also opens the file as text. */
static gboolean on_context_menu(WebKitWebView *view G_GNUC_UNUSED, WebKitContextMenu *menu,
                                WebKitHitTestResult *hit G_GNUC_UNUSED, GAction *open_text)
{
  webkit_context_menu_append(menu, webkit_context_menu_item_new_separator());
  webkit_context_menu_append(menu, webkit_context_menu_item_new_from_gaction(open_text, _("Open as Text"), NULL));
  return FALSE;
}

static void load(Preview *p)
{
  char *uri = g_filename_to_uri(p->path, NULL, NULL);

  if (uri)
    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(p->webkit), uri);
  g_free(uri);
}

void preview_web_reload(Preview *p)
{
  char *shown = uri_path(webkit_web_view_get_uri(WEBKIT_WEB_VIEW(p->webkit)));

  if (g_strcmp0(shown, p->path) == 0)
    webkit_web_view_reload(WEBKIT_WEB_VIEW(p->webkit)); /* the page keeps its scroll position */
  else
    load(p);
  g_free(shown);
}

void preview_web_zoom(Preview *p)
{
  webkit_web_view_set_zoom_level(WEBKIT_WEB_VIEW(p->webkit), p->scale);
}

void preview_web_free(Preview *p)
{
  if (p->webkit) { /* t-code quitting with the view still there */
    g_signal_handlers_disconnect_by_data(p->webkit, p);
    gtk_widget_insert_action_group(p->webkit, "preview", NULL); /* "Open as Text" holds p */
    g_object_remove_weak_pointer(G_OBJECT(p->webkit), (gpointer *)&p->webkit);
  }
  if (views > 0 && --views == 0)
    g_clear_object(&session); /* no HTML preview left: its processes may end */
}

/* The HTML preview tab another file's preview takes over: one not opened as a tab of its own. */
static Tab *shared_tab(App *t)
{
  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind == TAB_PREVIEW && tab->preview && tab->preview->webkit && !tab->preview->own_tab)
      return tab;
  }
  return NULL;
}

void preview_web_open(App *t, const char *path, gboolean new_tab)
{
  Tab *open = find_tab(t, TAB_PREVIEW, path), *shared;

  if (open) {
    select_tab(open);
    return;
  }
  new_tab = new_tab || t->settings.html_new_tabs;
  if (!new_tab && (shared = shared_tab(t))) {
    set_path(shared->preview, path);
    load(shared->preview);
    select_tab(shared);
    return;
  }

  Preview *p = g_new0(Preview, 1);
  if (!session)
    session = webkit_network_session_new_ephemeral();
  views++;
  p->app = t;
  p->scale = t->settings.html_preview_scale;
  p->own_tab = new_tab;
  p->path = g_strdup(path);
  p->dir = g_path_get_dirname(path);
  p->webkit = g_object_new(WEBKIT_TYPE_WEB_VIEW, "network-session", session, NULL);
  g_object_add_weak_pointer(G_OBJECT(p->webkit), (gpointer *)&p->webkit);
  gtk_widget_set_hexpand(p->webkit, TRUE);
  gtk_widget_set_vexpand(p->webkit, TRUE);
  gtk_widget_add_css_class(p->webkit, "tcode-preview-tab"); /* Ctrl+W closes it (window/commands.c) */
  g_signal_connect(p->webkit, "decide-policy", G_CALLBACK(on_decide_policy), p);
  g_signal_connect(p->webkit, "load-changed", G_CALLBACK(on_load_changed), p);
  g_signal_connect(p->webkit, "context-menu", G_CALLBACK(on_context_menu), preview_open_text_action(p, p->webkit));
  preview_web_zoom(p);
  p->tab = add_tab(t, TAB_PREVIEW, p->webkit, path);
  p->tab->preview = p;
  preview_watch(p);
  load(p);
  focus_current_tab(t);
}

void preview_web_follow(App *t, const char *path)
{
  Tab *shared = shared_tab(t);

  if (shared && g_strcmp0(shared->preview->path, path) != 0) {
    set_path(shared->preview, path);
    load(shared->preview);
  }
}

#else /* no WebKitGTK: HTML files open in an editor */

gboolean preview_web_available(void)
{
  return FALSE;
}

void preview_web_open(App *t, const char *path, gboolean new_tab G_GNUC_UNUSED)
{
  open_file(t, path);
}

void preview_web_follow(App *t G_GNUC_UNUSED, const char *path G_GNUC_UNUSED)
{
}
void preview_web_reload(Preview *p G_GNUC_UNUSED)
{
}
void preview_web_zoom(Preview *p G_GNUC_UNUSED)
{
}
void preview_web_free(Preview *p G_GNUC_UNUSED)
{
}

#endif
