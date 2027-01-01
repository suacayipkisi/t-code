/*
 * Editors (see editor.h): opening a file into a GtkSourceView tab, loading it in the background,
 * saving (Ctrl+S, autosave, before Build and Commit), loading it again when it changes on disk, and
 * closing, which asks about unsaved changes. The page itself is built in editorview.c.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE /* realpath */
#endif
#include "editor/editor.h"

#include "app.h"
#include "application/i18n.h"
#include "editor/decor/breadcrumbs.h"
#include "editor/gutter/breakpoints.h"
#include "editor/text/detect.h"
#include "editor/gutter/diffgutter.h"
#include "editor/editorview.h"
#include "editor/gutter/folding.h"
#include "editor/editing/multicursor.h"
#include "editor/moves.h"
#include "editor/preview/preview.h"
#include "editor/tabs.h"
#include "editor/recovery.h"
#include "files/fileops.h"
#include "git/compare.h"
#include "git/gitstatus.h"
#include "lsp/client/client.h"
#include "lsp/inline/completion.h"
#include "lsp/inline/diagnostics.h"
#include "lsp/symbols/outline.h"
#include "project/project.h"
#include "project/session.h"
#include "window/statusbar.h"
#include "ipc/socket.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RECOVERED 10 /* tabs opened for unsaved changes found at start */
#define RELOAD_MS 200    /* a burst of changes on disk is looked at once */
#define CONFLICT_TEXT N_("%s changed on disk. Your changes are not saved.")
#define SNIFF_BYTES 65536 /* the start of a file, enough to tell its language and indentation */

/* A message box over the tab's window ("Could not save main.c"). */
static void show_error(Tab *tab, const char *message, const char *detail)
{
  GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", message);

  g_warning("%s%s%s", message, detail ? ": " : "", detail ? detail : "");
  gtk_alert_dialog_set_detail(dialog, detail);
  gtk_alert_dialog_show(dialog, tab_window(tab));
  g_object_unref(dialog);
}

/* The file's identity on disk now (changes with every write), or NULL when it is gone. */
static char *disk_etag(const char *path)
{
  GFile *file = g_file_new_for_path(path);
  GFileInfo *info = g_file_query_info(file, G_FILE_ATTRIBUTE_ETAG_VALUE, G_FILE_QUERY_INFO_NONE, NULL, NULL);
  char *etag = info ? g_strdup(g_file_info_get_etag(info)) : NULL;

  g_clear_object(&info);
  g_object_unref(file);
  return etag;
}

/* The file went away from (or came back to) the disk: the tab says so. */
static void set_deleted(Tab *tab, gboolean deleted)
{
  if (tab->view->deleted == deleted)
    return;
  tab->view->deleted = deleted;
  update_tab_label(tab);
}

/* Whether the file that was there when it was loaded or saved is gone. Nothing by itself makes it again. */
static gboolean is_deleted(Tab *tab)
{
  char *now = tab->view->etag ? disk_etag(tab->path) : NULL;

  set_deleted(tab, tab->view->etag && !now);
  g_free(now);
  return tab->view->deleted;
}

/* The file is as the editor knows it: etag (taken) is its state on disk. */
static void set_etag(Tab *tab, char *etag)
{
  EditorView *v = tab->view;

  g_free(v->etag);
  v->etag = etag;
  g_free(v->mark);
  v->mark = etag && !v->readonly ? moves_mark(tab->path) : NULL;
}

/* The save conflict ---------------------------------------------------------------------------- */

/* The file changed on disk while the editor has changes of its own: neither side is thrown away
 * until the user says which (Overwrite / Reload / Compare). */
static void hide_conflict(Tab *tab)
{
  if (tab->view->conflict)
    gtk_widget_set_visible(tab->view->conflict, FALSE);
}

static void on_overwrite(GtkButton *button G_GNUC_UNUSED, Tab *tab)
{
  hide_conflict(tab);
  tab->view->overwrite = TRUE;
  save_editor(tab);
}

static void on_reload(GtkButton *button G_GNUC_UNUSED, Tab *tab)
{
  hide_conflict(tab);
  editor_reload(tab);
}

static void on_compare(GtkButton *button G_GNUC_UNUSED, Tab *tab)
{
  compare_with_disk(tab->app, tab->path);
}

static void add_button(GtkWidget *bar, const char *label, GCallback clicked, Tab *tab)
{
  GtkWidget *button = gtk_button_new_with_label(label);

  g_signal_connect(button, "clicked", clicked, tab);
  gtk_box_append(GTK_BOX(bar), button);
}

/* Shows the bar over the editor (made the first time). */
static void show_conflict(Tab *tab)
{
  EditorView *v = tab->view;

  if (!v->conflict) {
    char *name = g_path_get_basename(tab->path);
    char *text = g_strdup_printf(_(CONFLICT_TEXT), name);
    GtkWidget *label = gtk_label_new(text);
    v->conflict = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(v->conflict, "tcode-conflict");
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(v->conflict), label);
    add_button(v->conflict, _("Compare"), G_CALLBACK(on_compare), tab);
    add_button(v->conflict, _("Reload"), G_CALLBACK(on_reload), tab);
    add_button(v->conflict, _("Overwrite"), G_CALLBACK(on_overwrite), tab);
    gtk_box_prepend(GTK_BOX(v->column), v->conflict);
    g_free(text);
    g_free(name);
  }
  gtk_widget_set_visible(v->conflict, TRUE);
}

gboolean editor_in_conflict(Tab *tab)
{
  return tab->kind == TAB_EDITOR && tab->view->conflict && gtk_widget_get_visible(tab->view->conflict);
}

/* Following the cursor and the changes ------------------------------------------------------- */

