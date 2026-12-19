/*
 * The Testing panel's helpers for Windows (see helpers.h): what frameworks.c's sh scripts do on Linux.
 */
#include "testing/helpers.h"

#include <glib/gstdio.h>
#include <string.h>

#ifdef G_OS_WIN32
#include <windows.h>

/* word for cmd's command line: quoted when it holds a space or what cmd reads itself. */
static void append_cmd_word(GString *line, const char *word)
{
  gboolean quote = !*word || strpbrk(word, " \t&|<>()^,;=") != NULL;

  if (quote)
    g_string_append_c(line, '"');
  g_string_append(line, word);
  if (quote)
    g_string_append_c(line, '"');
}

/* A .cmd or .bat program through cmd /s /c "...": cmd took the first and last of several quotes away when
 * Windows started one with a quoted argument besides its path ("-I" "C:/a b/x.gradle"). */
static int run_batch(char **argv, char **envp)
{
  GString *line = g_string_new("cmd.exe /d /s /c \"");
  char *program = g_strdup(argv[0]);
  STARTUPINFOW start = { .cb = sizeof start, .dwFlags = STARTF_USESTDHANDLES };
  PROCESS_INFORMATION info = { 0 };
  GString *block = NULL;
  DWORD code = 127;

  append_cmd_word(line, g_strdelimit(program, "/", '\\'));
  for (int i = 1; argv[i]; i++) {
    g_string_append_c(line, ' ');
    append_cmd_word(line, argv[i]);
  }
  g_string_append_c(line, '"');
  for (int i = 0; envp && envp[i]; i++) { /* "K=V\0...\0\0" */
    if (!block)
      block = g_string_new(NULL);
    g_string_append_len(block, envp[i], strlen(envp[i]) + 1);
  }
  gunichar2 *wide_line = g_utf8_to_utf16(line->str, -1, NULL, NULL, NULL), *wide_env = NULL;
  if (block) {
    glong n = 0;
    g_string_append_c(block, '\0');
    wide_env = g_utf8_to_utf16(block->str, (glong)block->len, NULL, &n, NULL);
  }
  start.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  start.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  if (wide_line && CreateProcessW(NULL, (wchar_t *)wide_line, NULL, NULL, TRUE,
                                  wide_env ? CREATE_UNICODE_ENVIRONMENT : 0, wide_env, NULL, &start, &info)) {
    WaitForSingleObject(info.hProcess, INFINITE);
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
  } else
    g_printerr("t-code: %s: could not start it\n", argv[0]);
  g_free(wide_env);
  g_free(wide_line);
  if (block)
    g_string_free(block, TRUE);
  g_string_free(line, TRUE);
  g_free(program);
  return (int)code;
}
#endif

/* argv run in the current folder, its output going where t-code's goes; its exit status (127: it did
 * not start). A .cmd or .bat program (mvn, gradlew.bat) is found in PATH and started as Windows starts
 * those. */
static int run(char **argv, char **envp)
{
  char *found = g_path_is_absolute(argv[0]) ? NULL : g_find_program_in_path(argv[0]);
  char *program = argv[0];
  GError *error = NULL;
  int status = 0;

  if (found)
    argv[0] = found;
#ifdef G_OS_WIN32
  char *lower = g_ascii_strdown(argv[0], -1);
  gboolean batch = g_str_has_suffix(lower, ".cmd") || g_str_has_suffix(lower, ".bat");
  g_free(lower);
  if (batch) {
    int code = run_batch(argv, envp);
    argv[0] = program;
    g_free(found);
    return code;
  }
#endif
  if (!g_spawn_sync(NULL, argv, envp, G_SPAWN_SEARCH_PATH | G_SPAWN_CHILD_INHERITS_STDIN, NULL, NULL, NULL, NULL,
                    &status, &error)) {
    g_printerr("t-code: %s: %s\n", program, error->message);
    g_error_free(error);
    argv[0] = program;
    g_free(found);
    return 127;
  }
  argv[0] = program;
  g_free(found);
  if (g_spawn_check_wait_status(status, &error))
    return 0;
  int code = error->domain == G_SPAWN_EXIT_ERROR ? error->code : 1;
  g_error_free(error);
  return code ? code : 1;
}

