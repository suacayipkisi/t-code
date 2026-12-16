/*
 * The programs a build made (see programs.h).
 */
#include "project/run/programs.h"

#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <string.h>

typedef struct {
  char *path;
  gint64 modified; /* microseconds */
} Found;

static void found_free(gpointer data)
{
  Found *f = data;

  g_free(f->path);
  g_free(f);
}

/* Whether name is a program here (path its file). */
static gboolean is_program(const char *path, const char *name)
{
#ifdef G_OS_WIN32
  (void)path;
  return g_str_has_suffix(name, ".exe") || g_str_has_suffix(name, ".EXE");
#else
  return !strstr(name, ".so") && g_file_test(path, G_FILE_TEST_IS_EXECUTABLE);
#endif
}

/* The programs under dir (relative, "a/b") into found, with when they were last changed. */
static void collect(const char *top, const char *relative, GPtrArray *found)
{
  static const char *const skipped[] = { "CMakeFiles", "meson-private", "meson-info", NULL };
  char *dir_path = relative ? g_build_filename(top, relative, NULL) : g_strdup(top);
  GDir *dir = g_dir_open(dir_path, 0, NULL);
  const char *name;

  while (dir && (name = g_dir_read_name(dir))) {
    char *path = g_build_filename(dir_path, name, NULL);
    char *inner = relative ? g_strconcat(relative, "/", name, NULL) : g_strdup(name);
    if (g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
      /* as find -type f: a link is not a program of the build's */
    } else if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
      if (!g_strv_contains(skipped, name))
        collect(top, inner, found);
    } else if (g_file_test(path, G_FILE_TEST_IS_REGULAR) && is_program(path, name)) {
      GFile *file = g_file_new_for_path(path);
      GFileInfo *info = g_file_query_info(file, G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC,
                                          G_FILE_QUERY_INFO_NONE, NULL, NULL);
      GDateTime *when = info ? g_file_info_get_modification_date_time(info) : NULL;
      Found *f = g_new0(Found, 1);
      f->path = g_steal_pointer(&inner);
      f->modified = when ? g_date_time_to_unix_usec(when) : 0;
      g_ptr_array_add(found, f);
      if (when)
        g_date_time_unref(when);
      g_clear_object(&info);
      g_object_unref(file);
    }
    g_free(inner);
    g_free(path);
  }
  if (dir)
    g_dir_close(dir);
  g_free(dir_path);
}

static int newest_first(gconstpointer a, gconstpointer b)
{
  const Found *x = *(Found *const *)a, *y = *(Found *const *)b;

  return x->modified < y->modified ? 1 : x->modified > y->modified ? -1 : strcmp(x->path, y->path);
}

/* The project's name in dir's CMakeCache.txt, or NULL. */
static char *cmake_project(const char *dir)
{
  char *cache = g_build_filename(dir, "CMakeCache.txt", NULL), *text = NULL, *name = NULL;

  if (g_file_get_contents(cache, &text, NULL, NULL)) {
    const char *at = strstr(text, "\nCMAKE_PROJECT_NAME:STATIC=");
    if (at) {
      at += strlen("\nCMAKE_PROJECT_NAME:STATIC=");
      name = g_strndup(at, strcspn(at, "\r\n"));
    }
  }
  g_free(text);
  g_free(cache);
  return name;
}

/* Whether relative's file name is the project's, with ".exe" or without. */
static gboolean named(const char *relative, const char *project)
{
  const char *slash = strrchr(relative, '/'), *name = slash ? slash + 1 : relative;
  size_t n = strlen(project);

  return project && *project && strncmp(name, project, n) == 0 &&
         (name[n] == '\0' || g_ascii_strcasecmp(name + n, ".exe") == 0);
}

char *programs_find(const char *dir)
{
  GPtrArray *found = g_ptr_array_new_with_free_func(found_free);
  char *project = cmake_project(dir);
  const Found *pick = NULL;

  collect(dir, NULL, found);
  g_ptr_array_sort(found, newest_first);
  for (guint i = 0; project && !pick && i < found->len; i++)
    if (named(((Found *)found->pdata[i])->path, project))
      pick = found->pdata[i];
  for (guint i = 0; !pick && i < found->len; i++) {
    char *lower = g_ascii_strdown(((Found *)found->pdata[i])->path, -1);
    if (!strstr(lower, "test"))
      pick = found->pdata[i];
    g_free(lower);
  }
  if (!pick && found->len)
    pick = found->pdata[0];
  char *path = pick ? g_build_filename(dir, pick->path, NULL) : NULL;
  g_free(project);
  g_ptr_array_unref(found);
  return path;
}

/* The next line of in, its "\n" included (MinGW has no getline); NULL at the end. */
static char *read_line(FILE *in)
{
  GString *line = g_string_new(NULL);
  char chunk[4096];

  while (fgets(chunk, sizeof chunk, in)) {
    g_string_append(line, chunk);
    if (line->len && line->str[line->len - 1] == '\n')
      break;
  }
  if (!line->len) {
    g_string_free(line, TRUE);
    return NULL;
  }
  return g_string_free(line, FALSE);
}

char *programs_cargo(FILE *in, FILE *out)
{
  JsonParser *parser = json_parser_new();
  char *program = NULL, *line;

  while ((line = read_line(in))) {
    JsonObject *object = NULL;
    if (line[0] == '{' && json_parser_load_from_data(parser, line, -1, NULL)) {
      JsonNode *root = json_parser_get_root(parser);
      object = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
    }
    if (!object) {
      fputs(line, out); /* not one of cargo's JSON lines */
    } else {
      const char *reason = json_object_get_string_member_with_default(object, "reason", "");
      if (strcmp(reason, "compiler-message") == 0) {
        JsonNode *message = json_object_get_member(object, "message");
        JsonObject *fields = message && JSON_NODE_HOLDS_OBJECT(message) ? json_node_get_object(message) : NULL;
        const char *rendered = fields ? json_object_get_string_member_with_default(fields, "rendered", NULL) : NULL;
        if (rendered)
          fputs(rendered, out);
      } else if (strcmp(reason, "compiler-artifact") == 0) {
        JsonNode *executable = json_object_get_member(object, "executable");
        if (executable && JSON_NODE_HOLDS_VALUE(executable) && json_node_get_value_type(executable) == G_TYPE_STRING) {
          g_free(program);
          program = g_strdup(json_node_get_string(executable));
        }
      }
    }
    g_free(line);
  }
  g_object_unref(parser);
#ifdef G_OS_WIN32
  if (program) /* t-code's paths have "/" (platform/win32.h) */
    g_strdelimit(program, "\\", '/');
#endif
  return program;
}
