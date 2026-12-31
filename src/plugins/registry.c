/*
 * The plugin registry (see registry.h). Downloads go through curl in a GSubprocess (like the update
 * check: no HTTP library), archives are unpacked by tar into a fresh folder in the cache, and nothing
 * lands in the plugins folder before its tree hash matches the pin.
 */
#define _DEFAULT_SOURCE /* lstat() under -std=c23 */
#include "plugins/registry.h"

#include "application/i18n.h"
#include "application/identity.h"
#include "plugins/ed25519.h"
#include "plugins/tapi.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef G_OS_WIN32
#include <windows.h>
#endif

#define FETCH_SECONDS "20"        /* the index */
#define DOWNLOAD_SECONDS "90"     /* a plugin's archive */
#define INDEX_BYTES "10000000"    /* curl's limits: the index */
#define ARCHIVE_BYTES "100000000" /* a plugin's archive */

/* The protocols curl may use (and follow redirects to): https; file:// too for the tests' local
 * repositories ($TCODE_TESTING). */
static const char *curl_protocols(void)
{
  return g_getenv("TCODE_TESTING") ? "=https,file" : "=https";
}

void registry_entry_free(RegistryEntry *entry)
{
  if (!entry)
    return;
  g_free(entry->id);
  g_free(entry->name);
  g_free(entry->description);
  g_free(entry->provider);
  g_free(entry->version);
  g_free(entry->api);
  g_free(entry->repository);
  g_free(entry->commit);
  g_free(entry->path);
  g_free(entry->tree);
  g_free(entry->newer_version);
  g_free(entry->newer_api);
  g_free(entry->binary_url);
  g_free(entry->binary_sha256);
  g_strfreev(entry->permissions);
  g_strfreev(entry->categories);
  if (entry->needs)
    g_ptr_array_unref(entry->needs);
  g_free(entry);
}

/* What a plugin needs ----------------------------------------------------------------------------- */

void plugin_need_free(PluginNeed *need)
{
  if (!need)
    return;
  g_strfreev(need->programs);
  g_free(need->why);
  g_strfreev(need->install);
  g_free(need);
}

/* A program's name: a word, without "/" or spaces. */
static gboolean good_program(const char *name)
{
  return name && *name && !strpbrk(name, "/ \t\n");
}

/* The string a node holds, or NULL. */
static const char *node_text(JsonNode *node)
{
  return node && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING
             ? json_node_get_string(node)
             : NULL;
}

/* "program": one name or a list of them, as a NULL-terminated array; NULL when it is neither. */
static char **need_programs(JsonNode *program)
{
  GPtrArray *programs = g_ptr_array_new_with_free_func(g_free);
  gboolean good = TRUE;

  if (program && JSON_NODE_HOLDS_ARRAY(program)) {
    JsonArray *list = json_node_get_array(program);
    for (guint i = 0; good && i < json_array_get_length(list); i++) {
      const char *name = node_text(json_array_get_element(list, i));
      good = good_program(name);
      if (good)
        g_ptr_array_add(programs, g_strdup(name));
    }
  } else if (good_program(node_text(program))) {
    g_ptr_array_add(programs, g_strdup(node_text(program)));
  }
  if (!good || !programs->len) {
    g_ptr_array_unref(programs);
    return NULL;
  }
  g_ptr_array_add(programs, NULL);
  g_ptr_array_set_free_func(programs, NULL);
  return (char **)g_ptr_array_free(programs, FALSE);
}

/* One entry of "requires", or NULL with what is wrong in *problem. */
static PluginNeed *need_from(JsonNode *node, const char **problem)
{
  JsonObject *obj = JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
  JsonNode *install = obj ? json_object_get_member(obj, "install") : NULL;
  JsonNode *optional = obj ? json_object_get_member(obj, "optional") : NULL;
  char **programs = obj ? need_programs(json_object_get_member(obj, "program")) : NULL;
  GPtrArray *commands;
  PluginNeed *need;

  if (!programs) {
    *problem = "its \"program\" is not a program's name or a list of them";
    return NULL;
  }
  if (install && !JSON_NODE_HOLDS_OBJECT(install)) {
    *problem = "its \"install\" is not an object of commands by system";
    g_strfreev(programs);
    return NULL;
  }
  commands = g_ptr_array_new();
  if (install) {
    GList *members = json_object_get_members(json_node_get_object(install));
    for (GList *m = members; m; m = m->next) {
      const char *command = node_text(json_object_get_member(json_node_get_object(install), m->data));
      if (command && *command) {
        g_ptr_array_add(commands, g_strdup(m->data));
        g_ptr_array_add(commands, g_strdup(command));
      }
    }
    g_list_free(members);
  }
  g_ptr_array_add(commands, NULL);
  need = g_new0(PluginNeed, 1);
  need->programs = programs;
  need->install = (char **)g_ptr_array_free(commands, FALSE);
  need->why = g_strdup(node_text(json_object_get_member(obj, "for")) ?: "");
  need->optional = optional && JSON_NODE_HOLDS_VALUE(optional) &&
                   json_node_get_value_type(optional) == G_TYPE_BOOLEAN && json_node_get_boolean(optional);
  return need;
}

GPtrArray *plugin_needs_of(JsonObject *obj, const char *who)
{
  JsonNode *node = json_object_get_member(obj, "requires");
  GPtrArray *needs = g_ptr_array_new_with_free_func((GDestroyNotify)plugin_need_free);

  if (!node)
    return needs;
  if (!JSON_NODE_HOLDS_ARRAY(node)) {
    g_warning("Plugin %s: \"requires\" is not a list", who);
    return needs;
  }
  for (guint i = 0; i < json_array_get_length(json_node_get_array(node)); i++) {
    const char *problem = NULL;
    PluginNeed *need = need_from(json_array_get_element(json_node_get_array(node), i), &problem);
    if (need)
      g_ptr_array_add(needs, need);
    else
      g_warning("Plugin %s: \"requires\" entry %u left out: %s", who, i + 1, problem);
  }
  return needs;
}

/* The value of KEY=value in an os-release text, unquoted; NULL without one. */
static char *os_release_value(const char *text, const char *key)
{
  char **lines = g_strsplit(text ? text : "", "\n", -1);
  char *value = NULL;
  size_t length = strlen(key);

  for (int i = 0; lines[i] && !value; i++)
    if (strncmp(lines[i], key, length) == 0 && lines[i][length] == '=') {
      char *raw = g_strstrip(g_strdup(lines[i] + length + 1));
      size_t n = strlen(raw);
      if (n >= 2 && (raw[0] == '"' || raw[0] == '\'') && raw[n - 1] == raw[0]) {
        value = g_strndup(raw + 1, n - 2);
        g_free(raw);
      } else {
        value = raw;
      }
    }
  g_strfreev(lines);
  return value;
}

char **plugin_systems_from(const char *os_release)
{
  GPtrArray *systems = g_ptr_array_new();
  char *id = os_release_value(os_release, "ID"), *like = os_release_value(os_release, "ID_LIKE");
  char **words = g_strsplit(like ? like : "", " ", -1);

  if (id && *id)
    g_ptr_array_add(systems, g_ascii_strdown(id, -1));
  for (int i = 0; words[i]; i++)
    if (*words[i])
      g_ptr_array_add(systems, g_ascii_strdown(words[i], -1));
  g_ptr_array_add(systems, g_strdup("any"));
  g_ptr_array_add(systems, NULL);
  g_strfreev(words);
  g_free(like);
  g_free(id);
  return (char **)g_ptr_array_free(systems, FALSE);
}

