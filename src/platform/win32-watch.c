/*
 * Watching a project's files on Windows (win32_file_monitor() in win32.h). GIO opens every folder it watches,
 * and Windows moves, renames or deletes no folder while one inside it is open: a folder with an open file deep
 * in it could not be renamed, in the Files panel or by any other program. Here one handle, on the project's
 * own folder, watches all that is in it.
 */
#include <glib.h>
#ifdef G_OS_WIN32

#include "platform/win32.h"

#include <string.h>
#include <windows.h>

#define FILTER                                                                                                         \
  (FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE)

typedef struct {
  DWORD action; /* 0: changes were lost, any file may be another one now */
  char *path;
} Event;

/* The handle on a folder and the thread that reads what it tells. */
typedef struct {
  char *root; /* long names, '/', none at the end */
  HANDLE dir, stop;
  OVERLAPPED io;
  _Alignas(DWORD) guint8 buf[64 * 1024 - 8]; /* a network drive takes no more */
  GMutex lock;
  GArray *events;     /* read, not told yet (under lock) */
  gboolean scheduled; /* an idle callback will take them (under lock) */
  gint dead;          /* the folder is gone: it tells nothing more */
  char *renamed;      /* the old name, until the new one comes right after it */
} Watch;

/* On the main thread: the watch of the current project, and every monitor by its path (key_of). */
static Watch *current;
static GHashTable *monitors;

static void event_clear(gpointer event)
{
  g_free(((Event *)event)->path);
}

static void watch_clear(gpointer data)
{
  Watch *w = data;

  CloseHandle(w->dir);
  CloseHandle(w->stop);
  CloseHandle(w->io.hEvent);
  g_array_unref(w->events);
  g_mutex_clear(&w->lock);
  g_free(w->renamed);
  g_free(w->root);
}

static void watch_unref(gpointer w)
{
  g_atomic_rc_box_release_full(w, watch_clear);
}

/* A path as the table has it: Windows' names are the same in any case. */
static char *key_of(const char *path)
{
  return g_utf8_strdown(path, -1);
}

/* The monitor ---------------------------------------------------------------------------------- */

typedef struct {
  GFileMonitor parent;
  GFile *file;
  char *key; /* NULL once cancelled */
  gboolean folder;
} Win32Monitor;
typedef GFileMonitorClass Win32MonitorClass;

static GType win32_monitor_get_type(void);
G_DEFINE_FINAL_TYPE(Win32Monitor, win32_monitor, G_TYPE_FILE_MONITOR)

static gboolean monitor_cancel(GFileMonitor *monitor)
{
  Win32Monitor *m = (Win32Monitor *)monitor;
  GPtrArray *same = m->key ? g_hash_table_lookup(monitors, m->key) : NULL;

  if (same) {
    g_ptr_array_remove(same, m);
    if (same->len == 0)
      g_hash_table_remove(monitors, m->key);
  }
  g_clear_pointer(&m->key, g_free);
  return TRUE;
}

static void monitor_finalize(GObject *object)
{
  Win32Monitor *m = (Win32Monitor *)object;

  g_clear_object(&m->file);
  G_OBJECT_CLASS(win32_monitor_parent_class)->finalize(object); /* its dispose cancelled it */
}

static void win32_monitor_class_init(Win32MonitorClass *klass)
{
  G_OBJECT_CLASS(klass)->finalize = monitor_finalize;
  klass->cancel = monitor_cancel;
}

static void win32_monitor_init(Win32Monitor *m G_GNUC_UNUSED)
{
}

/* Telling them --------------------------------------------------------------------------------- */

/* The monitors at path (references: what one does may end another), NULL without any. */
static GPtrArray *monitors_at(const char *path)
{
  char *key = key_of(path);
  GPtrArray *at = g_hash_table_lookup(monitors, key), *copy = NULL;

  g_free(key);
  if (at) {
    copy = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < at->len; i++)
      g_ptr_array_add(copy, g_object_ref(at->pdata[i]));
  }
  return copy;
}

/* What happened to path (other: its new name), to those that watch it (folder: the folder it is in). */
static void tell(const char *path, const char *other, GFileMonitorEvent event, gboolean folder)
{
  char *at = folder ? g_path_get_dirname(path) : g_strdup(path);
  GPtrArray *list = monitors_at(at);

  for (guint i = 0; list && i < list->len; i++) {
    Win32Monitor *m = list->pdata[i];
    if (folder && !m->folder)
      continue;
    GFile *file = folder ? g_file_new_for_path(path) : g_object_ref(m->file);
    GFile *to = other ? g_file_new_for_path(other) : NULL;
    g_file_monitor_emit_event(G_FILE_MONITOR(m), file, to, event);
    if (event == G_FILE_MONITOR_EVENT_CHANGED)
      g_file_monitor_emit_event(G_FILE_MONITOR(m), file, NULL, G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT);
    g_object_unref(file);
    g_clear_object(&to);
  }
  g_clear_pointer(&list, g_ptr_array_unref);
  g_free(at);
}

