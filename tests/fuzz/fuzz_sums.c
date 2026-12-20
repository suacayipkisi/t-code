/*
 * What an update downloads before it installs anything (src/update/install.c): the release's
 * SHA256SUMS, its base64 signature and the key that checks it, and the line for one file in it. The
 * input is the sums, the signature, the key and the file's name, separated by NULs.
 *
 * Checked: no signature is good with t-code's release key; a file's line, when found, gives 64
 * lowercase hex digits.
 */
#include "fuzz.h"

#include "update/install.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, size };
  size_t length = 0;
  char *sums = fuzz_take_until(&in, '\0', &length), *signature = fuzz_take_until(&in, '\0', NULL);
  char *key = fuzz_take_until(&in, '\0', NULL), *name = fuzz_take_until(&in, '\0', NULL);

  /* with t-code's own key, a signature that checks needs the key's private half: no fuzzer finds one */
  FUZZ_CHECK(!install_sums_signed(sums, length, signature, RELEASE_PUBLIC_KEY));
  /* with any key only nothing out of bounds: a key of small order (the neutral point) takes some
   * signatures over any message, as Ed25519 is; t-code's key is fixed, so that is no way in */
  (void)install_sums_signed(sums, length, signature, key);

  char *found = install_sums_lookup(sums, name);
  if (found) {
    FUZZ_CHECK(strlen(found) == 64);
    for (int i = 0; i < 64; i++)
      FUZZ_CHECK(g_ascii_isxdigit(found[i]) && !g_ascii_isupper(found[i]));
    g_free(found);
  }
  g_free(sums);
  g_free(signature);
  g_free(key);
  g_free(name);
  return 0;
}