char *const *plugin_systems(void)
{
  static char **systems;

#ifdef G_OS_WIN32 /* no os-release there: the "windows" command, else "any" */
  if (!systems)
    systems = plugin_systems_from("ID=windows\n");
#endif
  if (!systems) {
    char *text = NULL;
    if (!g_file_get_contents("/run/host/os-release", &text, NULL, NULL))
      g_file_get_contents("/etc/os-release", &text, NULL, NULL);
    systems = plugin_systems_from(text);
    g_free(text);
  }
  return systems;
}

const char *plugin_need_command(const PluginNeed *need, char *const *systems)
{
  for (int s = 0; systems && systems[s]; s++)
    for (int i = 0; need->install[i] && need->install[i + 1]; i += 2)
      if (strcmp(need->install[i], systems[s]) == 0)
        return need->install[i + 1];
  return NULL;
}

/* The index -------------------------------------------------------------------------------------- */

static const char *text_of(JsonObject *obj, const char *name)
{
  JsonNode *node = json_object_get_member(obj, name);

  return node && JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING
             ? json_node_get_string(node)
             : NULL;
}

/* A list of strings, or an empty one. */
static char **texts_of(JsonObject *obj, const char *name)
{
  JsonNode *node = json_object_get_member(obj, name);
  JsonArray *list = node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
  GPtrArray *texts = g_ptr_array_new();

  for (guint i = 0; list && i < json_array_get_length(list); i++) {
    JsonNode *item = json_array_get_element(list, i);
    if (JSON_NODE_HOLDS_VALUE(item) && json_node_get_value_type(item) == G_TYPE_STRING)
      g_ptr_array_add(texts, g_strdup(json_node_get_string(item)));
  }
  g_ptr_array_add(texts, NULL);
  return (char **)g_ptr_array_free(texts, FALSE);
}

static gboolean is_hex(const char *text, size_t length)
{
  if (!text || strlen(text) != length)
    return FALSE;
  for (size_t i = 0; i < length; i++)
    if (!g_ascii_isxdigit(text[i]) || g_ascii_isupper(text[i]))
      return FALSE;
  return TRUE;
}

/* An id is a folder's name: lowercase letters, digits and "-". */
static gboolean good_id(const char *id)
{
  if (!id || !*id || *id == '-')
    return FALSE;
  for (const char *c = id; *c; c++)
    if (!g_ascii_islower(*c) && !g_ascii_isdigit(*c) && *c != '-')
      return FALSE;
  return TRUE;
}

/* A path inside the repository: relative, no "..", no leading or doubled "/". */
static gboolean good_path(const char *path)
{
  char **parts;
  gboolean good = TRUE;

  if (!*path)
    return TRUE;
  if (*path == '/' || g_str_has_suffix(path, "/"))
    return FALSE;
  parts = g_strsplit(path, "/", -1);
  for (int i = 0; parts[i]; i++)
    good &= *parts[i] && strcmp(parts[i], ".") != 0 && strcmp(parts[i], "..") != 0;
  g_strfreev(parts);
  return good;
}

char *registry_owner(const char *repository)
{
  const char *owner = repository && g_str_has_prefix(repository, "https://github.com/")
                          ? repository + strlen("https://github.com/")
                          : NULL;
  const char *slash = owner ? strchr(owner, '/') : NULL;

  return slash ? g_strndup(owner, slash - owner) : g_strdup("");
}

/* A row of the entry's "versions" ("commit", "tree-sha256", "version", "api"; "path", "permissions",
 * "requires", "reviewed" when they differ from the entry's): why it is broken, or NULL. */
static const char *version_problem(JsonObject *row)
{
  if (!is_hex(text_of(row, "commit"), 40))
    return "a commit that is not 40 lowercase hex digits";
  if (!is_hex(text_of(row, "tree-sha256"), 64))
    return "a tree-sha256 that is not 64 lowercase hex digits";
  if (!tapi_parse(text_of(row, "api")))
    return "an api that is not tapi_N or tapi_N_M";
  if (text_of(row, "path") && !good_path(text_of(row, "path")))
    return "a path that leaves the repository";
  return NULL;
}

const char *registry_current_platform(void)
{
#if defined(G_OS_WIN32)
#if defined(__aarch64__) || defined(_M_ARM64)
  return "windows-aarch64";
#else
  return "windows-x86_64";
#endif
#else
#if defined(__aarch64__)
  return "linux-aarch64";
#else
  return "linux-x86_64";
#endif
#endif
}

/* Optional "binaries": { "<platform>": { "url": "...", "sha256": "...", "size": N } }. Keeps only
 * the package matching registry_current_platform(), ignoring invalid entries with a warning. */
static void parse_binary(RegistryEntry *e, JsonObject *obj)
{
  JsonNode *node = json_object_get_member(obj, "binaries");
  JsonObject *map = node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : NULL;
  JsonNode *plat = map ? json_object_get_member(map, registry_current_platform()) : NULL;
  JsonObject *pkg = plat && JSON_NODE_HOLDS_OBJECT(plat) ? json_node_get_object(plat) : NULL;

  g_clear_pointer(&e->binary_url, g_free);
  g_clear_pointer(&e->binary_sha256, g_free);
  e->binary_size = 0;
  if (!pkg)
    return;
  const char *url = text_of(pkg, "url");
  const char *sha = text_of(pkg, "sha256");
  if (!url ||
      !(g_str_has_prefix(url, "https://") || (g_str_has_prefix(url, "file:///") && g_getenv("TCODE_TESTING")))) {
    g_warning("Registry: %s: prebuilt url for %s is not https://", e->id, registry_current_platform());
    return;
  }
  if (!is_hex(sha, 64)) {
    g_warning("Registry: %s: prebuilt sha256 for %s is not 64 lowercase hex digits", e->id,
              registry_current_platform());
    return;
  }
  e->binary_url = g_strdup(url);
  e->binary_sha256 = g_strdup(sha);
  JsonNode *size = json_object_get_member(pkg, "size");
  if (size && JSON_NODE_HOLDS_VALUE(size) && json_node_get_value_type(size) == G_TYPE_INT64) {
    gint64 n = json_node_get_int(size);
    if (n > 0)
      e->binary_size = n;
  }
}

/* "versions": the plugin's commits, oldest first. e takes the newest one this t-code speaks (the entry's
 * own fields are the pin older t-codes read); a newer one it cannot load is noted in newer_version /
 * newer_api. Without a row it speaks, e keeps the entry's own pin. */
