/*
 * Comparing t-code's version with the latest release's tag (newer_version, src/update/install.c),
 * which decides whether the update window opens. The input is three versions, separated by NULs.
 *
 * Checked: no version is newer than itself; of two, at most one is newer than the other; and the
 * order goes through (a below b below c: a below c), so an update never goes round in a circle.
 */
#include "fuzz.h"

#include "update/install.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, size };
  char *a = fuzz_take_until(&in, '\0', NULL), *b = fuzz_take_until(&in, '\0', NULL);
  char *c = fuzz_take_until(&in, '\0', NULL);

  FUZZ_CHECK(!newer_version(a, a));
  FUZZ_CHECK(!(newer_version(a, b) && newer_version(b, a)));
  if (newer_version(a, b) && newer_version(b, c))
    FUZZ_CHECK(newer_version(a, c));
  g_free(a);
  g_free(b);
  g_free(c);
  return 0;
}