/* The folders grep -r and find skip for these: a build's output, a VCS's or a package manager's. */
static gboolean skipped_folder(const char *name, gboolean java)
{
  static const char *const always[] = { ".git", "node_modules", NULL };
  static const char *const for_java[] = { "target", "build", ".gradle", "out", NULL };

  return g_strv_contains(always, name) || (java && g_strv_contains(for_java, name));
}

/* The files under dir (rel: its path from the start, "." there) that wanted takes, sorted, as paths from
 * the start ("./a/B.java") into files. */
static void walk(const char *dir, const char *rel, gboolean java, gboolean (*wanted)(const char *rel), GPtrArray *files)
{
  GDir *d = g_dir_open(dir, 0, NULL);
  const char *name;
  GPtrArray *names = g_ptr_array_new_with_free_func(g_free);

  while (d && (name = g_dir_read_name(d)))
    g_ptr_array_add(names, g_strdup(name));
  if (d)
    g_dir_close(d);
  g_ptr_array_sort_values(names, (GCompareFunc)strcmp);
  for (guint i = 0; i < names->len; i++) {
    const char *n = names->pdata[i];
    char *path = g_build_filename(dir, n, NULL), *sub = g_strconcat(rel, "/", n, NULL);
    if (g_file_test(path, G_FILE_TEST_IS_SYMLINK))
      ; /* grep -r and find do not follow them */
    else if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
      if (!skipped_folder(n, java))
        walk(path, sub, java, wanted, files);
    } else if (wanted(sub)) {
      g_ptr_array_add(files, sub);
      sub = NULL;
    }
    g_free(sub);
    g_free(path);
  }
  g_ptr_array_free(names, TRUE);
}

/* junit-list ---------------------------------------------------------------------------------------- */

static gboolean java_file(const char *rel)
{
  return g_str_has_suffix(rel, ".java");
}

/* frameworks.c's junit_list_script: the lines of the Java files where annotation matches that are a
 * package, a type's declaration, what may be a method's declaration or the annotation. */
static int junit_list(const char *annotation)
{
  static const char *const kinds[] = {
    "^[[:space:]]*package[[:space:]]",
    "(class|interface|enum|record)[[:space:]]+[[:alnum:]_$]",
    "[[:alnum:]_$][[:alnum:]_$<>.,?]*[[:space:]]+[[:alnum:]_$]+[[:space:]]*[(]",
  };
  GError *error = NULL;
  GRegex *wanted = g_regex_new(annotation, G_REGEX_RAW, 0, &error), *lines[G_N_ELEMENTS(kinds)];
  GPtrArray *files = g_ptr_array_new_with_free_func(g_free);

  if (!wanted) {
    g_printerr("t-code: %s\n", error->message);
    g_error_free(error);
    g_ptr_array_free(files, TRUE);
    return 2;
  }
  for (gsize k = 0; k < G_N_ELEMENTS(kinds); k++)
    lines[k] = g_regex_new(kinds[k], G_REGEX_RAW, 0, NULL);
  walk(".", ".", TRUE, java_file, files);
  for (guint f = 0; f < files->len; f++) {
    char *text = NULL;
    gsize length = 0;
    if (!g_file_get_contents(files->pdata[f], &text, &length, NULL) ||
        !g_regex_match_full(wanted, text, length, 0, 0, NULL, NULL)) {
      g_free(text);
      continue;
    }
    char **split = g_strsplit(text, "\n", -1);
    for (int i = 0; split[i]; i++) {
      char *line = split[i];
      gsize n = strlen(line);
      if (n && line[n - 1] == '\r')
        line[--n] = '\0';
      gboolean show = g_regex_match(wanted, line, 0, NULL);
      for (gsize k = 0; !show && k < G_N_ELEMENTS(kinds); k++)
        show = g_regex_match(lines[k], line, 0, NULL);
      if (show)
        g_print("%s:%d:%s\n", (const char *)files->pdata[f], i + 1, line);
    }
    g_strfreev(split);
    g_free(text);
  }
  for (gsize k = 0; k < G_N_ELEMENTS(kinds); k++)
    g_regex_unref(lines[k]);
  g_regex_unref(wanted);
  g_ptr_array_free(files, TRUE);
  return 0;
}

/* junit-run ----------------------------------------------------------------------------------------- */

