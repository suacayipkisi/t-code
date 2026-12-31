/*
 * Crash Recovery: journals unsaved editor buffers and recovers them after a crash.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE /* kill */
#endif
#include "editor/recovery.h"

#include "application/i18n.h"
#include "application/identity.h"
#include "editor/editor.h"
#include "editor/editorview.h"
#include "editor/tabs.h"
#include "window/statusbar.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RECOVERY_DEBOUNCE_MS 1500
#define JOURNAL_MARK "TCODE_RECOVERY_V1 "

static char *recovery_dir(void)
{
  char *dir = g_build_filename(g_get_user_cache_dir(), TCODE_NAME, "recovery", NULL);
  g_mkdir_with_parents(dir, 0700);
  return dir;
}

static char *journal_path_for(const char *path)
{
  if (!path || !*path)
    return NULL;
  char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA1, path, -1);
  char *dir = recovery_dir();
  char *journal = g_build_filename(dir, hash, NULL);
  g_free(dir);
  g_free(hash);
  return journal;
}

void recovery_discard_snapshot(const char *path)
{
  char *journal = journal_path_for(path);
  if (journal) {
    if (g_file_test(journal, G_FILE_TEST_EXISTS))
      g_unlink(journal);
    g_free(journal);
  }
}

void recovery_save_snapshot(Tab *tab)
{
  if (!tab || tab->kind != TAB_EDITOR || !tab->path || !tab->buffer || !tab->modified)
    return;
  if (!tab->view || tab->view->readonly || tab->view->loading)
    return;
  /* The bar still offers the last session's journal: writing this one over it would lose it. */
  if (tab->view->recovery_bar && gtk_widget_get_visible(tab->view->recovery_bar))
    return;

  char *journal = journal_path_for(tab->path);
  if (!journal)
    return;

  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  char *text = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  if (!text) {
    g_free(journal);
    return;
  }

  /* Header: TCODE_RECOVERY_V1 <timestamp> <path>\t<pid>\n (older ones have no pid) */
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;
  char *shown = g_strescape(tab->path, NULL); /* one line, whatever the name holds */
  char *content = g_strdup_printf(JOURNAL_MARK "%" G_GINT64_FORMAT " %s\t%d\n%s", now, shown, (int)getpid(), text);
  g_free(shown);

  /* Replaced in one step (never half written), without waiting for the disk (fsync): this runs on the
   * UI thread every time typing rests, and a journal is for t-code ending badly, which the kernel
   * outlives. */
  GError *error = NULL;
  if (g_file_set_contents_full(journal, content, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error)) {
    tab->view->journaled = TRUE;
  } else {
    g_warning("cannot save recovery journal %s: %s", journal, error->message);
    g_clear_error(&error);
  }

  g_free(content);
  g_free(text);
  g_free(journal);
}

static gboolean on_snapshot_timer(gpointer data)
{
  Tab *tab = data;
  if (!tab || !tab->view)
    return G_SOURCE_REMOVE;
  tab->view->recovery_id = 0;
  if (tab->modified)
    recovery_save_snapshot(tab);
  return G_SOURCE_REMOVE;
}

void recovery_schedule_snapshot(Tab *tab)
{
  if (!tab || !tab->view || !tab->modified)
    return;
  /* Typing without a rest is journaled too; a big file waits for one, so writing it never gets in the way. */
  if (tab->view->recovery_id && !tab->view->large)
    return;
  g_clear_handle_id(&tab->view->recovery_id, g_source_remove);
  tab->view->recovery_id = g_timeout_add(RECOVERY_DEBOUNCE_MS, on_snapshot_timer, tab);
}

void recovery_forget(Tab *tab)
{
  if (!tab || tab->kind != TAB_EDITOR || !tab->view)
    return;
  g_clear_handle_id(&tab->view->recovery_id, g_source_remove);
  if (tab->view->journaled) {
    recovery_discard_snapshot(tab->path);
    tab->view->journaled = FALSE;
  }
}

void recovery_save_all(App *t)
{
  int n = tab_count(t);

  for (int i = 0; i < n; i++)
    recovery_save_snapshot(tab_nth(t, i));
}

