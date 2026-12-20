/*
 * The git repositories nested in a project, read from its "git status --porcelain=v2 -z" output
 * (src/git/repos.c), and that output without their files, which the Source Control panel shows. The
 * input is the output, as it is: its last record need not end with a NUL.
 *
 * Checked: each repository found is inside the project's folder and listed once, and the output
 * without their files is no longer than the output.
 */
#include "fuzz.h"

#include "git/repos.h"

#define TOP "/nonexistent-fuzz-project" /* nothing is there: the ignored folders hold no repository */

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  char *out = g_memdup2(data, size ? size : 1); /* exactly size bytes: a read past them is caught */

  fuzz_quiet();
  GPtrArray *repos = git_nested_repos(TOP, out, size);
  GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < repos->len; i++) {
    const char *path = g_ptr_array_index(repos, i);
    FUZZ_CHECK(g_str_has_prefix(path, TOP "/") && g_hash_table_add(seen, (gpointer)path));
  }
  g_hash_table_unref(seen);

  GBytes *all = g_bytes_new_static(out, size), *without = git_status_without(all, TOP, repos);
  FUZZ_CHECK(without && g_bytes_get_size(without) <= size);
  g_bytes_unref(without);
  g_bytes_unref(all);

  for (const uint8_t *p = data, *end = data + size; p < end;) {
    const uint8_t *nul = memchr(p, '\0', end - p);
    gsize len = (nul ? nul : end) - p;
    (void)git_is_nested_record((const char *)p, len);
    p += len + 1;
  }
  g_ptr_array_unref(repos);
  g_free(out);
  return 0;
}
