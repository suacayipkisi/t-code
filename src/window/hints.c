/* The key hints (see hints.h). A command's hint shows the key in effect (the user's own when set), and
 * none when the command has no key. */
#include "window/hints.h"

#include "application/i18n.h"
#include "debug/debugger.h"
#include "editor/tabs.h"
#include "lsp/client/client.h"
#include "lsp/inline/diagnostics.h"
#include "window/commands.h"

#include <string.h>

/* A key of a panel's own, or (key NULL) a command of the window's table by its name there. */
typedef struct {
  const char *key, *command, *label;
} Hint;

/* clang-format off */
static const Hint in_files[] = {
  { "↑ ↓", NULL, N_("Move") }, { "→ ←", NULL, N_("Open / Close Folder") }, { "Enter", NULL, N_("Open File") },
  { "Esc", NULL, N_("Back to Code") }, { "a", NULL, N_("New") }, { "r", NULL, N_("Rename") },
  { "d", NULL, N_("Delete") }, { 0 },
};
static const Hint in_picker[] = {
  { "↑ ↓", NULL, N_("Choose") }, { "Enter", NULL, N_("Open") }, { "Esc", NULL, N_("Close") }, { 0 },
};
static const Hint in_find[] = {
  { "Enter", NULL, N_("Next") }, { "Shift+Enter", NULL, N_("Previous") }, { "Esc", NULL, N_("Close") }, { 0 },
};
static const Hint in_list[] = {
  { "↑ ↓", NULL, N_("Choose") }, { "Tab", NULL, N_("Insert") }, { "Esc", NULL, N_("Close") }, { 0 },
};
static const Hint in_shell[] = {
  { NULL, "Focus Editor", N_("Back to Code") }, { NULL, "Toggle Shell", N_("Hide") },
  { NULL, "Terminal: New Terminal", N_("New Terminal") }, { 0 },
};
static const Hint when_paused[] = {
  { NULL, "Debug: Step Over", N_("Step Over") }, { NULL, "Debug: Step Into", N_("Step Into") },
  { NULL, "Debug: Step Out", N_("Step Out") }, { NULL, "Debug: Start Debugging / Continue", N_("Continue") },
  { NULL, "Debug: Toggle Breakpoint", N_("Breakpoint") }, { NULL, "Debug: Stop", N_("Stop") }, { 0 },
};
static const Hint when_running[] = {
  { NULL, "Debug: Pause", N_("Pause") }, { NULL, "Debug: Stop", N_("Stop") },
  { NULL, "Debug: Restart", N_("Restart") }, { 0 },
};
static const Hint on_selection[] = {
  { NULL, "Add Selection to Next Find Match", N_("Add Next Match") },
  { NULL, "Select All Occurrences", N_("All Matches") }, { NULL, "Toggle Line Comment", N_("Comment") },
  { NULL, "Move Line Up", N_("Move Up") }, { NULL, "Search in Files", N_("Search in Files") }, { 0 },
};
static const Hint on_problem[] = {
  { NULL, "Quick Fix…", N_("Quick Fix") }, { NULL, "Show Hover", N_("Details") },
  { NULL, "View: Toggle Problems", N_("Problems") }, { 0 },
};
static const Hint with_server[] = {
  { NULL, "Trigger Suggest", N_("Suggest") }, { NULL, "Go to Definition", N_("Definition") },
  { NULL, "Show Hover", N_("Details") }, { 0 },
};
static const Hint with_tabs[] = { { NULL, "Last Used Tab", N_("Last File") }, { 0 } };
static const Hint anywhere[] = {
  { NULL, "Go to File…", N_("Go to File") }, { NULL, "Focus File Manager", N_("Files") },
  { NULL, "Command Palette…", N_("Commands") }, { 0 },
};
/* clang-format on */

/* The first of command's keys as shown (g_free), or NULL. */
static char *key_of(const char *command)
{
  for (int i = 0; i < command_count(); i++)
    if (strcmp(command_name(i), command) == 0) {
      const char *keys = command_shortcut(i), *end = keys ? strstr(keys, ", ") : NULL;
      return end ? g_strndup(keys, (gsize)(end - keys)) : g_strdup(keys);
    }
  g_warning("hints: no command named \"%s\"", command);
  return NULL;
}

static void add_hints(GString *markup, const Hint *hints)
{
  for (; hints->label; hints++) {
    char *key = hints->key ? g_strdup(hints->key) : key_of(hints->command);
    if (key) {
      char *one = g_markup_printf_escaped("%s <span alpha=\"60%%\">%s</span>", key, _(hints->label));
      g_string_append_printf(markup, "%s%s", markup->len ? "    " : "", one);
      g_free(one);
    }
    g_free(key);
  }
}