static void pick_version(RegistryEntry *e, JsonObject *obj)
{
  JsonNode *node = json_object_get_member(obj, "versions");
  JsonArray *rows = node && JSON_NODE_HOLDS_ARRAY(node) ? json_node_get_array(node) : NULL;
  JsonObject *picked = NULL, *newest = NULL;

  if (node && !rows)
    g_warning("Registry: %s: \"versions\" is not a list: its own pin is used", e->id);
  for (guint i = 0; rows && i < json_array_get_length(rows); i++) {
    JsonNode *item = json_array_get_element(rows, i);
    JsonObject *row = JSON_NODE_HOLDS_OBJECT(item) ? json_node_get_object(item) : NULL;
    const char *problem = row ? version_problem(row) : "a row that is not an object";
    if (problem) {
      g_warning("Registry: %s: version %u left out: %s", e->id, i + 1, problem);
      continue;
    }
    newest = row;
    if (tapi_spoken(tapi_parse(text_of(row, "api"))))
      picked = row;
  }
  if (newest && newest != picked) {
    e->newer_version = g_strdup(text_of(newest, "version") ?: "");
    e->newer_api = g_strdup(text_of(newest, "api"));
  }
  if (!picked || strcmp(text_of(picked, "commit"), e->commit) == 0)
    return;
  g_set_str(&e->commit, text_of(picked, "commit"));
  g_set_str(&e->tree, text_of(picked, "tree-sha256"));
  g_set_str(&e->api, text_of(picked, "api"));
  g_set_str(&e->version, text_of(picked, "version") ?: "");
  if (text_of(picked, "path"))
    g_set_str(&e->path, text_of(picked, "path"));
  if (json_object_has_member(picked, "permissions")) {
    g_strfreev(e->permissions);
    e->permissions = texts_of(picked, "permissions");
  }
  if (json_object_has_member(picked, "requires")) {
    g_ptr_array_unref(e->needs);
    e->needs = plugin_needs_of(picked, e->id);
  }
  JsonNode *reviewed = json_object_get_member(picked, "reviewed"); /* a new commit starts unreviewed */
  e->reviewed = reviewed && JSON_NODE_HOLDS_VALUE(reviewed) && json_node_get_value_type(reviewed) == G_TYPE_BOOLEAN &&
                json_node_get_boolean(reviewed);
  parse_binary(e, picked);
}

static RegistryEntry *entry_from(JsonObject *obj)
{
  RegistryEntry *e = g_new0(RegistryEntry, 1);
  JsonNode *reviewed = json_object_get_member(obj, "reviewed");
  const char *repository = text_of(obj, "repository");
  const char *problem = NULL;

  e->id = g_strdup(text_of(obj, "id"));
  e->name = g_strdup(text_of(obj, "name") ?: text_of(obj, "id"));
  e->description = g_strdup(text_of(obj, "description") ?: "");
  e->version = g_strdup(text_of(obj, "version") ?: "");
  e->api = g_strdup(text_of(obj, "api") ?: "");
  e->provider = text_of(obj, "provider") ? g_strdup(text_of(obj, "provider")) : registry_owner(repository);
  e->repository = g_strdup(repository);
  e->commit = g_strdup(text_of(obj, "commit"));
  e->path = g_strdup(text_of(obj, "path") ?: "");
  e->tree = g_strdup(text_of(obj, "tree-sha256"));
  e->permissions = texts_of(obj, "permissions");
  e->categories = texts_of(obj, "categories");
  e->needs = plugin_needs_of(obj, e->id ? e->id : "an entry");
  e->reviewed = reviewed && JSON_NODE_HOLDS_VALUE(reviewed) && json_node_get_value_type(reviewed) == G_TYPE_BOOLEAN &&
                json_node_get_boolean(reviewed);
  if (!good_id(e->id))
    problem = "its id is not lowercase letters, digits and -";
  else if (!repository || !(g_str_has_prefix(repository, "https://github.com/") ||
                            (g_str_has_prefix(repository, "file:///") && g_getenv("TCODE_TESTING"))))
    problem = "its repository is not https://github.com/<owner>/<repo>";
  else if (!is_hex(e->commit, 40))
    problem = "its commit is not 40 lowercase hex digits";
  else if (!is_hex(e->tree, 64))
    problem = "its tree-sha256 is not 64 lowercase hex digits";
  else if (!good_path(e->path))
    problem = "its path leaves the repository";
  if (problem) {
    g_warning("Registry: %s left out: %s", e->id ? e->id : "an entry", problem);
    registry_entry_free(e);
    return NULL;
  }
  parse_binary(e, obj);
  pick_version(e, obj);
  JsonNode *builtin = json_object_get_member(obj, "builtin");
  e->builtin = builtin && JSON_NODE_HOLDS_VALUE(builtin) && json_node_get_value_type(builtin) == G_TYPE_BOOLEAN &&
               json_node_get_boolean(builtin) && g_strcmp0(repository, REGISTRY_TCODE_REPOSITORY) == 0;
  if (e->builtin)
    e->reviewed = TRUE; /* every commit of it: t-code's maintainers wrote it */
  return e;
}

gboolean registry_index_meta(const char *json, gint64 *serial, char **date)
{
  JsonParser *parser = json_parser_new();
  gboolean ok = FALSE;

  if (serial)
    *serial = 0;
  if (date)
    *date = NULL;
  if (json && json_parser_load_from_data(parser, json, -1, NULL)) {
    JsonNode *root = json_parser_get_root(parser);
    if (root && JSON_NODE_HOLDS_OBJECT(root)) {
      JsonObject *obj = json_node_get_object(root);
      JsonNode *s = json_object_get_member(obj, "serial");
      if (serial && s && JSON_NODE_HOLDS_VALUE(s) && json_node_get_value_type(s) == G_TYPE_INT64)
        *serial = json_node_get_int(s);
      if (date)
        *date = g_strdup(text_of(obj, "date"));
      ok = TRUE;
    }
  }
  g_object_unref(parser);
  return ok;
}

GPtrArray *registry_parse(const char *json, GError **error)
{
  JsonParser *parser = json_parser_new();
  JsonNode *root, *plugins;
  JsonArray *list;
  GPtrArray *entries = NULL;

  if (!json_parser_load_from_data(parser, json, -1, error)) {
    g_object_unref(parser);
    return NULL;
  }
  root = json_parser_get_root(parser);
  plugins = root && JSON_NODE_HOLDS_OBJECT(root) ? json_object_get_member(json_node_get_object(root), "plugins") : NULL;
  list = plugins && JSON_NODE_HOLDS_ARRAY(plugins) ? json_node_get_array(plugins) : NULL;
  if (!list) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                        _("that is not a plugin index (no \"plugins\" list)"));
  } else {
    entries = g_ptr_array_new_with_free_func((GDestroyNotify)registry_entry_free);
    for (guint i = 0; i < json_array_get_length(list); i++) {
      JsonNode *item = json_array_get_element(list, i);
      RegistryEntry *e = JSON_NODE_HOLDS_OBJECT(item) ? entry_from(json_node_get_object(item)) : NULL;
      gboolean twice = FALSE;
      for (guint j = 0; e && j < entries->len; j++)
        twice |= strcmp(((RegistryEntry *)g_ptr_array_index(entries, j))->id, e->id) == 0;
      if (twice) {
        g_warning("Registry: %s is listed twice: the second is left out", e->id);
        g_clear_pointer(&e, registry_entry_free);
      }
      if (e)
        g_ptr_array_add(entries, e);
    }
  }
  g_object_unref(parser);
  return entries;
}

/* The tree hash ---------------------------------------------------------------------------------- */

/* Adds "<relative path>" for every regular file under dir to files; FALSE with error on anything else
 * (a symbolic link, a device). */
static gboolean list_files(const char *top, const char *relative, GPtrArray *files, GError **error)
{
  char *dir = relative ? g_build_filename(top, relative, NULL) : g_strdup(top);
  GDir *listing = g_dir_open(dir, 0, error);
  const char *name;
  gboolean good = listing != NULL;

  while (good && (name = g_dir_read_name(listing))) {
    char *path = g_build_filename(dir, name, NULL);
    char *inside = relative ? g_strconcat(relative, "/", name, NULL) : g_strdup(name);
    GStatBuf info;
    if (g_lstat(path, &info) != 0) {
      g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, _("cannot read %s"), inside);
      good = FALSE;
    } else if (S_ISDIR(info.st_mode)) {
      good = list_files(top, inside, files, error);
    } else if (S_ISREG(info.st_mode)) {
      g_ptr_array_add(files, g_steal_pointer(&inside));
    } else {
      g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE,
                  _("%s is a link or a special file: plugins hold plain files only"), inside);
      good = FALSE;
    }
    g_free(inside);
    g_free(path);
  }
  if (listing)
    g_dir_close(listing);
  g_free(dir);
  return good;
}