static gboolean maven_report(const char *rel) /* "* /surefire-reports/TEST-*.xml" */
{
  char *dir = g_path_get_dirname(rel), *base = g_path_get_basename(rel), *parent = g_path_get_basename(dir);
  gboolean ok =
      g_str_has_prefix(base, "TEST-") && g_str_has_suffix(base, ".xml") && strcmp(parent, "surefire-reports") == 0;

  g_free(parent);
  g_free(base);
  g_free(dir);
  return ok;
}

static gboolean gradle_report(const char *rel) /* "* /test-results/ * /TEST-*.xml" */
{
  char *dir = g_path_get_dirname(rel), *up = g_path_get_dirname(dir), *base = g_path_get_basename(rel);
  char *grand = g_path_get_basename(up);
  gboolean ok = g_str_has_prefix(base, "TEST-") && g_str_has_suffix(base, ".xml") && strcmp(grand, "test-results") == 0;

  g_free(grand);
  g_free(base);
  g_free(up);
  g_free(dir);
  return ok;
}

char *test_helper_junit_report(const char *dir, gboolean maven, gint64 since)
{
  GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
  GString *report = g_string_new("<testsuites>\n");

  walk(dir, ".", FALSE, maven ? maven_report : gradle_report, files);
  for (guint i = 0; i < files->len; i++) {
    char *path = g_build_filename(dir, (const char *)files->pdata[i] + 2, NULL), *text = NULL;
    GStatBuf st;
    if (g_stat(path, &st) == 0 && (gint64)st.st_mtime >= since && g_file_get_contents(path, &text, NULL, NULL)) {
      char **lines = g_strsplit(text, "\n", -1);
      for (int l = 0; lines[l]; l++) /* sed '/^<?xml/d': the documents' own headers go */
        if (!g_str_has_prefix(lines[l], "<?xml") && (lines[l][0] || lines[l + 1]))
          g_string_append_printf(report, "%s\n", lines[l]);
      g_strfreev(lines);
    }
    g_free(text);
    g_free(path);
  }
  g_ptr_array_free(files, TRUE);
  g_string_append(report, "</testsuites>\n");
  return g_string_free(report, FALSE);
}

/* The project's wrapper when it has one (Windows: mvnw.cmd, gradlew.bat), else program. */
static char *wrapper(const char *unix_name, const char *windows_name, const char *program)
{
#ifdef G_OS_WIN32
  const char *name = windows_name;
  (void)unix_name;
#else
  const char *name = unix_name;
  (void)windows_name;
#endif
  char *path = g_build_filename(".", name, NULL);

  if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
    char *full = g_canonicalize_filename(path, NULL);
    g_free(path);
    return full;
  }
  g_free(path);
  return g_strdup(program);
}

/* frameworks.c's junit_run_script. */
static int junit_run(int argc, char **argv)
{
  const char *report = argv[1], *tests = argv[2], *port = argv[3];
  gboolean maven = g_file_test("pom.xml", G_FILE_TEST_IS_REGULAR);
  char *jdwp = g_strdup_printf("-agentlib:jdwp=transport=dt_socket,server=y,suspend=y,address=localhost:%s", port);
  char *init = g_strconcat(report, ".gradle", NULL);
  GPtrArray *command = g_ptr_array_new_with_free_func(g_free);
  gint64 since = g_get_real_time() / G_USEC_PER_SEC;
  int status;

  if (maven) {
    g_ptr_array_add(command, wrapper("mvnw", "mvnw.cmd", "mvn"));
    g_ptr_array_add(command, g_strdup("-B"));
    g_ptr_array_add(command, g_strdup("test"));
    if (*tests)
      g_ptr_array_add(command, g_strconcat("-Dtest=", tests, NULL));
    if (*port)
      g_ptr_array_add(command, g_strconcat("-Dmaven.surefire.debug=", jdwp, NULL));
    g_ptr_array_add(command, g_strdup("-Dsurefire.failIfNoSpecifiedTests=false"));
    g_ptr_array_add(command, g_strdup("-DfailIfNoTests=false"));
  } else {
    g_ptr_array_add(command, wrapper("gradlew", "gradlew.bat", "gradle"));
    g_ptr_array_add(command, g_strdup("--console=plain"));
    g_ptr_array_add(command, g_strdup("cleanTest")); /* an up-to-date test task would not run */
    g_ptr_array_add(command, g_strdup("test"));
    if (*port) {
      char *script = g_strdup_printf("allprojects { tasks.withType(Test).configureEach { jvmArgs \"%s\"; "
                                     "maxParallelForks = 1 } }\n",
                                     jdwp);
      g_file_set_contents(init, script, -1, NULL);
      g_free(script);
      g_ptr_array_add(command, g_strdup("-I"));
      g_ptr_array_add(command, g_strdup(init));
    }
    for (int i = 4; i < argc; i++)
      g_ptr_array_add(command, g_strdup(argv[i]));
  }
  g_ptr_array_add(command, NULL);
  status = run((char **)command->pdata, NULL);
  char *text = test_helper_junit_report(".", maven, since);
  g_file_set_contents(report, text, -1, NULL);
  g_free(text);
  g_remove(init);
  g_ptr_array_free(command, TRUE);
  g_free(init);
  g_free(jdwp);
  return status;
}