void recovery_moved(Tab *tab, const char *old)
{
  char *from = journal_path_for(old), *to = journal_path_for(tab->path), *raw = NULL;

  /* The header names the file: it is written again, with the same time and text. */
  char *body = from && g_file_get_contents(from, &raw, NULL, NULL) ? strpbrk(raw, "\t\n") : NULL;
  if (body && g_str_has_prefix(raw, JOURNAL_MARK)) {
    char *shown = g_strescape(tab->path, NULL);
    char *content = g_strdup_printf(JOURNAL_MARK "%" G_GINT64_FORMAT " %s%s",
                                    g_ascii_strtoll(raw + strlen(JOURNAL_MARK), NULL, 10), shown, body);
    if (g_file_set_contents_full(to, content, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL))
      g_unlink(from);
    g_free(content);
    g_free(shown);
  }
  g_free(raw);
  g_free(from);
  g_free(to);
}

void recovery_forget_unsaved(App *t)
{
  int n = tab_count(t);

  for (int i = 0; i < n; i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind == TAB_EDITOR && tab->modified)
      recovery_forget(tab);
  }
}

static char *read_journal_content(const char *journal, gint64 *out_time)
{
  char *raw = NULL;
  if (!g_file_get_contents(journal, &raw, NULL, NULL) || !raw)
    return NULL;

  if (!g_str_has_prefix(raw, JOURNAL_MARK)) {
    g_free(raw);
    return NULL;
  }

  char *line_end = strchr(raw, '\n');
  if (!line_end) {
    g_free(raw);
    return NULL;
  }

  if (out_time) {
    char *p = raw + strlen(JOURNAL_MARK);
    *out_time = g_ascii_strtoll(p, NULL, 10);
  }

  char *body = g_strdup(line_end + 1);
  g_free(raw);
  return body;
}

/* The file the journal is for (g_free), or NULL when its header is damaged. */
static char *journal_file(const char *raw)
{
  if (!g_str_has_prefix(raw, JOURNAL_MARK))
    return NULL;
  const char *path = strchr(raw + strlen(JOURNAL_MARK), ' '), *end = path ? strpbrk(path, "\t\n") : NULL;
  if (!end)
    return NULL;
  char *shown = g_strndup(path + 1, end - path - 1), *file = g_strcompress(shown);
  g_free(shown);
  return file;
}

/* Whether another t-code that still runs wrote the journal: its changes are in its own window, not lost. */
static gboolean journal_in_use(const char *raw)
{
  const char *tab = strpbrk(raw, "\t\n");
  int pid = tab && *tab == '\t' ? atoi(tab + 1) : 0;

  if (pid <= 0 || pid == getpid() || kill(pid, 0) != 0)
    return FALSE;
  char *name = g_strdup_printf(TCODE_NAME "-%d.sock", pid); /* another program may have its pid now */
  char *socket = g_build_filename(g_get_user_runtime_dir(), name, NULL);
  gboolean ours = g_file_test(socket, G_FILE_TEST_EXISTS);
  g_free(socket);
  g_free(name);
  return ours;
}

/* When path was last changed, in seconds; 0 when it is not there. */
static gint64 changed_at(const char *path)
{
  GStatBuf st;

  return g_stat(path, &st) == 0 ? (gint64)st.st_mtime : 0;
}

GPtrArray *recovery_waiting(const char *root)
{
  GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
  char *dir_path = recovery_dir();
  GDir *dir = g_dir_open(dir_path, 0, NULL);
  const char *name;
  size_t n = strlen(root);

  while (dir && (name = g_dir_read_name(dir))) {
    char *journal = g_build_filename(dir_path, name, NULL), *raw = NULL, *disk = NULL;
    char *file = g_file_get_contents(journal, &raw, NULL, NULL) ? journal_file(raw) : NULL;
    if (file && strncmp(file, root, n) == 0 && file[n] == '/' && !journal_in_use(raw)) {
      gboolean stale = changed_at(file) > g_ascii_strtoll(raw + strlen(JOURNAL_MARK), NULL, 10);
      if (!stale && g_file_get_contents(file, &disk, NULL, NULL))
        stale = strcmp(disk, strchr(raw, '\n') + 1) == 0; /* saved after all */
      if (stale)
        g_unlink(journal);
      else
        g_ptr_array_add(files, g_steal_pointer(&file));
    }
    g_free(file);
    g_free(disk);
    g_free(raw);
    g_free(journal);
  }
  if (dir)
    g_dir_close(dir);
  g_free(dir_path);
  return files;
}

