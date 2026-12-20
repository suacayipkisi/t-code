/*
 * Reading a plugin's downloaded .tar.gz before anything of it is unpacked (registry_archive_scan,
 * src/plugins/registry.c): it must turn away an archive that would put a file outside its folder. The
 * input is the plugin folder's path in the repository picked by the first byte (none, the top, "plugin",
 * "a/b"), then the tar archive itself, which is gzipped here (gzip's own bytes would only keep the
 * fuzzer outside the tar reader).
 *
 * Checked: an archive it takes has one top folder, and every executable it names is inside it,
 * relative, without "..", a drive or a "\\".
 */
#include "fuzz.h"

#include "plugins/registry.h"

#include <gio/gio.h>
#include <unistd.h>

static char *archive;

/* bytes gzipped into the file archive */
static void write_gzip(const uint8_t *data, size_t size)
{
  GZlibCompressor *gzip = g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP, 1);
  GOutputStream *memory = g_memory_output_stream_new_resizable();
  GOutputStream *out = g_converter_output_stream_new(memory, G_CONVERTER(gzip));
  gsize written = 0;

  FUZZ_CHECK(g_output_stream_write_all(out, data, size, &written, NULL, NULL) &&
             g_output_stream_close(out, NULL, NULL));
  GMemoryOutputStream *m = G_MEMORY_OUTPUT_STREAM(memory);
  FUZZ_CHECK(g_file_set_contents(archive, g_memory_output_stream_get_data(m),
                                 (gssize)g_memory_output_stream_get_data_size(m), NULL));
  g_object_unref(out);
  g_object_unref(memory);
  g_object_unref(gzip);
}

static gboolean safe(const char *name)
{
  if (!*name || name[0] == '/' || strchr(name, '\\') || (g_ascii_isalpha(name[0]) && name[1] == ':'))
    return FALSE;
  char **parts = g_strsplit(name, "/", -1);
  gboolean good = TRUE;
  for (int i = 0; parts[i]; i++)
    good &= strcmp(parts[i], "..") != 0;
  g_strfreev(parts);
  return good;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  static const char *const paths[] = { NULL, "", "plugin", "a/b" };
  FuzzInput in = { data, size };
  const char *path = paths[fuzz_take_byte(&in) % 4];

  fuzz_quiet();
  if (!archive)
    archive = g_strdup_printf("%s/fuzz-archive-%d.tar.gz", g_get_tmp_dir(), (int)getpid());
  write_gzip(in.data, in.size);

  char *top = NULL;
  GError *error = NULL;
  GHashTable *executables = registry_archive_scan(archive, path, &top, &error);
  if (executables) {
    FUZZ_CHECK(!error && top && *top && !strchr(top, '/'));
    GHashTableIter iter;
    gpointer name;
    g_hash_table_iter_init(&iter, executables);
    while (g_hash_table_iter_next(&iter, &name, NULL)) {
      FUZZ_CHECK(safe(name));
      FUZZ_CHECK(g_str_has_prefix(name, top) && (((char *)name)[strlen(top)] == '/' || !((char *)name)[strlen(top)]));
    }
    g_hash_table_unref(executables);
  } else {
    FUZZ_CHECK(error); /* the caller shows its message */
    FUZZ_CHECK(!top);
  }
  g_clear_error(&error);
  g_free(top);
  return 0;
}