/* The cursor's line and column for the status bar (the column with tabs expanded). */
static void update_position(Tab *tab)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter iter;

  gtk_text_buffer_get_iter_at_mark(buffer, &iter, gtk_text_buffer_get_insert(buffer));
  tab->cursor.line = gtk_text_iter_get_line(&iter) + 1;
  tab->cursor.column = (int)gtk_source_view_get_visual_column(tab->source, &iter) + 1;
  if (tab == current_tab(tab->app))
    status_show_position(tab->app);
}

static void on_mark_set(GtkTextBuffer *buffer, const GtkTextIter *where G_GNUC_UNUSED, GtkTextMark *mark, Tab *tab)
{
  if (mark == gtk_text_buffer_get_insert(buffer) && !tab->view->loading)
    update_position(tab);
}

/* Saved or changed: the "●" in the tab's label. An edited temporary tab is kept. */
static void on_modified_changed(GtkTextBuffer *buffer, Tab *tab)
{
  tab->modified = gtk_text_buffer_get_modified(buffer);
  if (tab->modified && !tab->view->loading) /* typed, not the file coming in */
    tab->temporary = FALSE;
  if (!tab->modified) /* saved, undone to the saved text, or loaded again */
    recovery_forget(tab);
  update_tab_label(tab);
}

static gboolean autosave_now(gpointer data)
{
  Tab *tab = data;

  tab->view->autosave_id = 0;
  if (tab->modified && !is_deleted(tab))
    save_editor(tab);
  return G_SOURCE_REMOVE;
}

/* With autosave on, the file is saved a second after the last change. */
static void schedule_autosave(Tab *tab)
{
  EditorView *v = tab->view;

  /* files alone (no project) save only when asked, as a terminal editor does */
  if (!tab->app->settings.autosave || tab->app->project.files_only || v->readonly || editor_in_conflict(tab))
    return; /* the user decides first */
  g_clear_handle_id(&v->autosave_id, g_source_remove);
  guint delay = tab->app->settings.autosave_ms > 0 ? (guint)tab->app->settings.autosave_ms : 1000;
  v->autosave_id = g_timeout_add(delay, autosave_now, tab);
}

/* Typed, pasted, undone. */
static void on_changed(GtkTextBuffer *buffer G_GNUC_UNUSED, Tab *tab)
{
  EditorView *v = tab->view;

  v->changes++;
  if (v->loading)
    return;
  update_position(tab);
  socket_did_change(tab->app, tab->path);
  if (!v->readonly && !editor_in_conflict(tab))
    recovery_schedule_snapshot(tab);
  schedule_autosave(tab);
}

/* Scrolls the cursor into view (editor_view_reveal_cursor). A view not on the screen yet (a hidden
 * tab, a new one) has no size to scroll in: it scrolls once it is shown and laid out. */
static gboolean scroll_to_cursor(gpointer data)
{
  Tab *tab = data;

  tab->view->scroll_id = 0;
  if (!gtk_widget_get_mapped(GTK_WIDGET(tab->source))) {
    tab->view->scroll_pending = TRUE;
    return G_SOURCE_REMOVE;
  }
  if (gtk_widget_get_width(GTK_WIDGET(tab->source)) <= 1) { /* shown but not laid out yet: in a moment */
    tab->view->scroll_id = g_timeout_add(50, scroll_to_cursor, tab);
    return G_SOURCE_REMOVE;
  }
  tab->view->scroll_pending = FALSE;
  editor_view_reveal_cursor(tab);
  return G_SOURCE_REMOVE;
}

/* Shown: the language server gets the file now (clangd keeps hundreds of KB to MB per open
 * file: a restored session's hidden tabs would cost it all), and a scroll that waited for it comes,
 * after the layout (idles come after it). */
static void on_view_mapped(GtkWidget *view G_GNUC_UNUSED, Tab *tab)
{
  if (tab->view->lsp_pending) {
    tab->view->lsp_pending = FALSE;
    lsp_open(tab);
  } else {
    lsp_touch(tab);
  }
  if (tab->view->scroll_pending && !tab->view->scroll_id)
    tab->view->scroll_id = g_idle_add(scroll_to_cursor, tab);
}

/* Saving ------------------------------------------------------------------------------------- */

typedef struct {
  Tab *tab; /* gone when cancel is cancelled */
  GCancellable *cancel;
  char *path;      /* where it is written: the tab's file may be moved meanwhile */
  GArray *waiters; /* SaveWaiter */
  guint changes;   /* the buffer's change count when its text was taken */
  char *text;      /* the file's bytes: in its own encoding */
  gsize length;
} SaveJob;

static void start_save(Tab *tab, GArray *waiters);

/* Tells a save's callers how it went, and frees the list. */
static void call_waiters(GArray *waiters, gboolean ok)
{
  for (guint i = 0; i < waiters->len; i++) {
    SaveWaiter *w = &g_array_index(waiters, SaveWaiter, i);
    w->func(w->data, ok);
  }
  g_array_free(waiters, TRUE);
}

/* The file was moved while it was being saved: the write either went along with it, or made a file under the
 * old name again, which goes. The text is saved once more, under the new name. */
static void save_moved(SaveJob *job, gboolean ok, const char *etag)
{
  EditorView *v = job->tab->view;
  char *old = ok ? disk_etag(job->path) : NULL, *now = disk_etag(job->tab->path);

  if (old && g_strcmp0(old, etag) == 0)
    g_unlink(job->path);
  if (ok && g_strcmp0(now, etag) == 0)
    set_etag(job->tab, g_strdup(etag));
  v->save_again = FALSE;
  g_array_append_vals(job->waiters, v->next_waiters->data, v->next_waiters->len);
  g_array_set_size(v->next_waiters, 0);
  start_save(job->tab, g_steal_pointer(&job->waiters));
  g_free(old);
  g_free(now);
}