static void tell_both(const char *path, const char *other, GFileMonitorEvent event)
{
  tell(path, other, event, TRUE);
  tell(path, other, event, FALSE);
}

/* Changes were lost (more at once than fit): every monitor looks again. */
static void tell_all(void)
{
  GPtrArray *all = g_ptr_array_new_with_free_func(g_object_unref);
  GHashTableIter iter;
  gpointer list;

  g_hash_table_iter_init(&iter, monitors);
  while (g_hash_table_iter_next(&iter, NULL, &list))
    for (guint i = 0; i < ((GPtrArray *)list)->len; i++)
      g_ptr_array_add(all, g_object_ref(((GPtrArray *)list)->pdata[i]));
  for (guint i = 0; i < all->len; i++) {
    Win32Monitor *m = all->pdata[i];
    g_file_monitor_emit_event(G_FILE_MONITOR(m), m->file, NULL,
                              m->folder ? G_FILE_MONITOR_EVENT_CREATED : G_FILE_MONITOR_EVENT_CHANGED);
  }
  g_ptr_array_unref(all);
}

static void tell_event(Watch *w, const Event *e)
{
  switch (e->action) {
    case FILE_ACTION_ADDED: tell_both(e->path, NULL, G_FILE_MONITOR_EVENT_CREATED); break;
    case FILE_ACTION_REMOVED: tell_both(e->path, NULL, G_FILE_MONITOR_EVENT_DELETED); break;
    case FILE_ACTION_MODIFIED: tell_both(e->path, NULL, G_FILE_MONITOR_EVENT_CHANGED); break;
    case FILE_ACTION_RENAMED_OLD_NAME: g_set_str(&w->renamed, e->path); break;
    case FILE_ACTION_RENAMED_NEW_NAME:
      if (w->renamed) {
        tell_both(w->renamed, e->path, G_FILE_MONITOR_EVENT_RENAMED);
        tell(e->path, NULL, G_FILE_MONITOR_EVENT_CREATED, FALSE); /* a file written beside it, then put in its place */
      } else {
        tell_both(e->path, NULL, G_FILE_MONITOR_EVENT_CREATED);
      }
      g_clear_pointer(&w->renamed, g_free);
      break;
    default: tell_all();
  }
}

static gboolean deliver(gpointer data)
{
  Watch *w = data;

  g_mutex_lock(&w->lock);
  GArray *events = w->events;
  w->events = g_array_new(FALSE, FALSE, sizeof(Event));
  g_array_set_clear_func(w->events, event_clear);
  w->scheduled = FALSE;
  g_mutex_unlock(&w->lock);
  for (guint i = 0; i < events->len && w == current; i++)
    tell_event(w, &g_array_index(events, Event, i));
  g_array_unref(events);
  return G_SOURCE_REMOVE;
}

/* Reading -------------------------------------------------------------------------------------- */

static gboolean ask(Watch *w)
{
  ResetEvent(w->io.hEvent);
  return ReadDirectoryChangesW(w->dir, w->buf, sizeof w->buf, TRUE, FILTER, NULL, &w->io, NULL);
}

/* The size bytes in buf (0: they did not fit) go to the main loop. */
static void push(Watch *w, DWORD size)
{
  g_mutex_lock(&w->lock);
  if (size == 0)
    g_array_append_val(w->events, ((Event){ 0 }));
  for (DWORD at = 0; size > 0;) {
    const FILE_NOTIFY_INFORMATION *info = (const void *)(w->buf + at);
    char *name = g_utf16_to_utf8((const gunichar2 *)info->FileName, info->FileNameLength / 2, NULL, NULL, NULL);
    if (name) {
      Event e = { info->Action, g_strconcat(w->root, "/", g_strdelimit(name, "\\", '/'), NULL) };
      if (strchr(name, '~') && e.action != FILE_ACTION_REMOVED) { /* maybe its 8.3 name */
        char *full = win32_long_path(e.path);
        g_free(e.path);
        e.path = full;
      }
      g_array_append_val(w->events, e);
    }
    g_free(name);
    if (!info->NextEntryOffset)
      break;
    at += info->NextEntryOffset;
  }
  if (!w->scheduled) {
    w->scheduled = TRUE;
    g_idle_add_full(G_PRIORITY_DEFAULT, deliver, g_atomic_rc_box_acquire(w), watch_unref);
  }
  g_mutex_unlock(&w->lock);
}

