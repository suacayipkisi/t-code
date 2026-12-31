/*
 * Line blame (see blame.h).
 */
#include "editor/decor/blame.h"

#include "application/i18n.h"
#include "editor/editorview.h"
#include "git/gitstatus.h"
#include "window/palette.h"

#include <string.h>

#define BLAME_MS 100     /* from a click to asking about its line (the cursor is there by then) */
#define BLAME_GAP "    " /* between the line's end and the blame */
#define SUMMARY_MAX 60   /* characters of the commit's subject shown */

struct Blame {
  Tab *tab;
  GtkTextBuffer *buffer; /* outlives the page: the tab holds a reference */
  guint rest_id;
  GCancellable *asking;
  GtkGesture *click; /* the view's */
  int line;          /* the clicked line, -1 for none */
  char *text;        /* NULL: nothing shown */
};

/* An answer about to come: dropped once cancelled (the Blame may be gone then). */
typedef struct {
  Blame *blame;
  GCancellable *cancel;
  guint changes; /* the text it is about (tab->view->changes) */
  int line;
  VcsKind kind; /* git blames that line; hg and svn the whole file */
} BlameAsking;

static gboolean blame_wanted(Blame *b)
{
  return b->tab->app->settings.line_blame && !b->tab->view->readonly && !b->tab->view->large && b->tab->path &&
         git_repo_of(b->tab->path); /* in the project's repository or one nested in it */
}

static void blame_clear(Blame *b)
{
  g_cancellable_cancel(b->asking);
  g_clear_object(&b->asking);
  if (b->text)
    gtk_widget_queue_draw(GTK_WIDGET(b->tab->source));
  g_clear_pointer(&b->text, g_free);
  b->line = -1;
}

/* "3 days ago" for a Unix time. */
static char *time_ago(gint64 when)
{
  gint64 ago = g_get_real_time() / G_USEC_PER_SEC - when;
  const char *text;
  int n;

  if ((n = (int)(ago / (365 * 86400))) > 0)
    text = i18n_plural("%d year ago", "%d years ago", n);
  else if ((n = (int)(ago / (30 * 86400))) > 0)
    text = i18n_plural("%d month ago", "%d months ago", n);
  else if ((n = (int)(ago / (7 * 86400))) > 0)
    text = i18n_plural("%d week ago", "%d weeks ago", n);
  else if ((n = (int)(ago / 86400)) > 0)
    text = i18n_plural("%d day ago", "%d days ago", n);
  else if ((n = (int)(ago / 3600)) > 0)
    text = i18n_plural("%d hour ago", "%d hours ago", n);
  else if ((n = (int)(ago / 60)) > 0)
    text = i18n_plural("%d minute ago", "%d minutes ago", n);
  else
    return g_strdup(_("just now"));
  return g_strdup_printf(text, n);
}

/* git blame --porcelain's answer for one line: "Ada, 3 days ago · Fix the parser", or NULL. */
static char *blame_line_text(const char *porcelain)
{
  char **lines = g_strsplit(porcelain, "\n", -1);
  const char *author = NULL, *summary = "";
  gint64 when = -1;
  char *text = NULL;

  for (int i = 1; lines[0] && lines[i] && lines[i][0] != '\t'; i++)
    if (g_str_has_prefix(lines[i], "author "))
      author = lines[i] + strlen("author ");
    else if (g_str_has_prefix(lines[i], "author-time "))
      when = g_ascii_strtoll(lines[i] + strlen("author-time "), NULL, 10);
    else if (g_str_has_prefix(lines[i], "summary "))
      summary = lines[i] + strlen("summary ");
  if (lines[0] && strspn(lines[0], "0") == 40) /* git's name for the text that is not committed */
    text = g_strdup_printf(BLAME_GAP "%s", _("Not committed yet"));
  else if (author && when >= 0) {
    gboolean cut = g_utf8_strlen(summary, -1) > SUMMARY_MAX;
    char *ago = time_ago(when), *subject = cut ? g_utf8_substring(summary, 0, SUMMARY_MAX - 1) : NULL;
    text = g_strdup_printf(BLAME_GAP "%s, %s%s%s%s", author, ago, *summary ? " · " : "", cut ? subject : summary,
                           cut ? "…" : "");
    g_free(subject);
    g_free(ago);
  }
  g_strfreev(lines);
  return text;
}