/* The file was written (or not). Changes typed meanwhile keep the tab unsaved, for the next save. */
static void on_saved(GObject *source, GAsyncResult *result, gpointer data)
{
  SaveJob *job = data;
  GError *error = NULL;
  char *etag = NULL;
  gboolean ok = g_file_replace_contents_finish(G_FILE(source), result, &etag, &error);

  if (!g_cancellable_is_cancelled(job->cancel)) {
    Tab *tab = job->tab;
    EditorView *v = tab->view;
    v->saving = FALSE;
    if (strcmp(job->path, tab->path) != 0) {
      save_moved(job, ok, etag);
    } else if (ok) {
      hide_conflict(tab);
      set_etag(tab, g_steal_pointer(&etag));
      v->save_failed = FALSE;
      set_deleted(tab, FALSE);
      if (v->changes == job->changes)
        gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), FALSE);
      refresh_branch(tab->app); /* the work tree changed */
      lsp_saved(tab);
      socket_did_save(tab->app, tab->path);
    } else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG)) { /* changed on disk meanwhile */
      show_conflict(tab);
    } else if (!v->save_failed) { /* autosave would say it every second */
      char *name = g_path_get_basename(tab->path), *message = g_strdup_printf(_("Could not save %s"), name);
      v->save_failed = TRUE;
      show_error(tab, message, error->message);
      g_free(message);
      g_free(name);
    }
    if (job->waiters && v->save_again) {
      GArray *next = v->next_waiters;
      v->save_again = FALSE;
      v->next_waiters = g_array_new(FALSE, FALSE, sizeof(SaveWaiter));
      start_save(tab, next);
    }
  }
  if (job->waiters) /* else they wait for the save under the new name */
    call_waiters(job->waiters, ok);
  g_clear_error(&error);
  g_free(etag);
  g_free(job->path);
  g_free(job->text);
  g_object_unref(job->cancel);
  g_free(job);
}

/* text (UTF-8, taken) as the file's bytes: back in the encoding it was loaded from (with a UTF-16 file's
 * byte order mark), or NULL when that encoding cannot hold a character of it. */
static char *file_bytes(EditorView *v, char *text, gsize *length)
{
  const GtkSourceEncoding *encoding = gtk_source_file_get_encoding(v->file);
  const char *charset = encoding ? gtk_source_encoding_get_charset(encoding) : "UTF-8";
  gboolean utf16 = g_ascii_strcasecmp(charset, "UTF-16") == 0;
  gsize written = 0;
  char *converted;

  if (g_ascii_strcasecmp(charset, "UTF-8") == 0) {
    *length = strlen(text);
    return text;
  }
  converted =
      g_convert(text, -1, utf16 ? (v->utf16_be ? "UTF-16BE" : "UTF-16LE") : charset, "UTF-8", NULL, &written, NULL);
  g_free(text);
  if (converted && utf16) { /* the loader took the byte order mark out of the text */
    char *marked = g_malloc(written + 2);
    marked[0] = v->utf16_be ? '\xfe' : '\xff';
    marked[1] = v->utf16_be ? '\xff' : '\xfe';
    memcpy(marked + 2, converted, written);
    g_free(converted);
    converted = marked;
    written += 2;
  }
  *length = written;
  return converted;
}

/* text (taken) with "\r\n" for each "\n". */
static char *with_crlf(char *text)
{
  char **lines = g_strsplit(text, "\n", -1), *joined = g_strjoinv("\r\n", lines);

  g_strfreev(lines);
  g_free(text);
  return joined;
}

/* Whether every "\n" in text comes after a "\r". */
static gboolean all_crlf(const char *text)
{
  for (const char *n = strchr(text, '\n'); n; n = strchr(n + 1, '\n'))
    if (n == text || n[-1] != '\r')
      return FALSE;
  return TRUE;
}

/* A file whose lines all end in "\r\n" comes into the buffer with "\n" (see EditorView's crlf), in one step
 * that is not undone. GtkSourceView names the line ends after the first one: a file that mixes them stays
 * as it is, so saving it changes no line but the edited ones. */
static void take_crlf(Tab *tab)
{
  EditorView *v = tab->view;
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter start, end;

  v->crlf = !v->lossy && gtk_source_file_get_newline_type(v->file) == GTK_SOURCE_NEWLINE_TYPE_CR_LF;
  if (!v->crlf)
    return;
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
  v->crlf = all_crlf(text);
  if (v->crlf && strstr(text, "\r\n")) {
    char *to = text;
    for (const char *from = text; *from; from++)
      if (!(from[0] == '\r' && from[1] == '\n'))
        *to++ = *from;
    *to = '\0';
    gtk_text_buffer_begin_irreversible_action(buffer);
    gtk_text_buffer_set_text(buffer, text, -1);
    gtk_text_buffer_end_irreversible_action(buffer);
  }
  g_free(text);
}

/* Writes the buffer's text to the file (replacing it whole, so a crash never leaves half a file). A
 * save that comes while one is in flight follows it. */
