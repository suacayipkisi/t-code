/*
 * Splitting a git diff into one patch per hunk (src/git/patch.c), which the Source Control panel
 * stages and unstages hunks with. The input is the diff.
 *
 * Checked: one patch per line starting with "@@ ", each starting with the diff's header (everything
 * before the first hunk), and the hunks, put back after that header, give the diff again.
 */
#include "fuzz.h"

#include "git/patch.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, size };
  char *diff = fuzz_take_until(&in, '\0', NULL); /* git_patch_hunks reads a string: up to a NUL */
  size_t length = strlen(diff);

  /* the hunks, counted apart from git_patch_hunks: lines starting with "@@ " */
  size_t hunks = 0, header = length;
  for (const char *line = diff; *line;) {
    if (g_str_has_prefix(line, "@@ ")) {
      if (hunks++ == 0)
        header = line - diff;
    }
    const char *next = strchr(line, '\n');
    line = next ? next + 1 : line + strlen(line);
  }

  GPtrArray *patches = git_patch_hunks(diff);
  FUZZ_CHECK(patches->len == hunks);
  GString *again = g_string_new_len(diff, hunks ? header : 0);
  for (guint i = 0; i < patches->len; i++) {
    const char *patch = g_ptr_array_index(patches, i);
    FUZZ_CHECK(strlen(patch) >= header && strncmp(patch, diff, header) == 0);
    FUZZ_CHECK(g_str_has_prefix(patch + header, "@@ "));
    g_string_append(again, patch + header);
  }
  if (hunks)
    FUZZ_CHECK(strcmp(again->str, diff) == 0);

  g_string_free(again, TRUE);
  g_ptr_array_unref(patches);
  g_free(diff);
  return 0;
}