static void on_restore(GtkButton *btn G_GNUC_UNUSED, gpointer data)
{
  Tab *tab = data;
  char *journal = journal_path_for(tab->path);
  if (!journal)
    return;

  gint64 stamp = 0;
  char *body = read_journal_content(journal, &stamp);
  g_free(journal);

  if (body && !g_utf8_validate(body, -1, NULL)) /* damaged: the buffer takes UTF-8 only */
    g_clear_pointer(&body, g_free);
  if (body) {
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(tab->buffer), body, -1);
    gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(tab->buffer), TRUE);
    tab->view->journaled = TRUE; /* the journal now stands for this buffer's changes */
    g_free(body);
    status_say(tab->app, _("Unsaved changes restored from recovery journal"));
  }

  if (tab->view->recovery_bar) {
    gtk_widget_set_visible(tab->view->recovery_bar, FALSE);
  }
}

static void on_discard(GtkButton *btn G_GNUC_UNUSED, gpointer data)
{
  Tab *tab = data;
  recovery_discard_snapshot(tab->path);
  if (tab->view->recovery_bar) {
    gtk_widget_set_visible(tab->view->recovery_bar, FALSE);
  }
}

static void add_bar_button(GtkWidget *bar, const char *label, GCallback clicked, gpointer data)
{
  GtkWidget *b = gtk_button_new_with_label(label);
  gtk_widget_set_focusable(b, FALSE);
  g_signal_connect(b, "clicked", clicked, data);
  gtk_box_append(GTK_BOX(bar), b);
}

void recovery_check_and_prompt(Tab *tab)
{
  if (!tab || tab->kind != TAB_EDITOR || !tab->path || !tab->view)
    return;

  char *journal = journal_path_for(tab->path);
  if (!journal || !g_file_test(journal, G_FILE_TEST_IS_REGULAR)) {
    g_free(journal);
    return;
  }

  char *raw = NULL;
  gboolean in_use = g_file_get_contents(journal, &raw, NULL, NULL) && journal_in_use(raw);
  g_free(raw);
  if (in_use) {
    g_free(journal);
    return;
  }

  gint64 journal_time = 0;
  char *recovered_text = read_journal_content(journal, &journal_time);
  g_free(journal);
  if (!recovered_text)
    return;

  /* Check disk file mtime: if disk is already newer than the recovery file, discard stale journal */
  GFile *gf = g_file_new_for_path(tab->path);
  GFileInfo *info = g_file_query_info(gf, G_FILE_ATTRIBUTE_TIME_MODIFIED, G_FILE_QUERY_INFO_NONE, NULL, NULL);
  if (info) {
    GDateTime *dt = g_file_info_get_modification_date_time(info);
    if (dt) {
      gint64 disk_time = g_date_time_to_unix(dt);
      g_date_time_unref(dt);
      if (disk_time > journal_time) {
        g_object_unref(info);
        g_object_unref(gf);
        g_free(recovered_text);
        recovery_discard_snapshot(tab->path);
        return;
      }
    }
    g_object_unref(info);
  }
  g_object_unref(gf);

  /* Saved within the journal's second, or changes typed and undone: nothing to recover. */
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(tab->buffer), &start, &end);
  char *loaded = gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, TRUE);
  gboolean same = g_strcmp0(loaded, recovered_text) == 0;
  g_free(loaded);
  g_free(recovered_text);
  if (same) {
    recovery_discard_snapshot(tab->path);
    return;
  }

  /* Build recovery banner over editor if not already built */
  if (!tab->view->recovery_bar) {
    char *name = g_path_get_basename(tab->path);
    char *msg = g_strdup_printf(_(RECOVERY_TEXT), name);
    GtkWidget *label = gtk_label_new(msg);
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(bar, "tcode-conflict");
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(bar), label);

    add_bar_button(bar, _("Restore"), G_CALLBACK(on_restore), tab);
    add_bar_button(bar, _("Discard"), G_CALLBACK(on_discard), tab);

    tab->view->recovery_bar = bar;
    gtk_box_prepend(GTK_BOX(tab->view->column), bar);
    g_free(msg);
    g_free(name);
  }
  gtk_widget_set_visible(tab->view->recovery_bar, TRUE);
}
