/*
 * Following moved files (see moves.h). A move keeps a file's id (its inode) and its time of change. The
 * time matters: file systems give a deleted file's id to the next new one.
 */
#include "editor/moves.h"

#include "editor/editorview.h"
#include "editor/tabs.h"
#include "files/fileops.h"

#include <string.h>

#define MAX_LOOKED 200000 /* files and folders looked at for one search */
#define GONE_MS 200       /* a burst of changes is looked at once */
#define ATTRIBUTES                                                                                                     \
  G_FILE_ATTRIBUTE_STANDARD_NAME "," G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_ID_FILE                       \
                                 "," G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC            \
                                 "," G_FILE_ATTRIBUTE_UNIX_NLINK

typedef struct {
  GHashTable *wanted; /* mark → the path it had */
  GHashTable *found;  /* the path it had → where it is now */
  GQueue folders;     /* still to be read, the nearest to the top first */
  GHashTable *flat;   /* folders outside the project: only they themselves are read */
  App *t;
  void (*tell)(App *t, const char *from, const char *to);
} Search;

static gboolean searching, search_again;

static char *mark_of(GFileInfo *info)
{
  const char *id = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE);

  if (!id || g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY ||
      g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_NLINK) > 1)
    return NULL;
  return g_strdup_printf("%s %" G_GUINT64_FORMAT ".%06u", id,
                         g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED),
                         g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC));
}

char *moves_mark(const char *path)
{
  GFile *file = g_file_new_for_path(path);
  GFileInfo *info = g_file_query_info(file, ATTRIBUTES, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
  char *mark = info ? mark_of(info) : NULL;

  g_clear_object(&info);
  g_object_unref(file);
  return mark;
}

/* Looking ------------------------------------------------------------------------------------- */

static void search_free(gpointer data)
{
  Search *s = data;

  g_hash_table_destroy(s->wanted);
  g_hash_table_destroy(s->found);
  g_hash_table_destroy(s->flat);
  g_queue_clear_full(&s->folders, g_free);
  g_free(s);
}

/* A folder's files are compared, its folders queued (linked ones are not: a link to a parent never ends). */
static void read_folder(Search *s, const char *folder, guint *looked)
{
  gboolean deep = !g_hash_table_contains(s->flat, folder);
  GFile *dir = g_file_new_for_path(folder);
  GFileEnumerator *entries =
      g_file_enumerate_children(dir, ATTRIBUTES, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
  GFileInfo *info;

  while (entries && *looked < MAX_LOOKED && (info = g_file_enumerator_next_file(entries, NULL, NULL))) {
    const char *name = g_file_info_get_name(info);
    char *path = g_build_filename(folder, name, NULL), *mark = mark_of(info);
    const char *from = mark ? g_hash_table_lookup(s->wanted, mark) : NULL;
    ++*looked;
    if (from && strcmp(from, path) != 0)
      g_hash_table_insert(s->found, g_strdup(from), g_strdup(path));
    if (deep && g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY && strcmp(name, ".git") != 0 &&
        strcmp(name, ".hg") != 0 && strcmp(name, ".svn") != 0)
      g_queue_push_tail(&s->folders, g_steal_pointer(&path));
    g_free(path);
    g_free(mark);
    g_object_unref(info);
  }
  g_clear_object(&entries);
  g_object_unref(dir);
}

static void search_thread(GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel G_GNUC_UNUSED)
{
  Search *s = data;
  guint looked = 0;
  char *folder;

  while (looked < MAX_LOOKED && g_hash_table_size(s->found) < g_hash_table_size(s->wanted) &&
         (folder = g_queue_pop_head(&s->folders))) {
    read_folder(s, folder, &looked);
    g_free(folder);
  }
  g_task_return_boolean(task, TRUE);
}

static void on_searched(GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data G_GNUC_UNUSED)
{
  Search *s = g_task_get_task_data(G_TASK(result));
  GHashTableIter iter;
  gpointer from, to;

  searching = FALSE;
  if (s->t->closing)
    return;
  g_hash_table_iter_init(&iter, s->found);
  while (g_hash_table_iter_next(&iter, &from, &to))
    s->tell(s->t, from, to);
  if (search_again)
    moves_look(s->t, s->tell);
}

/* Whether the file is in the project, whose folders are searched; around any other only its own folder is. */
static gboolean in_project(App *t, const char *path)
{
  return t->project.root && !t->project.files_only && files_inside(path, t->project.root);
}

void moves_look(App *t, void (*found)(App *t, const char *from, const char *to))
{
  search_again = searching; /* the one running does not know the files gone since */
  if (searching)
    return;
  Search *s = g_new0(Search, 1);
  s->wanted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  s->found = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  s->flat = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  s->t = t;
  s->tell = found;
  gboolean project = FALSE;
  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind != TAB_EDITOR || !tab->view->deleted || !tab->view->mark)
      continue;
    g_hash_table_insert(s->wanted, g_strdup(tab->view->mark), g_strdup(tab->path));
    if (in_project(t, tab->path)) {
      project = TRUE;
      continue;
    }
    char *folder = g_path_get_dirname(tab->path);
    if (!g_hash_table_contains(s->flat, folder)) {
      g_queue_push_tail(&s->folders, g_strdup(folder));
      g_hash_table_add(s->flat, g_strdup(folder));
    }
    g_free(folder);
  }
  if (project)
    g_queue_push_tail(&s->folders, g_strdup(t->project.root));
  if (g_hash_table_size(s->wanted) == 0) {
    search_free(s);
    return;
  }
  searching = TRUE;
  GTask *task = g_task_new(NULL, NULL, on_searched, NULL);
  g_task_set_task_data(task, s, search_free);
  g_task_run_in_thread(task, search_thread);
  g_object_unref(task);
}