static gpointer read_changes(gpointer data)
{
  Watch *w = data;
  HANDLE wait[] = { w->stop, w->io.hEvent };
  DWORD size;
  gboolean asked = ask(w);

  while (asked && WaitForMultipleObjects(2, wait, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
    asked = FALSE; /* answered */
    if (!GetOverlappedResult(w->dir, &w->io, &size, FALSE)) {
      if (GetLastError() != ERROR_NOTIFY_ENUM_DIR)
        break;
      size = 0;
    }
    push(w, size);
    asked = ask(w);
  }
  if (asked) { /* stopped: Windows writes to buf until it is told */
    CancelIoEx(w->dir, &w->io);
    GetOverlappedResult(w->dir, &w->io, &size, TRUE);
  }
  g_atomic_int_set(&w->dead, TRUE);
  watch_unref(w);
  return NULL;
}

void win32_watch_project(const char *root)
{
  char *path = root ? win32_long_path(root) : NULL, *home = win32_long_path(g_get_home_dir());
  gsize n = path ? strlen(path) : 0, h = strlen(home);

  if (path && path[n - 1] == '/')
    path[--n] = '\0';
  /* A drive or the home folder: every program writes there all the time. GIO watches the few folders shown. */
  if (n < 3 || (h >= n && g_ascii_strncasecmp(home, path, n) == 0 && (home[n] == '/' || !home[n])))
    g_clear_pointer(&path, g_free);
  g_free(home);
  if (!monitors)
    monitors = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
  if (current && path && strcmp(current->root, path) == 0 && !g_atomic_int_get(&current->dead)) {
    g_free(path);
    return;
  }
  if (current) {
    SetEvent(current->stop);
    g_clear_pointer(&current, watch_unref);
  }
  gunichar2 *wide = path ? g_utf8_to_utf16(path, -1, NULL, NULL, NULL) : NULL;
  HANDLE dir = wide ? CreateFileW(wide, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL)
                    : INVALID_HANDLE_VALUE;
  g_free(wide);
  if (dir == INVALID_HANDLE_VALUE) {
    g_free(path);
    return;
  }
  current = g_atomic_rc_box_new0(Watch);
  current->root = path;
  current->dir = dir;
  current->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
  current->io.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  current->events = g_array_new(FALSE, FALSE, sizeof(Event));
  g_array_set_clear_func(current->events, event_clear);
  g_mutex_init(&current->lock);
  g_thread_unref(g_thread_new("t-code-watch", read_changes, g_atomic_rc_box_acquire(current)));
}

/* Whether a folder on the way from root to path is a link: what is behind it is elsewhere, and the watch does
 * not see it. */
static gboolean through_link(const char *root, const char *path)
{
  char *part = g_strdup(path);
  gboolean link = FALSE;

  for (char *end = part + strlen(part); !link && end > part + strlen(root); end = strrchr(part, '/')) {
    *end = '\0';
    gunichar2 *wide = g_utf8_to_utf16(part, -1, NULL, NULL, NULL);
    WIN32_FIND_DATAW found;
    HANDLE h = wide ? FindFirstFileW(wide, &found) : INVALID_HANDLE_VALUE;
    if (h != INVALID_HANDLE_VALUE) {
      link = (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
             (found.dwReserved0 == IO_REPARSE_TAG_SYMLINK || found.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
      FindClose(h);
    }
    g_free(wide);
  }
  g_free(part);
  return link;
}

GFileMonitor *win32_file_monitor(GFile *file, GFileMonitorFlags flags, gboolean folder, GError **error)
{
  char *given = current && !g_atomic_int_get(&current->dead) ? g_file_get_path(file) : NULL;
  char *path = given ? win32_long_path(given) : NULL;
  gsize n = current ? strlen(current->root) : 0;
  gboolean ours = path && g_ascii_strncasecmp(path, current->root, n) == 0 && (path[n] == '/' || !path[n]) &&
                  !through_link(current->root, path);
  Win32Monitor *m = NULL;

  if (ours) {
    m = g_object_new(win32_monitor_get_type(), NULL);
    m->file = g_object_ref(file);
    m->key = key_of(path);
    m->folder = folder;
    GPtrArray *same = g_hash_table_lookup(monitors, m->key);
    if (!same) {
      same = g_ptr_array_new();
      g_hash_table_insert(monitors, g_strdup(m->key), same);
    }
    g_ptr_array_add(same, m);
  }
  g_free(path);
  g_free(given);
  if (m)
    return G_FILE_MONITOR(m);
  return folder ? (g_file_monitor_directory)(file, flags, NULL, error)
                : (g_file_monitor_file)(file, flags, NULL, error);
}

#endif /* G_OS_WIN32 */