static void start_save(Tab *tab, GArray *waiters)
{
  EditorView *v = tab->view;
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  SaveJob *job;
  GtkTextIter start, end;
  GFile *file;

  if (v->saving || v->loading) {
    g_array_append_vals(v->next_waiters, waiters->data, waiters->len);
    g_array_free(waiters, TRUE);
    v->save_again = TRUE;
    return;
  }
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  char *bytes = NULL;
  gsize length = 0;
  if (!v->lossy) { /* the file exactly (see editorview.c), in its own encoding and line breaks */
    char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    bytes = file_bytes(v, v->crlf ? with_crlf(text) : text, &length);
  }
  if (!bytes) {
    if (!v->save_failed) { /* autosave would say it every second */
      char *name = g_path_get_basename(tab->path), *message = g_strdup_printf(_("Could not save %s"), name);
      const GtkSourceEncoding *encoding = gtk_source_file_get_encoding(v->file);
      char *detail = v->lossy ? g_strdup(_("It is not text t-code can write back as it was: it is open read-only."))
                              : g_strdup_printf(_("Its encoding, %s, cannot hold every character in it."),
                                                encoding ? gtk_source_encoding_get_charset(encoding) : "?");
      v->save_failed = TRUE;
      show_error(tab, message, detail);
      g_free(detail);
      g_free(message);
      g_free(name);
    }
    call_waiters(waiters, FALSE);
    return;
  }
  job = g_new0(SaveJob, 1);
  job->tab = tab;
  job->cancel = g_object_ref(v->cancel);
  job->path = g_strdup(tab->path);
  job->waiters = waiters;
  job->changes = v->changes;
  job->text = bytes;
  job->length = length;
  v->saving = TRUE;
  file = g_file_new_for_path(tab->path);
  /* Only over the file as it was loaded or last saved: one changed on disk since then (git, another
   * program) fails with G_IO_ERROR_WRONG_ETAG, and the user chooses. Not cancelled when the tab
   * goes: a save that started finishes. */
  g_file_replace_contents_async(file, job->text, job->length, v->overwrite ? NULL : v->etag, FALSE, G_FILE_CREATE_NONE,
                                NULL, on_saved, job);
  v->overwrite = FALSE;
  g_object_unref(file);
}

/* Saves an editor and tells func(data, ok) when it is done. */
static void save_then(Tab *tab, EditorSavedFunc func, gpointer data)
{
  GArray *waiters = g_array_new(FALSE, FALSE, sizeof(SaveWaiter));

  if (func) {
    SaveWaiter w = { func, data };
    g_array_append_val(waiters, w);
  }
  if (tab->view->autosave_id) { /* this save covers it */
    g_source_remove(tab->view->autosave_id);
    tab->view->autosave_id = 0;
  }
  start_save(tab, waiters);
}

void editors_keep_deleted(App *t)
{
  int n = tab_count(t);

  for (int i = 0; i < n; i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind == TAB_EDITOR && tab->modified && is_deleted(tab))
      g_clear_pointer(&tab->view->etag, g_free); /* a new file, as it were */
  }
}

void save_editor(Tab *tab)
{
  if (tab->kind == TAB_EDITOR && !tab->view->readonly)
    save_then(tab, NULL, NULL);
}

typedef struct {
  App *app;
  SavedFunc then;
  gpointer data;
  int left; /* saves not done yet, plus one while they are being started */
} PendingSave;

/* One of save_all()'s saves is done; after the last one, its callback. */
static void one_saved(gpointer data, gboolean ok G_GNUC_UNUSED)
{
  PendingSave *pending = data;

  if (--pending->left > 0)
    return;
  pending->then(pending->app, pending->data);
  g_free(pending);
}

void save_all(App *t, SavedFunc then, gpointer data)
{
  PendingSave *pending = g_new0(PendingSave, 1);
  int n = tab_count(t);

  pending->app = t;
  pending->then = then;
  pending->data = data;
  pending->left = 1;
  for (int i = 0; i < n; i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind == TAB_EDITOR && tab->modified && !tab->view->readonly && !is_deleted(tab)) {
      pending->left++;
      save_then(tab, one_saved, pending);
    }
  }
  one_saved(pending, TRUE);
}

/* Loading ------------------------------------------------------------------------------------ */

static void watch_file(Tab *tab);

typedef struct {
  Tab *tab; /* gone when cancel is cancelled */
  GCancellable *cancel;
  char *path;      /* what is read: the tab's file may be moved meanwhile */
  gboolean legacy; /* the second try, without UTF-8 */
} LoadJob;

static void load_as(Tab *tab, int line, int column, gboolean legacy);

/* Whether a UTF-16 file starts with a big-endian byte order mark. */
static gboolean utf16_big_endian(const char *path)
{
  FILE *file = fopen(path, "rb");
  unsigned char mark[2] = { 0 };
  gboolean big = file && fread(mark, 1, 2, file) == 2 && mark[0] == 0xfe && mark[1] == 0xff;

  if (file)
    fclose(file);
  return big;
}

/* The text from the buffer's start, up to max bytes (about). */
static char *buffer_start(GtkTextBuffer *buffer, int max)
{
  GtkTextIter start, end;

  gtk_text_buffer_get_start_iter(buffer, &start);
  gtk_text_buffer_get_iter_at_offset(buffer, &end, max);
  return gtk_text_buffer_get_slice(buffer, &start, &end, TRUE);
}

/* The loaded text goes to its language server, or its own words complete it. */
static void start_completion(Tab *tab)
{
  if (!lsp_wants(tab) || is_markdown(tab->path)) /* prose: its words, beside the server's links */
    completion_use_words(tab);
  if (lsp_wants(tab)) {
    if (gtk_widget_get_mapped(GTK_WIDGET(tab->source)) || lsp_has(tab)) /* loaded again */
      lsp_open(tab);
    else
      tab->view->lsp_pending = TRUE; /* a hidden tab: once it is shown */
  }
}