/* Watching the folders ------------------------------------------------------------------------ */

static GHashTable *folders; /* path → its GFileMonitor */
static guint gone_id;
static void (*gone_func)(App *t);

static gboolean tell_gone(gpointer data)
{
  App *t = data;

  gone_id = 0;
  if (!t->closing)
    gone_func(t);
  return G_SOURCE_REMOVE;
}

static void on_folder_changed(GFileMonitor *monitor G_GNUC_UNUSED, GFile *file G_GNUC_UNUSED,
                              GFile *other G_GNUC_UNUSED, GFileMonitorEvent event, App *t)
{
  if (event != G_FILE_MONITOR_EVENT_DELETED && event != G_FILE_MONITOR_EVENT_RENAMED &&
      event != G_FILE_MONITOR_EVENT_MOVED_OUT)
    return;
  if (!gone_id)
    gone_id = g_timeout_add(GONE_MS, tell_gone, t);
}

static void monitor_free(gpointer monitor)
{
  g_file_monitor_cancel(monitor);
  g_object_unref(monitor);
}

void moves_watch(App *t, void (*gone)(App *t))
{
  GHashTable *before = folders;

  gone_func = gone;
  folders = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, monitor_free);
  for (int i = 0; i < tab_count(t); i++) {
    Tab *tab = tab_nth(t, i);
    if (tab->kind != TAB_EDITOR || !tab->path || !in_project(t, tab->path))
      continue;
    char *folder = g_path_get_dirname(tab->path);
    while (strcmp(folder, t->project.root) != 0 && files_inside(folder, t->project.root) &&
           !g_hash_table_contains(folders, folder)) {
      gpointer key, monitor = NULL;
      if (before && g_hash_table_steal_extended(before, folder, &key, &monitor)) {
        g_free(key);
      } else {
        GFile *file = g_file_new_for_path(folder);
        monitor = g_file_monitor_file(file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
        g_object_unref(file);
        if (monitor)
          g_signal_connect(monitor, "changed", G_CALLBACK(on_folder_changed), t);
      }
      char *parent = g_path_get_dirname(folder);
      if (monitor)
        g_hash_table_insert(folders, g_steal_pointer(&folder), monitor);
      g_free(folder);
      folder = parent;
    }
    g_free(folder);
  }
  g_clear_pointer(&before, g_hash_table_destroy);
}