static gboolean inside(GtkWidget *focus, const char *css_class)
{
  for (; focus; focus = gtk_widget_get_parent(focus))
    if (gtk_widget_has_css_class(focus, css_class))
      return TRUE;
  return FALSE;
}

static void on_list(GObject *completion, App *t, gboolean shown)
{
  g_object_set_data(completion, "t-code-list-shown", GINT_TO_POINTER(shown));
  hints_changed(t);
}

static void on_list_show(GObject *completion, App *t)
{
  on_list(completion, t, TRUE);
}

static void on_list_hide(GObject *completion, App *t)
{
  on_list(completion, t, FALSE);
}

/* The editor's completion list and selection tell the hints from now on. */
static void follow_editor(Tab *tab)
{
  GObject *completion = G_OBJECT(gtk_source_view_get_completion(tab->source));

  if (g_object_get_data(completion, "t-code-hints"))
    return;
  g_object_set_data(completion, "t-code-hints", tab->app);
  g_signal_connect(completion, "show", G_CALLBACK(on_list_show), tab->app);
  g_signal_connect(completion, "hide", G_CALLBACK(on_list_hide), tab->app);
  g_signal_connect_swapped(tab->buffer, "notify::has-selection", G_CALLBACK(hints_changed), tab->app);
}

/* Whether the hints for anywhere follow them. */
static gboolean add_editor_hints(GString *markup, Tab *tab)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter cursor;

  follow_editor(tab);
  if (g_object_get_data(G_OBJECT(gtk_source_view_get_completion(tab->source)), "t-code-list-shown")) {
    add_hints(markup, in_list);
    return FALSE;
  }
  if (debug_active(tab->app)) {
    add_hints(markup, debug_paused(tab->app) ? when_paused : when_running);
    return FALSE;
  }
  if (gtk_text_buffer_get_has_selection(buffer)) {
    add_hints(markup, on_selection);
    return FALSE;
  }
  gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
  char *problem = diagnostics_at(tab, &cursor, FALSE);
  if (problem)
    add_hints(markup, on_problem);
  else if (lsp_has(tab))
    add_hints(markup, with_server);
  g_free(problem);
  return TRUE;
}

static gboolean show_hints(gpointer data)
{
  App *t = data;
  GString *markup;
  gboolean more = FALSE;

  t->status.hints_id = 0;
  if (t->closing || !t->status.hints || !t->settings.minimal)
    return G_SOURCE_REMOVE;
  GtkWindow *window = t->editors.second && gtk_window_is_active(t->editors.second) ? t->editors.second : t->window;
  GtkWidget *focus = gtk_window_get_focus(window);
  Tab *tab = current_tab(t);

  markup = g_string_new(NULL);
  if (inside(focus, "tcode-picker") || (focus && gtk_widget_has_css_class(t->layout.search_bar, "open") &&
                                        gtk_widget_is_ancestor(focus, t->layout.search_bar)))
    add_hints(markup, in_picker);
  else if (inside(focus, "tcode-find"))
    add_hints(markup, in_find);
  else if (focus && t->files && (focus == t->files || gtk_widget_is_ancestor(focus, t->files)))
    add_hints(markup, in_files);
  else if (focus && VTE_IS_TERMINAL(focus))
    add_hints(markup, in_shell);
  else if (tab && tab->kind == TAB_EDITOR && inside(focus, "tcode-editor"))
    more = add_editor_hints(markup, tab);
  else if (debug_active(t))
    add_hints(markup, debug_paused(t) ? when_paused : when_running);
  else
    more = TRUE;
  if (more) {
    if (tab_count(t) > 1)
      add_hints(markup, with_tabs);
    add_hints(markup, anywhere);
  }
  if (g_strcmp0(gtk_label_get_label(t->status.hints), markup->str) != 0)
    gtk_label_set_markup(t->status.hints, markup->str);
  g_string_free(markup, TRUE);
  return G_SOURCE_REMOVE;
}

void hints_changed(App *t)
{
  if (t->settings.minimal && t->status.hints && !t->status.hints_id && !t->closing)
    t->status.hints_id = g_idle_add(show_hints, t);
}

void hints_follow(App *t, GtkWindow *window)
{
  g_signal_connect_swapped(window, "notify::focus-widget", G_CALLBACK(hints_changed), t);
}

GtkWidget *hints_label(App *t)
{
  GtkWidget *label = gtk_label_new(NULL);

  t->status.hints = GTK_LABEL(label);
  gtk_label_set_ellipsize(t->status.hints, PANGO_ELLIPSIZE_END); /* a narrow window shows the first ones */
  gtk_label_set_xalign(t->status.hints, 0);
  return label;
}
