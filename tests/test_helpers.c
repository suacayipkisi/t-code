/*
 * Tests for the Testing panel's helpers (src/testing/helpers.c), what t-code does on Windows in place of
 * frameworks.c's sh scripts: the JUnit listing, the reports a JUnit run wrote, the GoogleTest check.
 * GLib only: they run on every platform.
 */
#define _DEFAULT_SOURCE /* struct utimbuf */
#include "testing/helpers.h"
#include "util.h"

#include <utime.h>

static char *tmp_dir;
static GString *printed; /* what the helper printed with g_print() */

static void capture(const char *text)
{
  g_string_append(printed, text);
}

#define ANNOTATION "@([[:alnum:]_]+[.])*(Test|ParameterizedTest|RepeatedTest|TestFactory|TestTemplate)([^[:alnum:]_]|$)"

/* junit-list: grep -Hn's lines of the Java files with a test annotation, the build's folders skipped. */
static void test_junit_list(void)
{
  char *root = g_build_filename(tmp_dir, "java", NULL), *here = g_get_current_dir();

  g_free(write_at(root, "src/test/java/a/CalcTest.java",
                  "package a;\r\n\r\nimport org.junit.jupiter.api.Test;\r\n\r\nclass CalcTest {\r\n  @Test\r\n"
                  "  void adds() {\r\n    int x = 1;\r\n  }\r\n  @org.junit.jupiter.api.ParameterizedTest\r\n"
                  "  public void many(int n) {}\r\n}\r\n",
                  -1, 0));
  g_free(write_at(root, "src/main/java/a/Plain.java", "package a;\nclass Plain { void f() {} }\n", -1, 0));
  g_free(write_at(root, "target/gen/Copy.java", "class Copy {\n  @Test\n  void t() {}\n}\n", -1, 0));
  g_assert_cmpint(g_chdir(root), ==, 0);
  printed = g_string_new(NULL);
  GPrintFunc old = g_set_print_handler(capture);
  char *args[] = { "junit-list", ANNOTATION, NULL };
  int status = test_helper(2, args);
  g_set_print_handler(old);
  g_assert_cmpint(g_chdir(here), ==, 0);
  g_assert_cmpint(status, ==, 0);
  g_assert_cmpstr(printed->str, ==,
                  "./src/test/java/a/CalcTest.java:1:package a;\n"
                  "./src/test/java/a/CalcTest.java:5:class CalcTest {\n"
                  "./src/test/java/a/CalcTest.java:6:  @Test\n"
                  "./src/test/java/a/CalcTest.java:7:  void adds() {\n"
                  "./src/test/java/a/CalcTest.java:10:  @org.junit.jupiter.api.ParameterizedTest\n"
                  "./src/test/java/a/CalcTest.java:11:  public void many(int n) {}\n");
  g_string_free(printed, TRUE);
  g_free(here);
  g_free(root);
}

/* A file under dir with its time seconds ago. */
static void put_report(const char *dir, const char *name, const char *text, int ago)
{
  char *path = write_at(dir, name, text, -1, 0);
  struct utimbuf times = { .actime = time(NULL) - ago, .modtime = time(NULL) - ago };

  g_assert_cmpint(g_utime(path, &times), ==, 0);
  g_free(path);
}

/* junit-run's report: Maven's or Gradle's reports written since the run began, without their headers. */
static void test_junit_report(void)
{
  char *root = g_build_filename(tmp_dir, "reports", NULL);
  gint64 since = time(NULL) - 60;

  put_report(root, "target/surefire-reports/TEST-a.CalcTest.xml",
             "<?xml version=\"1.0\"?>\n<testsuite name=\"a.CalcTest\">\n</testsuite>\n", 0);
  put_report(root, "target/surefire-reports/TEST-old.xml", "<testsuite name=\"old\"/>\n", 3600);
  put_report(root, "target/surefire-reports/other.xml", "<x/>\n", 0);
  put_report(root, "app/build/test-results/test/TEST-g.Test.xml", "<?xml version=\"1.0\"?>\n<testsuite name=\"g\"/>\n",
             0);

  char *maven = test_helper_junit_report(root, TRUE, since), *gradle = test_helper_junit_report(root, FALSE, since);
  g_assert_cmpstr(maven, ==, "<testsuites>\n<testsuite name=\"a.CalcTest\">\n</testsuite>\n</testsuites>\n");
  g_assert_cmpstr(gradle, ==, "<testsuites>\n<testsuite name=\"g\"/>\n</testsuites>\n");
  g_free(gradle);
  g_free(maven);
  g_free(root);
}

/* gtest-list's check: GoogleTest's help text, its library or its mangled names, anywhere in the bytes. */
static void test_is_gtest(void)
{
  static const char with_nul[] = "\x7f"
                                 "ELF\0\0x_ZN7testing8internal12UnitTestImpl\0";

  g_assert_true(test_helper_is_gtest(with_nul, sizeof with_nul - 1));
  g_assert_true(test_helper_is_gtest("..libgtest.dll..", 16));
  g_assert_true(test_helper_is_gtest("--gtest_list_tests", 18));
  g_assert_false(test_helper_is_gtest("gtest_list_test", 15));
  g_assert_false(test_helper_is_gtest("", 0));
}

/* A wrong helper or argument count: 2, nothing run. */
static void test_wrong(void)
{
  char *none[] = { "no-such", NULL }, *short_run[] = { "junit-run", "r", NULL };

  g_assert_cmpint(test_helper(1, none), ==, 2);
  g_assert_cmpint(test_helper(2, short_run), ==, 2);
  g_assert_cmpint(test_helper(0, none + 1), ==, 2);
}

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  tmp_dir = g_dir_make_tmp("t-code-helpers-XXXXXX", NULL);
  g_test_add_func("/helpers/junit-list", test_junit_list);
  g_test_add_func("/helpers/junit-report", test_junit_report);
  g_test_add_func("/helpers/is-gtest", test_is_gtest);
  g_test_add_func("/helpers/wrong", test_wrong);
  int result = g_test_run();
  char *rm[] = { "rm", "-rf", tmp_dir, NULL };
  g_spawn_sync(NULL, rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(tmp_dir);
  return result;
}