/* The file is in the buffer: its language and indentation, the cursor where it was asked for. */
static void on_loaded(GObject *source, GAsyncResult *result, gpointer data)
{
  LoadJob *job = data;
  GError *error = NULL;
  gboolean ok = gtk_source_file_loader_load_finish(GTK_SOURCE_FILE_LOADER(source), result, &error);
  gboolean fallback =
      g_error_matches(error, GTK_SOURCE_FILE_LOADER_ERROR, GTK_SOURCE_FILE_LOADER_ERROR_CONVERSION_FALLBACK);

  if (!g_cancellable_is_cancelled(job->cancel) && strcmp(job->path, job->tab->path) != 0) {
    load_as(job->tab, job->tab->view->goto_line, job->tab->view->goto_column, FALSE); /* from where it is now */
  } else if (!g_cancellable_is_cancelled(job->cancel) && fallback && !job->legacy) {
    /* Not UTF-8: while UTF-8 is a candidate, GtkSourceView keeps it with the bad bytes as "\E9" text,
     * which a save would write. Again with the 8-bit encodings only. */
    load_as(job->tab, job->tab->view->goto_line, job->tab->view->goto_column, TRUE);
  } else if (!g_cancellable_is_cancelled(job->cancel)) {
    Tab *tab = job->tab;
    EditorView *v = tab->view;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
    char *text = buffer_start(buffer, SNIFF_BYTES);
    const GtkSourceEncoding *encoding = gtk_source_file_get_encoding(v->file);

    v->loading = FALSE;
    v->lossy = fallback || gtk_source_file_get_compression_type(v->file) != GTK_SOURCE_COMPRESSION_TYPE_NONE;
    v->utf16_be = encoding && g_ascii_strcasecmp(gtk_source_encoding_get_charset(encoding), "UTF-16") == 0 &&
                  utf16_big_endian(tab->path);
    take_crlf(tab);
    hide_conflict(tab); /* the file as it is on disk now */
    gtk_text_view_set_editable(GTK_TEXT_VIEW(tab->source), !v->readonly && !v->lossy);
    if (v->lossy) {
      char *name = g_path_get_basename(tab->path), *message = g_strdup_printf(_("%s is open read-only"), name);
      show_error(tab, message,
                 fallback ? _("It is not text in UTF-8 or a one-byte encoding: saving it would change its bytes.")
                          : _("It is compressed: t-code would save it uncompressed."));
      g_free(message);
      g_free(name);
    } else if (!ok && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) { /* not found: a new file */
      char *name = g_path_get_basename(tab->path), *message = g_strdup_printf(_("Could not open %s"), name);
      show_error(tab, message, error->message);
      g_free(message);
      g_free(name);
    }
    gtk_source_buffer_set_language(tab->buffer, editor_language(tab->path, text));
    v->own_indent = FALSE;
    if (tab->app->settings.detect_indent) {
      v->own_tabs = !tab->app->settings.tabs_to_spaces;
      v->own_width = tab->app->settings.tab_size;
      v->own_indent = detect_indent(text, -1, &v->own_tabs, &v->own_width);
    }
    v->config = (IndentStyle){ -1, 0 };
    /* Old versions are in a temporary folder, away from the project's files. */
    v->config_from = v->readonly ? NULL : indent_from_config(tab->path, &v->config);
    v->large = gtk_text_buffer_get_line_count(buffer) >= LARGE_FILE_LINES ||
               gtk_text_buffer_get_char_count(buffer) >= LARGE_FILE_CHARS;
    editor_view_apply_settings(tab);
    gtk_text_buffer_set_modified(buffer, FALSE);
    set_etag(tab, disk_etag(tab->path));
    set_deleted(tab, FALSE);
    editor_goto(tab, MAX(v->goto_line, 1), MAX(v->goto_column, 1));
    watch_file(tab);
    diff_gutter_loaded(tab);
    breakpoints_loaded(tab);
    breadcrumbs_update(tab);
    start_completion(tab);
    if (v->save_again) { /* asked for while it loaded: the buffer is what the file holds now */
      GArray *waiting = v->next_waiters;
      v->save_again = FALSE;
      v->next_waiters = g_array_new(FALSE, FALSE, sizeof(SaveWaiter));
      call_waiters(waiting, TRUE);
    }
    diagnostics_restore(tab); /* plugins' for this file */
    if (ok || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
      socket_did_open(tab->app, tab->path);
    g_free(text);
    recovery_check_and_prompt(tab);
    socket_editor_loaded(tab);
  }
  g_clear_error(&error);
  g_object_unref(job->cancel);
  g_free(job->path);
  g_free(job);
  g_object_unref(source);
}

/* The encodings for a file that is not UTF-8: the locale's when it is another one, then ISO-8859-15,
 * which takes every byte (so the file's bytes come back on save). */
static GSList *legacy_encodings(void)
{
  const char *charset = NULL;
  const GtkSourceEncoding *locale = g_get_charset(&charset) ? NULL : gtk_source_encoding_get_from_charset(charset);
  GSList *list = locale ? g_slist_append(NULL, (gpointer)locale) : NULL;

  return g_slist_append(list, (gpointer)gtk_source_encoding_get_from_charset("ISO-8859-15"));
}

/* Reads the file into the buffer in the background; the cursor then goes to line and column. */
static void load(Tab *tab, int line, int column)
{
  load_as(tab, line, column, FALSE);
}

/* load, with the 8-bit encodings only when legacy. */
static void load_as(Tab *tab, int line, int column, gboolean legacy)
{
  EditorView *v = tab->view;
  GFile *file = g_file_new_for_path(tab->path);
  GtkSourceFileLoader *loader;
  LoadJob *job = g_new0(LoadJob, 1);

  gtk_source_file_set_location(v->file, file);
  loader = gtk_source_file_loader_new(tab->buffer, v->file);
  if (legacy) {
    GSList *encodings = legacy_encodings();
    gtk_source_file_loader_set_candidate_encodings(loader, encodings);
    g_slist_free(encodings);
  }
  job->tab = tab;
  job->path = g_strdup(tab->path);
  job->legacy = legacy;
  job->cancel = g_object_ref(v->cancel);
  v->goto_line = line;
  v->goto_column = column;
  v->loading = TRUE;
  folding_reset(tab); /* the folded lines may not be there any more */
  multicursor_clear(tab);
  /* The loader replaces the whole text: the old problems' marks would end up around all of it. The
   * server sends the new ones once it has the file again. */
  diagnostics_clear(tab);
  tab->problems.errors = tab->problems.warnings = 0;
  editor_view_show_problems(tab);
  if (!tab->app->editors.held)
    update_status(tab->app);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(tab->source), FALSE); /* nothing typed is lost meanwhile */
  gtk_source_file_loader_load_async(loader, G_PRIORITY_DEFAULT, v->cancel, NULL, NULL, NULL, on_loaded, job);
  g_object_unref(file);
}

