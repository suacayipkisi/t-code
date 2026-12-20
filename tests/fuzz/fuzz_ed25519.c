/*
 * Ed25519 signatures (src/plugins/ed25519.c), which the plugin registry's index and the updates are
 * checked with. The first byte picks how the rest is read:
 *   even: a message, signed with the tests' key (tests/ed25519_sign.h). The signature must check, and
 *         must not once one bit of the signature, the key or the message is turned over (the next two
 *         bytes say which).
 *   odd:  a signature (64 bytes), a key (32) and a message, as they come: whatever they are, checking
 *         them must not read or write out of bounds or do anything undefined.
 */
#include "fuzz.h"

#include "plugins/ed25519.h" /* first: ed25519_sign.h reads it once more under its own name otherwise */

#include "ed25519_sign.h" /* test_sign() and TEST_REGISTRY_KEY; includes plugins/ed25519.c renamed */

static guint8 test_key[32];

static void read_test_key(void)
{
  gsize length = 0;
  guint8 *key = g_base64_decode(TEST_REGISTRY_KEY, &length);

  FUZZ_CHECK(length == 32);
  memcpy(test_key, key, 32);
  g_free(key);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, size };
  uint8_t mode = fuzz_take_byte(&in);

  if (mode & 1) {
    if (in.size >= 96)
      (void)ed25519_verify(in.data, in.data + 96, in.size - 96, in.data + 64);
    return 0;
  }

  if (!test_key[0])
    read_test_key();
  unsigned which = fuzz_take_byte(&in);
  which |= (unsigned)fuzz_take_byte(&in) << 8;
  const guint8 *message = in.data;
  gsize length = in.size;

  char *made = test_sign((const char *)message, length);
  gsize signature_length = 0;
  guint8 *signature = g_base64_decode(made, &signature_length);
  FUZZ_CHECK(signature_length == 64);
  FUZZ_CHECK(ed25519_verify(signature, message, length, test_key));

  /* one bit turned over, in the signature, the key or the message: never good any more */
  guint8 key[32], *changed = g_memdup2(message, length ? length : 1);
  memcpy(key, test_key, 32);
  gsize bits = (64 + 32 + length) * 8, bit = which % bits, byte = bit / 8;
  guint8 mask = (guint8)(1u << (bit % 8));
  if (byte < 64)
    signature[byte] ^= mask;
  else if (byte < 96)
    key[byte - 64] ^= mask;
  else
    changed[byte - 96] ^= mask;
  FUZZ_CHECK(!ed25519_verify(signature, changed, length, key));

  g_free(changed);
  g_free(signature);
  g_free(made);
  return 0;
}
