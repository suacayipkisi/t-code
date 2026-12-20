/*
 * The plugin registry's index.json (registry_parse, src/plugins/registry.c), which the Plugins page
 * lists and installs from, and the os-release text that picks a plugin's install command
 * (plugin_systems_from). The input is the index, a NUL, and the os-release text.
 *
 * Checked: every entry that comes out has an id of lowercase letters, digits and "-", each id once, a
 * https://github.com/ repository, a 40-digit commit, a 64-digit tree hash, a path that stays in the
 * repository, and a prebuilt archive only over https with a 64-digit sha256; the system names end with
 * "any".
 */
#include "fuzz.h"

#include "plugins/registry.h"

static gboolean hex(const char *text, gsize digits)
{
  if (!text || strlen(text) != digits)
    return FALSE;
  for (gsize i = 0; i < digits; i++)
    if (!g_ascii_isdigit(text[i]) && !(text[i] >= 'a' && text[i] <= 'f'))
      return FALSE;
  return TRUE;
}

static gboolean good_id(const char *id)
{
  if (!id || !*id || *id == '-')
    return FALSE;
  for (const char *c = id; *c; c++)
    if (!g_ascii_islower(*c) && !g_ascii_isdigit(*c) && *c != '-')
      return FALSE;
  return TRUE;
}

static gboolean inside(const char *path)
{
  if (!path)
    return FALSE;
  if (!*path)
    return TRUE;
  char **parts = g_strsplit(path, "/", -1);
  gboolean good = TRUE;
  for (int i = 0; parts[i]; i++)
    good &= *parts[i] && strcmp(parts[i], ".") != 0 && strcmp(parts[i], "..") != 0;
  g_strfreev(parts);
  return good;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, MIN(size, 65536) };
  char *json = fuzz_take_until(&in, '\0', NULL), *os_release = fuzz_take_until(&in, '\0', NULL);

  fuzz_quiet();
  GError *error = NULL;
  GPtrArray *entries = registry_parse(json, &error);
  FUZZ_CHECK(!entries == !!error);
  g_clear_error(&error);
  GHashTable *ids = g_hash_table_new(g_str_hash, g_str_equal);
  char **systems = plugin_systems_from(os_release);
  for (guint i = 0; entries && i < entries->len; i++) {
    RegistryEntry *e = g_ptr_array_index(entries, i);
    FUZZ_CHECK(good_id(e->id) && g_hash_table_add(ids, e->id));
    FUZZ_CHECK(e->repository && g_str_has_prefix(e->repository, "https://github.com/"));
    FUZZ_CHECK(hex(e->commit, 40) && hex(e->tree, 64) && inside(e->path));
    FUZZ_CHECK(!e->binary_url || (g_str_has_prefix(e->binary_url, "https://") && hex(e->binary_sha256, 64)));
    g_free(registry_archive_url(e));
    for (guint j = 0; e->needs && j < e->needs->len; j++)
      (void)plugin_need_command(g_ptr_array_index(e->needs, j), systems);
  }
  g_hash_table_unref(ids);
  if (entries)
    g_ptr_array_unref(entries);

  gint64 serial = 0;
  char *date = NULL;
  (void)registry_index_meta(json, &serial, &date);
  g_free(date);
  g_free(registry_owner(json));

  guint n = g_strv_length(systems);
  FUZZ_CHECK(n >= 1 && strcmp(systems[n - 1], "any") == 0);
  g_strfreev(systems);
  g_free(json);
  g_free(os_release);
  return 0;
}