static int by_bytes(gconstpointer a, gconstpointer b)
{
  return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The tree hash; executables NULL: the bits come from the files' modes. */
static char *tree_hash(const char *dir, GHashTable *executables, const char *inside_archive, GError **error)
{
  GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
  GChecksum *tree = g_checksum_new(G_CHECKSUM_SHA256);
  char *hash = NULL;
  gboolean good = list_files(dir, NULL, files, error);

  g_ptr_array_sort(files, by_bytes);
  for (guint i = 0; good && i < files->len; i++) {
    const char *inside = g_ptr_array_index(files, i);
    char *path = g_build_filename(dir, inside, NULL), *contents = NULL, *line;
    gsize length = 0;
    GStatBuf info;
    if ((good = g_file_get_contents(path, &contents, &length, error)) && g_stat(path, &info) != 0) {
      g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), _("cannot read %s"), inside);
      good = FALSE;
    }
    if (good) {
      char *file_hash = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)contents, length);
      gboolean executable;
      if (executables) {
        char *in_archive = g_strconcat(inside_archive, "/", inside, NULL);
        executable = g_hash_table_contains(executables, in_archive);
        g_free(in_archive);
      } else {
        executable = (info.st_mode & 0111) != 0;
      }
      line = g_strdup_printf("%s %c %s\n", file_hash, executable ? 'x' : '-', inside);
      g_checksum_update(tree, (const guchar *)line, -1);
      g_free(line);
      g_free(file_hash);
    }
    g_free(contents);
    g_free(path);
  }
  if (good)
    hash = g_strdup(g_checksum_get_string(tree));
  g_checksum_free(tree);
  g_ptr_array_free(files, TRUE);
  return hash;
}

char *registry_tree_hash(const char *dir, GError **error)
{
  return tree_hash(dir, NULL, NULL, error);
}

char *registry_tree_hash_with(const char *dir, GHashTable *executables, const char *inside, GError **error)
{
  return tree_hash(dir, executables, inside, error);
}

/* A tar header's number: octal digits, spaces and NULs around them. */
static guint64 tar_number(const char *field, gsize width)
{
  guint64 n = 0;

  for (gsize i = 0; i < width && field[i]; i++)
    if (field[i] >= '0' && field[i] <= '7')
      n = n * 8 + (guint64)(field[i] - '0');
  return n;
}

/* A path as tar may write it: "./" in front and "/" at the end go. */
static char *tar_path(const char *path)
{
  while (path[0] == '.' && path[1] == '/')
    path += 2;
  char *clean = g_strdup(path);
  gsize length = strlen(clean);
  while (length && clean[length - 1] == '/')
    clean[--length] = '\0';
  return clean;
}

/* The "path" of a pax header's records ("<length> path=<value>\n"), or NULL. */
static char *pax_path(const char *records, gsize size)
{
  gsize at = 0;

  while (at < size) {
    char *end = NULL;
    /* digits only: strtoull takes "-6" too, as 2^64 - 6, which went back to the record before */
    guint64 length = g_ascii_isdigit(records[at]) ? g_ascii_strtoull(records + at, &end, 10) : 0;
    if (!end || *end != ' ' || length == 0 || length > size - at)
      return NULL;
    const char *key = end + 1, *stop = records + at + length - 1; /* the record's "\n" */
    if (stop > key + 5 && memcmp(key, "path=", 5) == 0)
      return g_strndup(key + 5, (gsize)(stop - key - 5));
    at += length;
  }
  return NULL;
}

/* Whether name may be unpacked: relative, no "..", no drive and no "\\" (a folder break to Windows' tar). */
static gboolean safe_name(const char *name)
{
  if (!*name || name[0] == '/' || strchr(name, '\\') || (g_ascii_isalpha(name[0]) && name[1] == ':'))
    return FALSE;
  char **parts = g_strsplit(name, "/", -1);
  gboolean safe = TRUE;
  for (int i = 0; parts[i] && safe; i++)
    safe = strcmp(parts[i], "..") != 0;
  g_strfreev(parts);
  return safe;
}

/* How name (without the top folder) stands to the plugin's folder path: inside it (or it), one of the
 * folders on the way to it, or elsewhere in the repository. */
typedef enum { PLACE_ELSEWHERE, PLACE_ON_THE_WAY, PLACE_INSIDE } Place;

static Place place_of(const char *name, const char *path)
{
  gsize n = strlen(name), p = strlen(path);
  if (!*path || (g_str_has_prefix(name, path) && (n == p || name[p] == '/')))
    return PLACE_INSIDE;
  if (n < p && g_str_has_prefix(path, name) && path[n] == '/')
    return PLACE_ON_THE_WAY;
  return PLACE_ELSEWHERE;
}

GHashTable *registry_archive_scan(const char *archive, const char *path, char **top, GError **error)
{
  GFile *file = g_file_new_for_path(archive);
  GFileInputStream *raw = g_file_read(file, NULL, error);
  GHashTable *executables = NULL;

  g_object_unref(file);
  if (top)
    *top = NULL;
  if (!raw)
    return NULL;
  GZlibDecompressor *gunzip = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP);
  GInputStream *in = g_converter_input_stream_new(G_INPUT_STREAM(raw), G_CONVERTER(gunzip));
  char header[512];
  char *next_name = NULL; /* from a pax or GNU long-name header, for the entry after it */
  char *first = NULL;     /* the top folder every name is in */
  gboolean found = path == NULL;
  gsize got;
  gboolean good = TRUE;

  g_object_unref(gunzip);
  g_object_unref(raw);
  executables = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  while (good && (good = g_input_stream_read_all(in, header, sizeof header, &got, NULL, error)) &&
         got == sizeof header) {
    if (header[0] == '\0') /* the end: blocks of zeros */
      break;
    guint64 size = tar_number(header + 124, 12);
    char type = header[156];
    gsize padded = (gsize)((size + 511) / 512 * 512);
    if (size > 100000000) { /* more than the download may be */
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("the archive is broken"));
      good = FALSE;
      break;
    }
    if (type == 'x' || type == 'L') { /* the next entry's name */
      char *data = g_malloc(padded + 1);
      good = g_input_stream_read_all(in, data, padded, &got, NULL, error);
      if (good && got != padded) { /* cut short: the installer shows why */
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("the archive ends early"));
        good = FALSE;
      }
      data[size] = '\0';
      g_free(next_name);
      next_name = !good ? NULL : type == 'L' ? g_strdup(data) : pax_path(data, (gsize)size);
      g_free(data);
      continue;
    }
    if (type != 'g') { /* a pax global header (GitHub's: the commit) names no file */
      char *name;
      if (next_name) {
        name = tar_path(next_name);
      } else {
        char *short_name = g_strndup(header, 100), *prefix = g_strndup(header + 345, 155);
        char *joined = memcmp(header + 257, "ustar", 5) == 0 && *prefix ? g_strconcat(prefix, "/", short_name, NULL)
                                                                        : g_strdup(short_name);
        name = tar_path(joined);
        g_free(joined);
        g_free(prefix);
        g_free(short_name);
      }
      const char *slash = strchr(name, '/');
      char *its_top = slash ? g_strndup(name, (gsize)(slash - name)) : g_strdup(name);
      const char *below = slash ? slash + 1 : "";
      gboolean plain = type == '0' || type == '\0' || type == '5';
      Place place = path ? place_of(below, path) : PLACE_INSIDE;
      if (!safe_name(name)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("the archive names a file outside it (%s)"), name);
        good = FALSE;
      } else if (first && strcmp(first, its_top) != 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("the archive does not hold one folder"));
        good = FALSE;
      } else if (place == PLACE_ON_THE_WAY && type != '5') {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE, _("\"%s\" in that commit is a link, not a folder"),
                    below);
        good = FALSE;
      } else if (place == PLACE_INSIDE && !plain) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE,
                    _("%s is a link or a special file: plugins hold plain files only"), name);
        good = FALSE;
      }
      if (!first)
        first = g_strdup(its_top);
      found = found || (path && place == PLACE_INSIDE && *below);
      g_free(its_top);
      if (good && (type == '0' || type == '\0') && (tar_number(header + 100, 8) & 0111))
        g_hash_table_add(executables, name);
      else
        g_free(name);
    }
    g_clear_pointer(&next_name, g_free);
    for (gsize left = padded; good && left;) { /* the file's data: read past it */
      char skip[8192];
      gsize want = MIN(left, sizeof skip);
      good = g_input_stream_read_all(in, skip, want, &got, NULL, error);
      if (good && got != want) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, _("the archive ends early"));
        good = FALSE;
      }
      left -= got;
    }
  }
  if (good && (!first || !found)) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                first ? _("No plugin.json at \"%s\" in that commit") : _("the archive is empty"), path ? path : "");
    good = FALSE;
  }
  g_free(next_name);
  g_object_unref(in);
  if (!good)
    g_clear_pointer(&executables, g_hash_table_unref);
  else if (top)
    *top = g_steal_pointer(&first);
  g_free(first);
  return executables;
}