static void on_blamed(GObject *source, GAsyncResult *result, gpointer data)
{
  BlameAsking *asking = data;
  char *out = NULL;
  gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &out, NULL, NULL);

  if (!g_cancellable_is_cancelled(asking->cancel)) {
    Blame *b = asking->blame;
    g_clear_object(&b->asking);
    if (ok && g_subprocess_get_successful(G_SUBPROCESS(source)) && asking->changes == b->tab->view->changes) {
      if (asking->kind != VCS_GIT) { /* the whole file's blame from hg or svn: its line in git's form */
        char *line = vcs_git_blame(asking->kind, out, asking->line);
        g_free(out);
        out = line;
      }
      b->line = asking->line;
      b->text = out ? blame_line_text(out) : NULL;
      gtk_widget_queue_draw(GTK_WIDGET(b->tab->source));
    }
  }
  g_object_unref(asking->cancel);
  g_free(asking);
  g_free(out);
}

static gboolean blame_rested(gpointer data)
{
  Blame *b = data;
  GtkTextIter cursor, start, end;
  GSubprocess *git;

  b->rest_id = 0;
  if (!blame_wanted(b) || b->tab->view->loading)
    return G_SOURCE_REMOVE;
  gtk_text_buffer_get_iter_at_mark(b->buffer, &cursor, gtk_text_buffer_get_insert(b->buffer));
  int line = gtk_text_iter_get_line(&cursor);
  if (line != b->line) { /* the click did something else (a link followed, a selection dragged) */
    b->line = -1;
    return G_SOURCE_REMOVE;
  }
  char *range = g_strdup_printf("%d,%d", line + 1, line + 1), *name = g_path_get_basename(b->tab->path);
  char *folder = g_path_get_dirname(b->tab->path);
  VcsKind kind = vcs_kind_of(folder, NULL);
  GSubprocessLauncher *launcher = g_subprocess_launcher_new(
      G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
  g_subprocess_launcher_set_cwd(launcher, folder);
  g_subprocess_launcher_setenv(launcher, "HGPLAIN", "1", TRUE);
  if (kind == VCS_HG || kind == VCS_SVN) {
    /* They blame the file as saved: with unsaved edits its lines would be off, so nothing shows. */
    char **args = gtk_text_buffer_get_modified(b->buffer) ? NULL : vcs_blame_args(kind, name);
    GPtrArray *argv = g_ptr_array_new();
    g_ptr_array_add(argv, (gpointer)vcs_program(kind));
    for (int i = 0; args && args[i]; i++)
      g_ptr_array_add(argv, args[i]);
    g_ptr_array_add(argv, NULL);
    git = args ? g_subprocess_launcher_spawnv(launcher, (const char *const *)argv->pdata, NULL) : NULL;
    g_ptr_array_free(argv, TRUE);
    g_strfreev(args);
  } else {
    kind = VCS_GIT;
    git = g_subprocess_launcher_spawn(launcher, NULL, "git", "blame", "--porcelain", "-L", range, "--contents", "-",
                                      "--", name, NULL);
  }
  if (git) {
    BlameAsking *asking = g_new0(BlameAsking, 1);
    char *text;
    gtk_text_buffer_get_bounds(b->buffer, &start, &end);
    text = gtk_text_buffer_get_text(b->buffer, &start, &end, TRUE);
    b->asking = g_cancellable_new();
    asking->blame = b;
    asking->cancel = g_object_ref(b->asking);
    asking->changes = b->tab->view->changes;
    asking->line = line;
    asking->kind = kind;
    g_subprocess_communicate_utf8_async(git, kind == VCS_GIT ? text : NULL, b->asking, on_blamed, asking);
    g_free(text);
    g_object_unref(git);
  }
  g_object_unref(launcher);
  g_free(folder);
  g_free(name);
  g_free(range);
  return G_SOURCE_REMOVE;
}

/* What is shown, asked or about to be asked is dropped, until the next click. */
static void blame_drop(Blame *b)
{
  g_clear_handle_id(&b->rest_id, g_source_remove);
  blame_clear(b);
}

/* A click on line: it is asked about, unless it already is. */
static void blame_clicked(Blame *b, int line)
{
  if (line == b->line && (b->text || b->rest_id || b->asking))
    return;
  blame_drop(b);
  if (blame_wanted(b)) {
    b->line = line;
    b->rest_id = g_timeout_add(BLAME_MS, blame_rested, b);
  }
}

/* Seen before the view moves the cursor there, so the line comes from the click itself. */
static void on_blame_pressed(GtkGestureClick *click G_GNUC_UNUSED, int n G_GNUC_UNUSED, double x, double y, Blame *b)
{
  GtkTextView *view = GTK_TEXT_VIEW(b->tab->source);
  GtkTextIter at;
  int left, top;

  gtk_text_view_window_to_buffer_coords(view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &left, &top);
  if (left < 0) /* the gutter */
    return;
  gtk_text_view_get_line_at_y(view, &at, top, NULL);
  blame_clicked(b, gtk_text_iter_get_line(&at));
}

/* The cursor left the clicked line (the keyboard, a search, a jump). */
static void on_blame_mark_set(GtkTextBuffer *buffer, const GtkTextIter *where, GtkTextMark *mark, Blame *b)
{
  if (b->line >= 0 && mark == gtk_text_buffer_get_insert(buffer) && gtk_text_iter_get_line(where) != b->line)
    blame_drop(b);
}

void blame_attach(Tab *tab)
{
  Blame *b = g_new0(Blame, 1);
  GtkGesture *click = gtk_gesture_click_new();

  b->tab = tab;
  b->buffer = GTK_TEXT_BUFFER(tab->buffer);
  b->line = -1;
  g_signal_connect(b->buffer, "mark-set", G_CALLBACK(on_blame_mark_set), b);
  g_signal_connect_swapped(b->buffer, "changed", G_CALLBACK(blame_drop), b);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE); /* before the view's */
  g_signal_connect(click, "pressed", G_CALLBACK(on_blame_pressed), b);
  gtk_widget_add_controller(GTK_WIDGET(tab->source), GTK_EVENT_CONTROLLER(click));
  b->click = g_object_ref(click); /* the page may go first */
  tab->view->blame = b;
}