void editor_reload(Tab *tab)
{
  if (tab->kind == TAB_EDITOR && !tab->view->loading)
    load(tab, tab->cursor.line, tab->cursor.column);
}

static void moved_on_disk(App *t, const char *from, const char *to);

/* A while after the file changed on disk: unless the change was our own save, or the editor has
 * unsaved changes (they would be lost), it is loaded again. */
static gboolean check_disk(gpointer data)
{
  Tab *tab = data;
  EditorView *v = tab->view;
  char *etag = disk_etag(tab->path);

  v->reload_id = 0;
  if (!v->loading && !v->saving && is_deleted(tab))
    moves_look(tab->app, moved_on_disk);
  if (etag && g_strcmp0(etag, v->etag) != 0 && !v->saving && !v->loading) {
    if (!tab->modified)
      load(tab, tab->cursor.line, tab->cursor.column);
    else if (!v->readonly) /* told now, not only when it is saved */
      show_conflict(tab);
  }
  g_free(etag);
  return G_SOURCE_REMOVE;
}

/* A folder with open files in it went away. */
static void check_all(App *t)
{
  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind == TAB_EDITOR && !tab->view->reload_id)
      tab->view->reload_id = g_timeout_add(0, check_disk, tab);
  }
}

static void on_file_changed(GFileMonitor *monitor G_GNUC_UNUSED, GFile *file G_GNUC_UNUSED, GFile *other G_GNUC_UNUSED,
                            GFileMonitorEvent event G_GNUC_UNUSED, Tab *tab)
{
  if (!tab->view->reload_id)
    tab->view->reload_id = g_timeout_add(RELOAD_MS, check_disk, tab);
}

