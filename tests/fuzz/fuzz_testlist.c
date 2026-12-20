/*
 * What the Testing panel reads from the test frameworks (src/testing/frameworks.c, helpers.c): the
 * listing of CTest, pytest, go test, cargo test or JUnit, a GoogleTest program's --gtest_list_tests,
 * its JSON report, and whether a program's bytes are GoogleTest's. The input is a byte picking the
 * framework, its listing, a NUL, and a GoogleTest JSON report.
 *
 * Checked: every test listed has an id and a name, is of that framework and comes once; a GoogleTest
 * case is run through its runner; no more results go in than there are cases.
 */
#include "fuzz.h"

#include "testing/frameworks.h"
#include "testing/helpers.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, MIN(size, 65536) };
  TestKind kind = fuzz_take_byte(&in) % TEST_KINDS;
  char *out = fuzz_take_until(&in, '\0', NULL), *json = fuzz_take_until(&in, '\0', NULL);

  fuzz_quiet();
  GPtrArray *tests = test_parse_list(kind, out);
  GHashTable *ids = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < tests->len; i++) {
    TestCase *t = g_ptr_array_index(tests, i);
    FUZZ_CHECK(t->id && t->name && t->kind == kind && g_hash_table_add(ids, t->id));
  }
  g_hash_table_unref(ids);
  g_ptr_array_unref(tests);

  char *command[] = { "./runner", NULL };
  TestCase runner = { .kind = TEST_CTEST, .id = "runner", .group = "", .name = "runner", .command = command };
  GPtrArray *cases = test_parse_gtest_list(&runner, out);
  for (guint i = 0; i < cases->len; i++) {
    TestCase *t = g_ptr_array_index(cases, i);
    FUZZ_CHECK(t->id && t->name && g_strcmp0(t->runner, "runner") == 0);
  }
  FUZZ_CHECK(test_apply_gtest(cases, json) <= cases->len);
  g_ptr_array_unref(cases);

  (void)test_helper_is_gtest((const char *)data, size);
  g_free(out);
  g_free(json);
  return 0;
}
