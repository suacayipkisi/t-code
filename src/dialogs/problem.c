/*
 * The "Having a Problem?" window (see problem.h). Its clangd part shows which preset runs and offers the
 * other; choosing one saves it and starts clangd again, as the buttons in Settings › C / C++ do.
 */
#include "dialogs/problem.h"

#include "application/i18n.h"
#include "dialogs/settings.h"
#include "window/palette.h"

#define ISSUES_NEW "https://github.com/suacayipkisi/t-code/issues/new"

static const char *const css =
    ".tcode-problem { background: var(--tc-panel); }"
    ".tcode-problem .section { font-weight: bold; color: var(--tc-fg-bright); margin-top: 6px; }"
    ".tcode-problem .note { color: var(--tc-fg-dim); }";

char *problem_issue_url(void)
{
  g_autofree char *os = g_get_os_info(G_OS_INFO_KEY_PRETTY_NAME);
  g_autofree char *body = g_strdup_printf(
      "t-code %s · %s · GTK %u.%u.%u\n\n**What happened**\n\n\n**What you expected**\n\n\n"
      "**Steps to reproduce**\n1. \n",
      TCODE_VERSION, os ? os : "Linux", gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version());
  g_autofree char *escaped = g_uri_escape_string(body, NULL, FALSE);

  return g_strconcat(ISSUES_NEW, "?body=", escaped, NULL);
}

static void on_issue(GtkButton *button, gpointer data G_GNUC_UNUSED)
{
  g_autofree char *url = problem_issue_url();
  GtkUriLauncher *launcher = gtk_uri_launcher_new(url);

  gtk_uri_launcher_launch(launcher, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), NULL, NULL, NULL);
  g_object_unref(launcher);
}

typedef struct {
  App *t;
  GtkLabel *now;
  GtkButton *button;
} ClangdPart;

/* The preset clangd runs with, and the button for the other one. */
static void show_preset(ClangdPart *part)
{
  gboolean plain = settings_clangd_plain(part->t);

  gtk_label_set_text(part->now, plain ? _("clangd now: Plain clangd") : _("clangd now: t-code defaults"));
  gtk_button_set_label(part->button, plain ? _("Back to t-code Defaults") : _("Use Plain clangd"));
}

static void on_preset(GtkButton *button G_GNUC_UNUSED, gpointer data)
{
  ClangdPart *part = data;

  settings_clangd_preset(part->t, !settings_clangd_plain(part->t));
  show_preset(part);
}

static GtkWidget *wrapped(const char *text, const char *class)
{
  GtkWidget *label = gtk_label_new(text);

  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 60);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  if (class)
    gtk_widget_add_css_class(label, class);
  return label;
}

void show_problem(App *t)
{
  static GtkWidget *window;
  GtkWidget *box, *button;
  GtkEventController *keys;
  ClangdPart *part;

  if (window) {
    gtk_window_present(GTK_WINDOW(window));
    return;
  }
  palette_add_css(css);

  window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(window), _("Having a Problem?"));
  gtk_window_set_transient_for(GTK_WINDOW(window), t->window);
  gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
  gtk_widget_add_css_class(window, "tcode-dialog"); /* window/theme.c: its edge */
  gtk_widget_add_css_class(window, "tcode-problem");
  g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&window);

  box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_start(box, 24);
  gtk_widget_set_margin_end(box, 24);
  gtk_widget_set_margin_top(box, 18);
  gtk_widget_set_margin_bottom(box, 24);

  gtk_box_append(GTK_BOX(box), wrapped(_("Something does not work"), "section"));
  gtk_box_append(GTK_BOX(box), wrapped(_("Tell us on GitHub: a new issue opens in the browser with t-code's version"
                                         " and your system filled in. A GitHub account is needed."),
                                       NULL));
  button = gtk_button_new_with_label(_("Open a New Issue on GitHub"));
  gtk_widget_set_halign(button, GTK_ALIGN_START);
  g_signal_connect(button, "clicked", G_CALLBACK(on_issue), NULL);
  gtk_box_append(GTK_BOX(box), button);

  gtk_box_append(GTK_BOX(box), wrapped(_("t-code is slow"), "section"));
  gtk_box_append(
      GTK_BOX(box),
      wrapped(_("t-code starts clangd with settings measured to use less memory: two worker threads, its precompiled"
                " headers on disk. On a big project or a fast machine, completion and errors can come later"
                " than they could. Plain clangd runs clangd as it comes: every core, its own caches. It uses more"
                " memory and CPU. You can go back to t-code's defaults at any time, here or in Settings › C / C++."),
              NULL));
  part = g_new(ClangdPart, 1);
  part->t = t;
  part->now = GTK_LABEL(wrapped("", "note"));
  part->button = GTK_BUTTON(gtk_button_new());
  gtk_widget_set_halign(GTK_WIDGET(part->button), GTK_ALIGN_START);
  g_signal_connect_data(part->button, "clicked", G_CALLBACK(on_preset), part, (GClosureNotify)(void (*)(void))g_free,
                        0);
  show_preset(part);
  gtk_box_append(GTK_BOX(box), GTK_WIDGET(part->now));
  gtk_box_append(GTK_BOX(box), GTK_WIDGET(part->button));
  gtk_window_set_child(GTK_WINDOW(window), box);

  keys = gtk_shortcut_controller_new(); /* Escape closes it */
  gtk_shortcut_controller_add_shortcut(
      GTK_SHORTCUT_CONTROLLER(keys),
      gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0), gtk_named_action_new("window.close")));
  gtk_widget_add_controller(window, keys);
  gtk_window_present(GTK_WINDOW(window));
}