GHashTable *registry_archive_executables(const char *archive, GError **error)
{
  return registry_archive_scan(archive, NULL, NULL, error);
}

char *registry_archive_url(const RegistryEntry *entry)
{
  if (g_str_has_prefix(entry->repository, "https://github.com/"))
    return g_strdup_printf("%s/archive/%s.tar.gz", entry->repository, entry->commit);
  return g_strdup_printf("%s/%s.tar.gz", entry->repository, entry->commit);
}

/* Fetching the index ----------------------------------------------------------------------------- */

gboolean registry_signed(const char *index, gsize length, const char *signature, const char *key)
{
  char *signature_text = g_strstrip(g_strdup(signature ? signature : "")), *key_text = g_strstrip(g_strdup(key));
  gsize signature_length = 0, key_length = 0;
  guint8 *signature_bytes = *signature_text ? g_base64_decode(signature_text, &signature_length) : NULL;
  guint8 *key_bytes = *key_text ? g_base64_decode(key_text, &key_length) : NULL;
  gboolean good = signature_length == 64 && key_length == 32 &&
                  ed25519_verify(signature_bytes, (const guint8 *)index, length, key_bytes);

  g_free(signature_bytes);
  g_free(key_bytes);
  g_free(signature_text);
  g_free(key_text);
  return good;
}

typedef struct {
  RegistryFetched done;
  gpointer data;
  char *where; /* the index's URL or file */
  char *fetch; /* curl's folder for the two files */
  char *kept;  /* the cache's copy of a checked index from where; its signature beside it */
} Fetch;

/* The entries of index when signature is good, else NULL and why. */
static GPtrArray *checked(const char *index, gsize length, const char *signature, char **why)
{
  const char *key = g_getenv("TCODE_REGISTRY_KEY");
  GError *error = NULL;
  GPtrArray *entries;

  if (!signature) {
    *why = g_strdup(_("the index came without its signature (index.json.sig)"));
    return NULL;
  }
  if (!registry_signed(index, length, signature, key && *key ? key : REGISTRY_PUBLIC_KEY)) {
    *why = g_strdup(_("the index's signature does not match: it was changed on the way, or not signed again yet"));
    return NULL;
  }
  entries = registry_parse(index, &error);
  if (!entries) {
    *why = g_strdup_printf(_("the index is broken: %s"), error->message);
    g_error_free(error);
  }
  return entries;
}

static char *read_text(const char *path, gsize *length)
{
  char *text = NULL;

  return path && g_file_get_contents(path, &text, length, NULL) ? text : NULL;
}

static gint64 read_serial(const char *path)
{
  char *text = read_text(path, NULL);
  gint64 serial = 0;

  if (text) {
    serial = g_ascii_strtoll(g_strstrip(text), NULL, 10);
    if (serial < 0)
      serial = 0;
  }
  g_free(text);
  return serial;
}

static void write_serial(const char *path, gint64 serial)
{
  char buf[32];
  GError *error = NULL;

  g_snprintf(buf, sizeof buf, "%" G_GINT64_FORMAT "\n", serial);
  if (!g_file_set_contents(path, buf, -1, &error)) {
    g_warning("cannot save %s: %s", path, error->message);
    g_clear_error(&error);
  }
}

/* Warning when the signed index's "date" (YYYY-MM-DD) is older than 90 days; NULL otherwise. */
static char *stale_index_note(const char *date)
{
  int y = 0, m = 0, d = 0;

  if (!date || sscanf(date, "%4d-%2d-%2d", &y, &m, &d) != 3)
    return NULL;
  GDateTime *issued = g_date_time_new_utc(y, m, d, 0, 0, 0);
  if (!issued)
    return NULL;
  GDateTime *now = g_date_time_new_now_utc();
  GTimeSpan age = g_date_time_difference(now, issued);
  g_date_time_unref(now);
  g_date_time_unref(issued);
  if (age > (GTimeSpan)90 * G_TIME_SPAN_DAY)
    return g_strdup_printf(_("Warning: the registry index is from %s (over 90 days old)"), date);
  return NULL;
}

/* index (NULL: could not be had, failure says why) and its signature are in: done gets them, or the kept
 * copy with a note, or what went wrong. */
static void fetched(Fetch *f, const char *index, gsize length, const char *signature, const char *failure)
{
  char *why = NULL, *message = NULL, *kept_signature_path = g_strconcat(f->kept, ".sig", NULL);
  char *serial_path = g_strconcat(f->kept, ".serial", NULL);
  GPtrArray *entries = index ? checked(index, length, signature, &why) : NULL;

  if (entries) {
    gint64 seen = read_serial(serial_path), incoming = 0;
    char *date = NULL;
    registry_index_meta(index, &incoming, &date);
    if (seen > 0 && incoming < seen) {
      why = g_strdup_printf(_("index serial %lld is older than the last seen %lld"), (long long)incoming,
                            (long long)seen);
      g_clear_pointer(&entries, g_ptr_array_unref);
    } else {
      char *dir = g_path_get_dirname(f->kept);
      GError *error = NULL;
      g_mkdir_with_parents(dir, 0700);
      if (!g_file_set_contents(f->kept, index, length, &error)) {
        g_warning("cannot save %s: %s", f->kept, error->message);
        g_clear_error(&error);
      }
      if (!g_file_set_contents(kept_signature_path, signature, -1, &error)) {
        g_warning("cannot save %s: %s", kept_signature_path, error->message);
        g_clear_error(&error);
      }
      if (incoming > seen)
        write_serial(serial_path, incoming);
      g_free(dir);
      message = stale_index_note(date);
    }
    g_free(date);
  }
  if (!entries) {
    gsize kept_length = 0;
    char *kept = read_text(f->kept, &kept_length), *kept_signature = read_text(kept_signature_path, NULL),
         *ignored = NULL;
    GStatBuf st;
    entries = kept ? checked(kept, kept_length, kept_signature, &ignored) : NULL;
    if (entries && g_stat(f->kept, &st) == 0) {
      GDateTime *when = g_date_time_new_from_unix_local(st.st_mtime);
      char *date = g_date_time_format(when, "%Y-%m-%d %H:%M");
      message = g_strdup_printf(_("Showing the registry as of %s: %s"), date, why ? why : failure);
      g_free(date);
      g_date_time_unref(when);
    } else if (why) {
      message = g_strdup_printf(_("Not trusting the registry: %s"), why);
    } else {
      message = g_strdup(failure);
    }
    g_free(ignored);
    g_free(kept_signature);
    g_free(kept);
  }
  f->done(entries, message, f->data);
  g_free(message);
  g_free(why);
  g_free(serial_path);
  g_free(kept_signature_path);
  g_free(f->where);
  g_free(f->kept);
  g_free(f->fetch);
  g_free(f);
}