void blame_free(Blame *b)
{
  if (!b)
    return;
  g_cancellable_cancel(b->asking);
  g_clear_object(&b->asking);
  g_clear_handle_id(&b->rest_id, g_source_remove);
  g_signal_handlers_disconnect_by_data(b->buffer, b);
  g_signal_handlers_disconnect_by_data(b->click, b);
  g_object_unref(b->click);
  g_free(b->text);
  g_free(b);
}

void blame_apply_setting(Tab *tab)
{
  Blame *b = tab->view ? tab->view->blame : NULL;

  if (b && !blame_wanted(b))
    blame_drop(b);
}

void blame_draw(Tab *tab, GtkTextView *view, GtkSnapshot *snapshot)
{
  Blame *b = tab->view->blame;
  GtkTextIter end;
  GdkRectangle at;
  int height;

  if (!b || !b->text)
    return;
  gtk_text_buffer_get_iter_at_line(b->buffer, &end, b->line);
  if (!gtk_text_iter_ends_line(&end))
    gtk_text_iter_forward_to_line_end(&end);
  gtk_text_view_get_iter_location(view, &end, &at);
  PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(view), b->text);
  pango_layout_get_pixel_size(layout, NULL, &height);
  gtk_snapshot_save(snapshot);
  gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((float)at.x, (float)(at.y + (at.height - height) / 2)));
  gtk_snapshot_append_layout(snapshot, layout, palette_rgba(PAL_FG_FAINT));
  gtk_snapshot_restore(snapshot);
  g_object_unref(layout);
}

const char *blame_text(Tab *tab)
{
  Blame *b = tab->view ? tab->view->blame : NULL;

  return b && b->text ? b->text + strlen(BLAME_GAP) : NULL;
}