/* Watches the file for changes made outside the editor (git, other programs). */
static void watch_file(Tab *tab)
{
  EditorView *v = tab->view;
  GFile *file;

  if (v->monitor)
    return;
  /* the file a symlink leads to: that is what changes */
  char *real = realpath(tab->path, NULL);
  file = g_file_new_for_path(real ? real : tab->path);
  free(real);
  v->monitor = g_file_monitor_file(file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
  if (v->monitor)
    g_signal_connect(v->monitor, "changed", G_CALLBACK(on_file_changed), tab);
  g_object_unref(file);
  moves_watch(tab->app, check_all);
}

/* Moving ------------------------------------------------------------------------------------- */

/* The name in a bar over the editor. */
static void set_bar_text(GtkWidget *bar, const char *format, const char *path)
{
  if (!bar)
    return;
  char *name = g_path_get_basename(path), **parts = g_strsplit(format, "%s", 2);
  char *text = g_strconcat(parts[0], name, parts[1], NULL);
  gtk_label_set_text(GTK_LABEL(gtk_widget_get_first_child(bar)), text);
  g_free(text);
  g_strfreev(parts);
  g_free(name);
}

/* An editor's file is at path now: the text, its undo history and what is not saved stay; everything known by
 * the file's name (the language server's document, the watch, the recovery journal, colors) starts over. */
static void editor_moved(Tab *tab, const char *path)
{
  EditorView *v = tab->view;
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  char *old = g_strdup(tab->path);

  gtk_source_completion_hide(gtk_source_view_get_completion(tab->source)); /* the old name's suggestions */
  lsp_close(tab);                                                          /* under its old name */
  diagnostics_clear(tab);
  tab->problems.errors = tab->problems.warnings = 0;
  editor_view_show_problems(tab);
  g_set_str(&tab->path, path);
  recovery_moved(tab, old);
  set_bar_text(v->conflict, _(CONFLICT_TEXT), path);
  set_bar_text(v->recovery_bar, _(RECOVERY_TEXT), path);
  if (v->monitor) {
    g_file_monitor_cancel(v->monitor);
    g_clear_object(&v->monitor);
    watch_file(tab);
  }
  socket_did_close(tab->app, old);
  g_free(old);
  if (v->loading) /* on_loaded reads it again from its new place */
    return;
  GFile *file = g_file_new_for_path(path);
  gtk_source_file_set_location(v->file, file);
  g_object_unref(file);
  char *text = buffer_start(buffer, SNIFF_BYTES);
  gtk_source_buffer_set_language(tab->buffer, editor_language(path, text));
  g_free(text);
  v->config = (IndentStyle){ -1, 0 };
  v->config_from = v->readonly ? NULL : indent_from_config(path, &v->config);
  editor_view_apply_settings(tab);
  diff_gutter_loaded(tab);
  breadcrumbs_update(tab);
  start_completion(tab);
  diagnostics_restore(tab);
  socket_did_open(tab->app, path);
}

void editors_moved(App *t, const char *from, const char *to)
{
  int n = tab_count(t);

  breakpoints_moved(t, from, to);
  for (int i = 0; i < n; i++) {
    Tab *tab = tab_nth(t, i), *old_side = tab->compare.old_side;
    char **with = old_side && old_side->compare.with ? &old_side->compare.with : &tab->compare.with;
    if (*with && files_inside(*with, from)) {
      char *path = g_strconcat(to, *with + strlen(from), NULL);
      g_free(*with);
      *with = path;
    }
    if ((tab->kind != TAB_EDITOR && tab->kind != TAB_PREVIEW) || !tab->path || !files_inside(tab->path, from))
      continue;
    char *path = g_strconcat(to, tab->path + strlen(from), NULL);
    if (tab->kind == TAB_PREVIEW)
      preview_moved(tab, path);
    else
      editor_moved(tab, path);
    update_tab_label(tab);
    g_free(path);
  }
  update_title(t);
  update_status(t);
  outline_show_tab(t);
}

/* An editor's file was moved by another program (mv in the terminal): the editor goes along, unless its file is
 * back meanwhile or the new one has a tab already. */
static void moved_on_disk(App *t, const char *from, const char *to)
{
  Tab *tab = find_tab(t, TAB_EDITOR, from);

  if (!tab || tab->view->saving || tab->view->loading || !is_deleted(tab) || find_tab(t, TAB_EDITOR, to))
    return;
  editors_moved(t, from, to);
  for (int i = 0; i < tab_count(t); i++) {
    Tab *moved = tab_nth(t, i);
    if (moved->kind != TAB_EDITOR || strcmp(moved->path, to) != 0)
      continue;
    set_deleted(moved, FALSE);
    if (moved->modified)
      schedule_autosave(moved); /* it did not write while the file was gone */
    if (!moved->view->reload_id)
      moved->view->reload_id = g_timeout_add(RELOAD_MS, check_disk, moved); /* written again since */
  }
}

/* Opening and closing ------------------------------------------------------------------------ */

Tab *open_editor(App *t, const char *path, int line, int column, gboolean readonly)
{
  Tab *tab = add_tab(t, TAB_EDITOR, editor_page(), path);

  editor_view_init(tab, readonly);
  g_signal_connect(tab->buffer, "modified-changed", G_CALLBACK(on_modified_changed), tab);
  g_signal_connect(tab->buffer, "changed", G_CALLBACK(on_changed), tab);
  g_signal_connect(tab->buffer, "mark-set", G_CALLBACK(on_mark_set), tab);
  g_signal_connect(tab->source, "map", G_CALLBACK(on_view_mapped), tab);
  load(tab, line, column);
  if (tab == current_tab(t) && !t->editors.held) { /* its switch-page came before it had a view: see on_tab_switched */
    update_status(t);
    update_title(t);
    outline_show_tab(t);
    socket_active_changed(t, tab->path);
    preview_follow_editor(t, tab);
  }
  focus_current_tab(t);
  return tab;
}

void editor_goto(Tab *tab, int line, int column)
{
  GtkTextBuffer *buffer = GTK_TEXT_BUFFER(tab->buffer);
  GtkTextIter iter;

  if (tab->view->loading) { /* once it is loaded */
    tab->view->goto_line = line;
    tab->view->goto_column = column;
    return;
  }
  gtk_text_buffer_get_iter_at_line(buffer, &iter, MAX(line, 1) - 1);
  if (column > 1) {
    int length = gtk_text_iter_get_chars_in_line(&iter);
    gtk_text_iter_set_line_offset(&iter, MIN(column - 1, MAX(length - 1, 0)));
  }
  gtk_text_buffer_place_cursor(buffer, &iter);
  if (!tab->view->scroll_id) /* once laid out */
    tab->view->scroll_id = g_idle_add(scroll_to_cursor, tab);
  update_position(tab);
}

/* Files t-code shows rather than edits: an image in a preview tab; documents, archives, audio, video
 * and fonts in the desktop's app for them (a missing one in none). TRUE when path was one of them. */
static gboolean open_other(App *t, const char *path)
{
  /* clang-format off */
  static const char *const outside[] = {
    ".pdf", ".epub", ".djvu", ".xps", ".odt", ".ods", ".odp", ".odg", ".doc", ".docx", ".xls", ".xlsx",
    ".ppt", ".pptx", ".rtf",
    ".zip", ".tar", ".gz", ".tgz", ".bz2", ".tbz2", ".xz", ".txz", ".zst", ".7z", ".rar", ".deb", ".rpm",
    ".jar", ".iso",
    ".mp3", ".wav", ".ogg", ".oga", ".flac", ".m4a", ".aac", ".opus",
    ".mp4", ".mkv", ".webm", ".avi", ".mov", ".m4v", ".ogv",
    ".ttf", ".otf", ".woff", ".woff2",
    NULL,
  };
  /* clang-format on */
  const char *ext = strrchr(path, '.');

  if (is_image(path)) {
    open_preview(t, path);
    return TRUE;
  }
  for (int i = 0; ext && outside[i]; i++)
    if (g_ascii_strcasecmp(ext, outside[i]) == 0) {
      if (!g_file_test(path, G_FILE_TEST_EXISTS))
        return TRUE; /* nothing to show, and no app (or portal) to start */
      GFile *file = g_file_new_for_path(path);
      GtkFileLauncher *launcher = gtk_file_launcher_new(file);
      gtk_file_launcher_launch(launcher, t->window, NULL, NULL, NULL);
      g_object_unref(launcher);
      g_object_unref(file);
      return TRUE;
    }
  return FALSE;
}

Tab *editor_of_file(App *t, const char *path)
{
  Tab *found = find_tab(t, TAB_EDITOR, path);
  char *real = found ? NULL : realpath(path, NULL);
  int n = tab_count(t);

  for (int i = 0; real && !found && i < n; i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind != TAB_EDITOR || !tab->path || tab->compare.with || (tab->view && tab->view->readonly))
      continue;
    char *other = realpath(tab->path, NULL);
    if (other && strcmp(other, real) == 0)
      found = tab;
    free(other);
  }
  free(real);
  return found;
}

/* An open file is not opened twice: its tab is shown and its cursor moved. */
void open_file_at(App *t, const char *path, int line, int column)
{
  Tab *existing = editor_of_file(t, path);

  if (open_other(t, path))
    return;
  if (!existing) { /* a library's source a language server gave (jdt://): only to read */
    open_editor(t, path, line, column, lsp_is_alias(path));
    return;
  }
  select_tab(existing);
  if (line > 0)
    editor_goto(existing, line, column);
}

