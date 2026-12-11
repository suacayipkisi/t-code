/*
 * Tests for the command line (src/application/cli.c): cli_spelled() gives GApplication argv with
 * "-project" / "-preview" spelled with two dashes and a file name holding ':' as "./name", so GIO
 * opens it as a local file instead of reading it as a URI. GIO-only.
 */
#include "application/cli.c"

/* "qwen3.5:9b.md" reads to GIO as the URI "qwen3.5:///9b.md", which has no path: the window was
 * built with no project folder and crashed. Spelled "./qwen3.5:9b.md" it is a file in the current
 * folder. */
static void test_cli_colon_names(void)
{
  char *argv[] = { "t-code", "qwen3.5:9b.md", "notes:draft.md", "/abs/a:b.md", "file:///tmp/x.md", "plain.md", NULL };
  char **spelled = cli_spelled(G_N_ELEMENTS(argv) - 1, argv);

  g_assert_cmpstr(spelled[0], ==, "t-code");
  g_assert_cmpstr(spelled[1], ==, "./qwen3.5:9b.md");
  g_assert_cmpstr(spelled[2], ==, "./notes:draft.md");
  g_assert_cmpstr(spelled[3], ==, "/abs/a:b.md");
  g_assert_cmpstr(spelled[4], ==, "file:///tmp/x.md");
  g_assert_cmpstr(spelled[5], ==, "plain.md");
  g_assert_null(spelled[6]);

  GFile *file = g_file_new_for_commandline_arg(spelled[1]);
  char *path = g_file_get_path(file), *cwd = g_get_current_dir(), *want = g_build_filename(cwd, "qwen3.5:9b.md", NULL);
  g_assert_cmpstr(path, ==, want);
  g_free(want);
  g_free(cwd);
  g_free(path);
  g_object_unref(file);
  g_strfreev(spelled);
}

/* Options keep their spelling, --send's request is not a file, and after "--" everything is a name. */
static void test_cli_options(void)
{
  char *argv[] = { "t-code", "-project", "-preview", "--new-window", "--send", "open a:b", "--", "-x:y.md", NULL };
  char **spelled = cli_spelled(G_N_ELEMENTS(argv) - 1, argv);

  g_assert_cmpstr(spelled[1], ==, "--project");
  g_assert_cmpstr(spelled[2], ==, "--preview");
  g_assert_cmpstr(spelled[3], ==, "--new-window");
  g_assert_cmpstr(spelled[4], ==, "--send");
  g_assert_cmpstr(spelled[5], ==, "open a:b");
  g_assert_cmpstr(spelled[6], ==, "--");
  g_assert_cmpstr(spelled[7], ==, "./-x:y.md");
  g_strfreev(spelled);
}

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/cli/colon-names", test_cli_colon_names);
  g_test_add_func("/cli/options", test_cli_options);
  return g_test_run();
}