static void on_index(GObject *source, GAsyncResult *result, gpointer data)
{
  Fetch *f = data;
  char *index_path = g_build_filename(f->fetch, "index.json", NULL),
       *signature_path = g_strconcat(index_path, ".sig", NULL);
  gsize length = 0;
  char *index, *signature;

  g_subprocess_wait_finish(G_SUBPROCESS(source), result, NULL); /* one of the two may have failed: see below */
  index = read_text(index_path, &length);
  signature = read_text(signature_path, NULL);
  g_unlink(index_path);
  g_unlink(signature_path);
  g_rmdir(f->fetch);
  fetched(f, index && length ? index : NULL, length, signature,
          _("Could not reach the registry: offline, or GitHub is having a moment"));
  g_free(signature);
  g_free(index);
  g_free(signature_path);
  g_free(index_path);
}

void registry_fetch(RegistryFetched done, gpointer data)
{
  const char *where = g_getenv("TCODE_REGISTRY");
  Fetch *f = g_new0(Fetch, 1);
  GSubprocess *process;
  char *hash, *name, *index_path, *signature_path, *signature_url;

  f->done = done;
  f->data = data;
  f->where = g_strdup(where && *where ? where : REGISTRY_INDEX_URL);
  hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, f->where, -1);
  name = g_strdup_printf("index-%.16s.json", hash); /* one per registry */
  f->kept = g_build_filename(g_get_user_cache_dir(), TCODE_NAME, "registry", name, NULL);
  g_free(name);
  g_free(hash);
  if (g_path_is_absolute(f->where)) { /* a file: the tests', a local copy */
    char *signature_file = g_strconcat(f->where, ".sig", NULL);
    gsize length = 0;
    char *index = read_text(f->where, &length), *signature = read_text(signature_file, NULL);
    fetched(f, index, length, signature, _("Could not read the registry's index file"));
    g_free(signature);
    g_free(index);
    g_free(signature_file);
    return;
  }
  name = g_build_filename(g_get_user_cache_dir(), TCODE_NAME, NULL);
  g_mkdir_with_parents(name, 0700);
  f->fetch = g_build_filename(name, "registry-fetch-XXXXXX", NULL);
  g_free(name);
  if (!g_mkdtemp(f->fetch)) {
    fetched(f, NULL, 0, NULL, _("Could not reach the registry: no room in the cache folder"));
    return;
  }
  index_path = g_build_filename(f->fetch, "index.json", NULL);
  signature_path = g_strconcat(index_path, ".sig", NULL);
  signature_url = g_strconcat(f->where, ".sig", NULL);
  process =
      g_subprocess_new(G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL, "curl", "-fsSL", "--max-time", FETCH_SECONDS, "--proto",
                       curl_protocols(), "--proto-redir", curl_protocols(), "--max-filesize", INDEX_BYTES, "--url",
                       f->where, "-o", index_path, "--url", signature_url, "-o", signature_path, NULL);
  g_free(signature_url);
  g_free(signature_path);
  g_free(index_path);
  if (!process) {
    g_rmdir(f->fetch);
    fetched(f, NULL, 0, NULL, _("Could not reach the registry: curl is not installed"));
    return;
  }
  g_subprocess_wait_async(process, NULL, on_index, f);
  g_object_unref(process);
}

/* Installing ------------------------------------------------------------------------------------- */

typedef struct {
  RegistryEntry entry; /* its own copy of the strings it needs */
  gboolean prebuilt;   /* TRUE: binary_url + binary_sha256 instead of source commit + tree-sha256 */
  char *plugins_dir, *work, *archive;
  char *top;               /* the archive's top folder, read before unpacking (registry_archive_scan) */
  GHashTable *executables; /* its files with an executable bit: Windows keeps none */
  RegistryInstalled done;
  gpointer data;
} Install;

static void remove_tree(const char *path)
{
  GStatBuf info;

  if (g_lstat(path, &info) != 0)
    return;
  if (S_ISDIR(info.st_mode)) {
    GDir *dir = g_dir_open(path, 0, NULL);
    const char *name;
    while (dir && (name = g_dir_read_name(dir))) {
      char *child = g_build_filename(path, name, NULL);
      remove_tree(child);
      g_free(child);
    }
    if (dir)
      g_dir_close(dir);
    g_rmdir(path);
  } else {
    g_unlink(path);
  }
}

/* Ends an install: done hears how it went, the cache's folder goes. */
static void finish(Install *in, const char *error)
{
  in->done(error, in->data);
  if (in->work)
    remove_tree(in->work);
  g_free(in->entry.id);
  g_free(in->entry.commit);
  g_free(in->entry.path);
  g_free(in->entry.tree);
  g_free(in->entry.binary_url);
  g_free(in->entry.binary_sha256);
  g_free(in->plugins_dir);
  g_free(in->work);
  g_free(in->archive);
  g_free(in->top);
  if (in->executables)
    g_hash_table_unref(in->executables);
  g_free(in);
}

/* The unpacked archive's only folder (GitHub's "<repo>-<commit>"), or NULL. */
static char *archive_top(const char *unpacked)
{
  GDir *dir = g_dir_open(unpacked, 0, NULL);
  const char *name = dir ? g_dir_read_name(dir) : NULL;
  char *top = name ? g_build_filename(unpacked, name, NULL) : NULL;

  if (dir && g_dir_read_name(dir)) /* more than one */
    g_clear_pointer(&top, g_free);
  GStatBuf info;
  if (top && (g_lstat(top, &info) != 0 || !S_ISDIR(info.st_mode))) /* a link to a folder elsewhere is no top */
    g_clear_pointer(&top, g_free);
  if (dir)
    g_dir_close(dir);
  return top;
}

/* Whether each folder of path below top that is there is a real folder, no link (a link would take the plugin, and its
 * tree hash, from outside the archive). */
static gboolean real_folders(const char *top, const char *path)
{
  char **parts = g_strsplit(path, "/", -1);
  char *dir = g_strdup(top);
  gboolean real = TRUE;

  for (int i = 0; parts[i] && real; i++) {
    if (!*parts[i])
      continue;
    char *next = g_build_filename(dir, parts[i], NULL);
    GStatBuf info;
    gboolean there = g_lstat(next, &info) == 0;
    real = !there || S_ISDIR(info.st_mode); /* not there: "No plugin.json" says so */
    g_free(dir);
    dir = next;
    if (!there)
      break;
  }
  g_free(dir);
  g_strfreev(parts);
  return real;
}