void open_file(App *t, const char *path)
{
  Tab *existing = find_tab(t, is_image(path) ? TAB_PREVIEW : TAB_EDITOR, path);

  if (existing)
    keep_tab(existing); /* opened on purpose: no longer temporary */
  if (open_other(t, path))
    return;
  open_file_at(t, path, 0, 0);
}

void open_file_temporary(App *t, const char *path)
{
  GtkNotebook *group = t->editors.active;
  gboolean image = is_image(path); /* shown in a preview tab, temporary as well */
  Tab *existing = image ? find_tab(t, TAB_PREVIEW, path) : editor_of_file(t, path), *old = temporary_tab(t, group),
      *tab;
  int position = -1;

  if (existing) {
    select_tab(existing);
    return;
  }
  if (!image && open_other(t, path))
    return;
  if (old) { /* replaced, in its place */
    position = tab_position(old);
    remove_tab(old);           /* temporary tabs have nothing unsaved: an edit keeps them */
    t->editors.active = group; /* removing it focused another tab, maybe in the other group */
  }
  if (image) {
    open_preview(t, path);
    tab = current_tab(t);
  } else {
    tab = open_editor(t, path, 0, 0, FALSE);
  }
  tab->temporary = TRUE;
  update_tab_label(tab);
  if (position >= 0)
    set_tab_position(tab, position);
}

void open_to_side(App *t, const char *path)
{
  Tab *existing = editor_of_file(t, path);
  GtkNotebook *side = side_group(t);

  if (open_other(t, path))
    return;
  if (existing) {
    move_tab(existing, side);
    select_tab(existing);
  } else {
    open_file(t, path);
  }
}

void open_recovered(App *t)
{
  if (t->project.files_only || strcmp(t->project.root, g_get_home_dir()) == 0)
    return;
  GPtrArray *files = recovery_waiting(t->project.root);
  Tab *current = current_tab(t);
  guint opened = 0;

  for (guint i = 0; i < files->len && opened < MAX_RECOVERED; i++) {
    const char *path = g_ptr_array_index(files, i);
    if (find_tab(t, TAB_EDITOR, path)) /* offered there already */
      continue;
    open_file(t, path);
    opened++;
  }
  if (opened) {
    if (current)
      select_tab(current);
    char *text = g_strdup_printf(
        i18n_plural("%u more file with unsaved changes from last time: see the bar in its tab",
                    "%u more files with unsaved changes from last time: see the bar in their tabs", opened),
        opened);
    status_say(t, text);
    g_message("%u more %s with unsaved changes from last time", opened, opened == 1 ? "file" : "files");
    g_free(text);
  }
  g_ptr_array_unref(files);
}

/* The tab being closed, for as long as it is there (the user may switch projects meanwhile). */
typedef struct {
  GtkWidget *page;
} Closing;

static void closing_free(Closing *c)
{
  if (c->page)
    g_object_remove_weak_pointer(G_OBJECT(c->page), (gpointer *)&c->page);
  g_free(c);
}

/* Saved for closing: the tab goes (it stays when the save failed). */
static void close_after_save(gpointer data, gboolean ok)
{
  Closing *c = data;

  if (ok && c->page)
    remove_tab(tab_of(c->page));
  closing_free(c);
}

/* The answer to "Save changes?": 0 Cancel, 1 Don't Save, 2 Save. */
static void on_close_answer(GObject *dialog, GAsyncResult *result, gpointer data)
{
  Closing *c = data;
  int answer = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(dialog), result, NULL);

  if (c->page && answer == 2) {
    save_then(tab_of(c->page), close_after_save, c);
    return;
  }
  if (c->page && answer == 1) {
    recovery_forget(tab_of(c->page)); /* the changes are thrown away on purpose */
    remove_tab(tab_of(c->page));
  }
  closing_free(c);
}

void quit_editor(Tab *tab)
{
  if (!tab->modified || tab->view->readonly) {
    remove_tab(tab);
    return;
  }

  char *name = g_path_get_basename(tab->path);
  GtkAlertDialog *dialog = gtk_alert_dialog_new(_("Save the changes to %s?"), name);
  const char *buttons[] = { _("Cancel"), _("Don't Save"), _("Save"), NULL };
  Closing *c = g_new0(Closing, 1);

  c->page = tab->page;
  g_object_add_weak_pointer(G_OBJECT(c->page), (gpointer *)&c->page);
  gtk_alert_dialog_set_detail(dialog, _("Your changes are lost if you don't save them."));
  gtk_alert_dialog_set_buttons(dialog, buttons);
  gtk_alert_dialog_set_cancel_button(dialog, 0);
  gtk_alert_dialog_set_default_button(dialog, 2);
  gtk_alert_dialog_choose(dialog, tab_window(tab), NULL, on_close_answer, c);
  g_object_unref(dialog);
  g_free(name);
}

/* Turns code coloring off or on in every open editor; new ones start the same way. */
/* Line numbers from the cursor's line, or absolute ones again (Ctrl+Alt+L). */
void toggle_relative_numbers(App *t)
{
  int n = tab_count(t);

  t->settings.relative_numbers = !t->settings.relative_numbers;
  session_save_settings(t);
  for (int i = 0; i < n; i++)
    if (tab_nth(t, i)->kind == TAB_EDITOR)
      editor_view_apply_settings(tab_nth(t, i));
}

void toggle_syntax(App *t)
{
  int n = tab_count(t);

  t->settings.plain = !t->settings.plain;
  session_save_settings(t);
  for (int i = 0; i < n; i++)
    if (tab_nth(t, i)->kind == TAB_EDITOR)
      editor_view_apply_settings(tab_nth(t, i));
}