/* ctest-run, gtest-list --------------------------------------------------------------------------- */

/* frameworks.c's CTest command: build first, as Build would; GoogleTest programs write their results to
 * REPORT.gtest/ too, FILTER their cases. */
static int ctest_run(int argc, char **argv)
{
  const char *dir = argv[1], *report = argv[2], *regex = argc > 3 ? argv[3] : "", *filter = argc > 4 ? argv[4] : "";
  char *build[] = { "cmake", "--build", (char *)dir, NULL };
  int status = run(build, NULL);

  if (status)
    return status;
  char **env = g_get_environ(), *output = g_strdup_printf("json:%s.gtest/", report);
  env = g_environ_setenv(env, "GTEST_OUTPUT", output, TRUE);
  if (*filter)
    env = g_environ_setenv(env, "GTEST_FILTER", filter, TRUE);
  /* -C Debug: a Visual Studio build has configurations, and runs no test without one (Build's: Debug) */
  char *ctest[] = { "ctest",          "--test-dir",   (char *)dir,          "-C",          "Debug",
                    "--output-junit", (char *)report, *regex ? "-R" : NULL, (char *)regex, NULL };
  status = run(ctest, env);
  g_free(output);
  g_strfreev(env);
  return status;
}

gboolean test_helper_is_gtest(const char *bytes, gsize length)
{
  static const char *const marks[] = { "gtest_list_tests", "libgtest", "_ZN7testing8internal" };

  for (gsize m = 0; m < G_N_ELEMENTS(marks); m++) {
    gsize n = strlen(marks[m]);
    for (const char *p = bytes; p && length >= n && p <= bytes + length - n;) {
      p = memchr(p, marks[m][0], bytes + length - n + 1 - p);
      if (!p)
        break;
      if (memcmp(p, marks[m], n) == 0)
        return TRUE;
      p++;
    }
  }
  return FALSE;
}

/* frameworks.c's GoogleTest check: a program linked with GoogleTest (its help text, its library or its
 * mangled names) lists its cases; any other exits with 1. */
static int gtest_list(int argc, char **argv)
{
  char *bytes = NULL;
  gsize length = 0;
  gboolean gtest = g_file_get_contents(argv[1], &bytes, &length, NULL) && test_helper_is_gtest(bytes, length);

  g_free(bytes);
  if (!gtest)
    return 1;
  GPtrArray *command = g_ptr_array_new();
  for (int i = 1; i < argc; i++)
    g_ptr_array_add(command, argv[i]);
  g_ptr_array_add(command, "--gtest_list_tests");
  g_ptr_array_add(command, NULL);
  int status = run((char **)command->pdata, NULL);
  g_ptr_array_free(command, TRUE);
  return status;
}

int test_helper(int argc, char **argv)
{
  const char *name = argc > 0 ? argv[0] : "";

  if (strcmp(name, "junit-list") == 0 && argc == 2)
    return junit_list(argv[1]);
  if (strcmp(name, "junit-run") == 0 && argc >= 4)
    return junit_run(argc, argv);
  if (strcmp(name, "ctest-run") == 0 && argc >= 3)
    return ctest_run(argc, argv);
  if (strcmp(name, "gtest-list") == 0 && argc >= 2)
    return gtest_list(argc, argv);
  g_printerr("t-code: --test-helper %s: not a helper, or wrong arguments\n", name);
  return 2;
}