/* Copies the plain files and folders of from to to (a rename across file systems). */
static gboolean copy_tree(const char *from, const char *to)
{
  GStatBuf info;
  gboolean ok;

  if (g_lstat(from, &info) != 0)
    return FALSE;
  if (S_ISDIR(info.st_mode)) {
    GDir *dir = g_dir_open(from, 0, NULL);
    const char *name;
    ok = dir && g_mkdir(to, 0755) == 0;
    while (ok && (name = g_dir_read_name(dir))) {
      char *a = g_build_filename(from, name, NULL), *b = g_build_filename(to, name, NULL);
      ok = copy_tree(a, b);
      g_free(b);
      g_free(a);
    }
    if (dir)
      g_dir_close(dir);
    return ok;
  }
  if (!S_ISREG(info.st_mode))
    return FALSE;
  char *data = NULL;
  gsize length = 0;
  ok = g_file_get_contents(from, &data, &length, NULL) &&
       g_file_set_contents_full(to, data, (gssize)length, G_FILE_SET_CONTENTS_NONE, info.st_mode & 0755, NULL);
  g_free(data);
  return ok;
}

/* Moves from to to, copying when they are on two file systems. */
static gboolean move_tree(const char *from, const char *to)
{
  if (g_rename(from, to) == 0)
    return TRUE;
  if (errno != EXDEV)
    return FALSE;
  if (!copy_tree(from, to)) {
    remove_tree(to);
    return FALSE;
  }
  remove_tree(from);
  return TRUE;
}

/* plugin.json's "id" (or the folder's name) in dir is id. */
static gboolean same_id(const char *dir, const char *id)
{
  char *manifest = g_build_filename(dir, "plugin.json", NULL);
  JsonParser *parser = json_parser_new();
  JsonNode *root;
  const char *named = NULL;
  gboolean same = FALSE;

  if (json_parser_load_from_file(parser, manifest, NULL) && (root = json_parser_get_root(parser)) &&
      JSON_NODE_HOLDS_OBJECT(root)) {
    named = text_of(json_node_get_object(root), "id");
    same = !named || strcmp(named, id) == 0;
  }
  g_object_unref(parser);
  g_free(manifest);
  return same;
}

/* Checked: the plugin's folder moves into the plugins folder, an older one out of the way first. */
static void put_in_place(Install *in, const char *plugin)
{
  char *target = g_build_filename(in->plugins_dir, in->entry.id, NULL);
  char *old = g_strconcat(target, ".old", NULL);
  gboolean had = g_file_test(target, G_FILE_TEST_EXISTS);
  char *error = NULL;

  remove_tree(old);
  g_mkdir_with_parents(in->plugins_dir, 0755);
  if (had && g_rename(target, old) != 0)
    error = g_strdup_printf(_("Could not move the installed %s out of the way"), in->entry.id);
  else if (!move_tree(plugin, target)) { /* the cache may be on another file system */
    error = g_strdup_printf(_("Could not put %s into %s"), in->entry.id, in->plugins_dir);
    if (had)
      g_rename(old, target); /* the old one comes back */
  }
  remove_tree(old);
  finish(in, error);
  g_free(error);
  g_free(old);
  g_free(target);
}

/* The unpacked plugin's tree hash. Windows keeps no executable bits: there they come from the archive. */
static char *unpacked_hash(Install *in, const char *plugin, GError **error)
{
#ifdef G_OS_WIN32
  char *inside = *in->entry.path ? g_strconcat(in->top, "/", in->entry.path, NULL) : g_strdup(in->top);
  char *hash = registry_tree_hash_with(plugin, in->executables, inside, error);
  g_free(inside);
  return hash;
#else
  (void)in;
  return registry_tree_hash(plugin, error);
#endif
}

static void on_unpacked(GObject *source, GAsyncResult *result, gpointer data)
{
  Install *in = data;
  char *unpacked = g_build_filename(in->work, "unpacked", NULL), *top = NULL, *plugin = NULL, *hash = NULL;
  char *manifest = NULL, *error = NULL;
  GError *problem = NULL;

  if (!g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, NULL))
    error = g_strdup(_("The download is not a tar.gz archive tar can unpack"));
  else if (!(top = archive_top(unpacked)))
    error = g_strdup(_("The archive does not hold one folder"));
  else {
    const char *subpath = in->prebuilt ? "" : in->entry.path;
    plugin = *subpath ? g_build_filename(top, subpath, NULL) : g_strdup(top);
    manifest = g_build_filename(plugin, "plugin.json", NULL);
    if (!real_folders(top, subpath))
      error = g_strdup_printf(_("\"%s\" in that commit is a link, not a folder: not installed"), subpath);
    else if (!g_file_test(manifest, G_FILE_TEST_IS_REGULAR))
      error = g_strdup_printf(_("No plugin.json at \"%s\" in that archive"), subpath);
    else if (!in->prebuilt && !(hash = unpacked_hash(in, plugin, &problem)))
      error = g_strdup_printf(_("The plugin's files cannot be checked: %s"), problem->message);
    else if (!in->prebuilt && strcmp(hash, in->entry.tree) != 0)
      error = g_strdup(_("The download does not match the registry's tree-sha256: not installed"));
    else if (!same_id(plugin, in->entry.id))
      error = g_strdup(_("Its plugin.json names another id than the registry: not installed"));
  }
  if (error)
    finish(in, error);
  else
    put_in_place(in, plugin);
  g_clear_error(&problem);
  g_free(error);
  g_free(manifest);
  g_free(hash);
  g_free(plugin);
  g_free(top);
  g_free(unpacked);
}

/* tar: on Windows the one Windows brings (System32's bsdtar, in every Windows 10 and 11). A GNU tar
 * first on PATH (MSYS2's, Git's) reads "C:/..." as a file on a host named C. */
static char *tar_program(void)
{
#ifdef G_OS_WIN32
  wchar_t system[MAX_PATH];
  UINT length = GetSystemDirectoryW(system, MAX_PATH);
  if (length && length < MAX_PATH) {
    char *dir = g_utf16_to_utf8((const gunichar2 *)system, length, NULL, NULL, NULL);
    char *tar = dir ? g_build_filename(dir, "tar.exe", NULL) : NULL;
    g_free(dir);
    if (tar && g_file_test(tar, G_FILE_TEST_IS_REGULAR))
      return tar;
    g_free(tar);
  }
#endif
  return g_strdup("tar");
}

static char *archive_sha256(const char *path)
{
  char *data = NULL;
  gsize length = 0;

  if (!g_file_get_contents(path, &data, &length, NULL))
    return NULL;
  char *sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, length);
  g_free(data);
  return sum;
}

static void on_downloaded(GObject *source, GAsyncResult *result, gpointer data)
{
  Install *in = data;
  char *unpacked = g_build_filename(in->work, "unpacked", NULL);
  const char *subpath = in->prebuilt ? "" : in->entry.path;
  GSubprocess *tar;

  GError *problem = NULL;

  if (!g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, NULL)) {
    finish(in, _("Could not download the plugin: offline, or that commit is gone"));
  } else if (in->prebuilt) {
    char *sum = archive_sha256(in->archive);
    gboolean match = sum && in->entry.binary_sha256 && strcmp(sum, in->entry.binary_sha256) == 0;
    g_free(sum);
    if (!match) {
      finish(in, _("Not installed: the prebuilt archive does not match the registry's sha256"));
      g_free(unpacked);
      return;
    }
    goto scan_and_unpack;
  } else {
  scan_and_unpack:
    if (!(in->executables = registry_archive_scan(in->archive, subpath, &in->top, &problem))) {
      /* read before tar writes anything: a name outside the folder, a link to write through, ... */
      char *said = g_strdup_printf(_("Not installed: %s"), problem->message);
      finish(in, said);
      g_free(said);
    } else {
      g_mkdir_with_parents(unpacked, 0700);
      /* --no-same-owner / -permissions: the user's own files; -m: the files dated now, not at their commit
       * (a build that goes by times, like cargo's, sees an update as new); GNU tar refuses ".." and leading "/" */
      char *program = tar_program();
      /* only the plugin's folder: the rest of the repository never reaches the disk */
      char *member = *subpath ? g_strconcat(in->top, "/", subpath, NULL) : g_strdup(in->top);
      tar = g_subprocess_new(G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL, program, "-xzmf", in->archive, "-C", unpacked,
                             "--no-same-owner", "--no-same-permissions", member, NULL);
      g_free(member);
      g_free(program);
      if (tar) {
        g_subprocess_wait_check_async(tar, NULL, on_unpacked, in);
        g_object_unref(tar);
      } else {
        finish(in, _("Could not unpack the plugin: tar is not installed"));
      }
    }
  }
  g_clear_error(&problem);
  g_free(unpacked);
}

static void start_install(const RegistryEntry *entry, const char *plugins_dir, gboolean prebuilt,
                          RegistryInstalled done, gpointer data)
{
  Install *in = g_new0(Install, 1);
  char *cache = g_build_filename(g_get_user_cache_dir(), TCODE_NAME, NULL), *url;
  GSubprocess *curl;

  in->entry.id = g_strdup(entry->id);
  in->entry.commit = g_strdup(entry->commit);
  in->entry.path = g_strdup(entry->path);
  in->entry.tree = g_strdup(entry->tree);
  in->entry.binary_url = g_strdup(entry->binary_url);
  in->entry.binary_sha256 = g_strdup(entry->binary_sha256);
  in->prebuilt = prebuilt;
  in->plugins_dir = g_strdup(plugins_dir);
  in->done = done;
  in->data = data;
  if (prebuilt && (!entry->binary_url || !entry->binary_sha256)) {
    g_free(cache);
    finish(in, _("No prebuilt package is available for this platform"));
    return;
  }
  g_mkdir_with_parents(cache, 0700);
  in->work = g_build_filename(cache, "plugin-install-XXXXXX", NULL);
  g_free(cache);
  if (!g_mkdtemp(in->work)) {
    g_clear_pointer(&in->work, g_free);
    finish(in, _("Could not make a folder in the cache to unpack it"));
    return;
  }
  in->archive = g_build_filename(in->work, "plugin.tar.gz", NULL);
  url = prebuilt ? g_strdup(entry->binary_url) : registry_archive_url(entry);
  curl = g_subprocess_new(G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL, "curl", "-fsSL", "--max-time", DOWNLOAD_SECONDS,
                          "--proto", curl_protocols(), "--proto-redir", curl_protocols(), "--max-filesize",
                          ARCHIVE_BYTES, "-o", in->archive, "--url", url, NULL);
  g_free(url);
  if (!curl) {
    finish(in, _("Could not download the plugin: curl is not installed"));
    return;
  }
  g_subprocess_wait_check_async(curl, NULL, on_downloaded, in);
  g_object_unref(curl);
}

void registry_install(const RegistryEntry *entry, const char *plugins_dir, RegistryInstalled done, gpointer data)
{
  start_install(entry, plugins_dir, FALSE, done, data);
}

void registry_install_prebuilt(const RegistryEntry *entry, const char *plugins_dir, RegistryInstalled done,
                               gpointer data)
{
  start_install(entry, plugins_dir, TRUE, done, data);
}

/* plugins.json's "registry" ---------------------------------------------------------------------- */

static char *choices_file(void)
{
  return g_build_filename(g_get_user_config_dir(), TCODE_NAME, "plugins.json", NULL);
}

/* plugins.json's root object (an empty one when it is missing or broken), for json_node_unref. */
static JsonNode *load_choices(void)
{
  char *path = choices_file();
  JsonParser *parser = json_parser_new();
  JsonNode *root = NULL;

  if (json_parser_load_from_file(parser, path, NULL) && json_parser_get_root(parser) &&
      JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
    root = json_node_copy(json_parser_get_root(parser));
  if (!root) {
    root = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(root, json_object_new());
  }
  g_object_unref(parser);
  g_free(path);
  return root;
}

static const char *const warned_names[] = { "install", "enable", "run" };

void registry_record_free(RegistryRecord *record)
{
  if (!record)
    return;
  g_free(record->repository);
  g_free(record->commit);
  g_free(record);
}

RegistryRecord *registry_record(const char *id)
{
  JsonNode *root = load_choices();
  JsonNode *registry = json_object_get_member(json_node_get_object(root), "registry");
  JsonNode *node = registry && JSON_NODE_HOLDS_OBJECT(registry) && id
                       ? json_object_get_member(json_node_get_object(registry), id)
                       : NULL;
  RegistryRecord *r = NULL;

  if (node && JSON_NODE_HOLDS_OBJECT(node)) {
    JsonObject *obj = json_node_get_object(node);
    JsonNode *reviewed = json_object_get_member(obj, "reviewed");
    char **warned = texts_of(obj, "warned");
    r = g_new0(RegistryRecord, 1);
    r->repository = g_strdup(text_of(obj, "repository") ?: "");
    r->commit = g_strdup(text_of(obj, "commit") ?: "");
    r->reviewed = reviewed && JSON_NODE_HOLDS_VALUE(reviewed) && json_node_get_value_type(reviewed) == G_TYPE_BOOLEAN &&
                  json_node_get_boolean(reviewed);
    for (guint i = 0; i < G_N_ELEMENTS(warned_names); i++)
      if (g_strv_contains((const char *const *)warned, warned_names[i]))
        r->warned |= 1 << i;
    g_strfreev(warned);
  }
  json_node_unref(root);
  return r;
}

void registry_set_record(const char *id, const RegistryRecord *record)
{
  JsonNode *root = load_choices();
  JsonObject *obj = json_node_get_object(root);
  JsonNode *registry = json_object_get_member(obj, "registry");
  char *path = choices_file(), *dir = g_path_get_dirname(path), *text;
  GError *error = NULL;

  if (!registry || !JSON_NODE_HOLDS_OBJECT(registry)) {
    json_object_set_object_member(obj, "registry", json_object_new());
    registry = json_object_get_member(obj, "registry");
  }
  if (!record) {
    json_object_remove_member(json_node_get_object(registry), id);
  } else {
    JsonObject *r = json_object_new();
    JsonArray *warned = json_array_new();
    json_object_set_string_member(r, "repository", record->repository);
    json_object_set_string_member(r, "commit", record->commit);
    json_object_set_boolean_member(r, "reviewed", record->reviewed);
    for (guint i = 0; i < G_N_ELEMENTS(warned_names); i++)
      if (record->warned & (1 << i))
        json_array_add_string_element(warned, warned_names[i]);
    json_object_set_array_member(r, "warned", warned);
    json_object_set_object_member(json_node_get_object(registry), id, r);
  }
  text = json_to_string(root, TRUE);
  g_mkdir_with_parents(dir, 0755);
  if (!g_file_set_contents(path, text, -1, &error)) {
    g_warning("cannot save %s: %s", path, error->message);
    g_clear_error(&error);
  }
  g_free(text);
  g_free(dir);
  g_free(path);
  json_node_unref(root);
}
