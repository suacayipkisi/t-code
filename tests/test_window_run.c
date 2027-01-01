#define _DEFAULT_SOURCE /* kill() under -std=c23 with musl */
/*
 * A whole t-code window: running and debugging: scripts, tests and projects, gdb and a plugin's debug adapter, disassembly
 * (whole_window.h). Needs a display; skipped without one.
 */
#include "whole_window.h"

/* What a Build or Run command prints, run by sh as the shell would; on Windows it is a cmd script
 * (batch.c), run by cmd from a file. */
static char *shell_output(const char *command)
{
#ifdef G_OS_WIN32
  if (g_str_has_prefix(command, "@echo off")) {
    char *script = g_strdup_printf("%s/test-run.cmd", g_get_user_runtime_dir()), *text = NULL;
    char *cmd[] = { "cmd", "/d", "/c", g_strdelimit(g_strdup(script), "/", '\\'), NULL };

    g_assert_true(g_file_set_contents(script, command, -1, NULL));
    g_assert_true(g_spawn_sync(NULL, cmd, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &text,
                               NULL, NULL, NULL));
    char **lines = g_strsplit(text, "\r\n", -1);
    g_free(text);
    text = g_strjoinv("\n", lines);
    g_strfreev(lines);
    g_unlink(script);
    g_free(cmd[3]);
    g_free(script);
    return text;
  }
#endif
  char *argv[] = { "sh", "-c", (char *)command, NULL }, *out = NULL;

  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL,
                             NULL, NULL));
  return out;
}

static char *command_for(const char *path, gboolean and_run)
{
  open_file(&app, path);
  run_for(200);
  return project_command(&app, and_run);
}

static char *test_command_for(const char *path)
{
  open_file(&app, path);
  run_for(200);
  return project_test_command(&app);
}

/* How F5 debugs the current file's project. */
static DebugWay debug_way(void)
{
  DebugPlan plan = project_debug_plan(&app);
  DebugWay way = plan.way;

  debug_plan_clear(&plan);
  return way;
}

/* A script runs with its interpreter (a Python file in a folder with a Makefile too), Build checks
 * its syntax; an executable with "#!" runs itself; C still goes to make. */
static void test_run_scripts(void)
{
  char *dir = g_build_filename(app.project.root, "run scripts", NULL); /* a space: the paths are quoted */
  char *makefile = g_build_filename(dir, "Makefile", NULL), *py = g_build_filename(dir, "it's.py", NULL);
  char *bad = g_build_filename(dir, "bad.py", NULL), *tool = g_build_filename(dir, "tool", NULL);
  char *c = g_build_filename(dir, "main.c", NULL), *command, *out, *summary;

  g_mkdir_with_parents(dir, 0755);
  g_assert_true(g_file_set_contents(makefile, "all:\n\techo made\n", -1, NULL));
  g_assert_true(g_file_set_contents(py, "import os\nprint('ran in', os.path.basename(os.getcwd()))\n", -1, NULL));
  g_assert_true(g_file_set_contents(bad, "def f(:\n", -1, NULL));
  g_assert_true(g_file_set_contents(tool, "#!/bin/sh\necho tool ran\n", -1, NULL));
  g_chmod(tool, 0755);
  g_assert_true(g_file_set_contents(c, "int main(void) { return 0; }\n", -1, NULL));

  command = command_for(py, TRUE);
  DebugPlan plan = project_debug_plan(&app); /* debugpy runs it in its folder, no build */
  g_assert_cmpint(plan.way, ==, DEBUG_PYTHON);
  g_assert_cmpstr(plan.program, ==, py);
  g_assert_null(plan.module);
  g_assert_cmpstr(plan.cwd, ==, dir);
  debug_plan_clear(&plan);
  summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "python3: it's.py");
  g_free(summary);
  if (g_find_program_in_path("python3")) {
    out = shell_output(command);
    g_assert_cmpstr(out, ==, "ran in run scripts\n"); /* in the file's folder */
    g_free(out);
    g_free(command);
    command = project_command(&app, FALSE);
    out = shell_output(command);
    g_assert_cmpstr(out, ==, "t-code: no syntax errors\n");
    g_free(out);
    g_free(command);
    command = command_for(bad, FALSE);
    out = shell_output(command);
    g_assert_cmpstr(out, ==, ""); /* the error goes to stderr */
    g_free(out);
  }
  g_free(command);

#ifndef G_OS_WIN32 /* no executable bit there: a file without an extension is no program */
  command = command_for(tool, TRUE);
  out = shell_output(command);
  g_assert_cmpstr(out, ==, "tool ran\n");
  g_free(out);
  g_free(command);
#endif

  command = command_for(c, TRUE);
  g_assert_cmpint(debug_way(), ==, DEBUG_BUILT);
  g_assert_nonnull(strstr(command, "make"));
  g_free(command);

  close_all_tabs(&app);
  run_for(100);
  for (const char *const *f = (const char *const[]){ makefile, py, bad, tool, c, NULL }; *f; f++)
    g_unlink(*f);
  g_rmdir(dir);
  g_free(c);
  g_free(tool);
  g_free(bad);
  g_free(py);
  g_free(makefile);
  g_free(dir);
}

/* Configured and conventional project test commands run in the integrated shell's working tree. */
static void test_run_tests(void)
{
#ifdef G_OS_WIN32
  g_test_skip("the sh commands: Windows' cmd scripts are test_batch.c's");
  return;
#endif
  char *root = g_build_filename(app.project.root, "run tests", NULL);
  char *task_root = g_build_filename(root, "task project", NULL);
  char *make_root = g_build_filename(root, "make project", NULL);
  char *cmake_root = g_build_filename(root, "cmake project", NULL);
  char *meson_root = g_build_filename(root, "meson project", NULL);
  char *node_root = g_build_filename(root, "node project", NULL);
  char *go_root = g_build_filename(root, "go project", NULL);
  char *cargo_root = g_build_filename(root, "cargo project", NULL);
  char *python_root = g_build_filename(root, "python project", NULL);
  char *maven_root = g_build_filename(root, "maven project", NULL);
  char *gradle_root = g_build_filename(root, "gradle project", NULL);
  char *node_empty_root = g_build_filename(root, "node without tests", NULL);
  char *fake_bin = g_build_filename(root, "bin", NULL);
  char *saved_path = g_strdup(g_getenv("PATH")), *path_env;
  char *path, *command, *output, *work_dir;

  work_dir = g_build_filename(task_root, "work", NULL);
  g_mkdir_with_parents(work_dir, 0755);
  g_free(work_dir);
  g_free(put(task_root, ".t-code/tasks.json",
             "{\"default\":\"tests\",\"profiles\":{\"tests\":{\"test\":\"pwd\",\"cwd\":\"work\"}}}", 0644));
  path = put(task_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  output = shell_output(command);
  char *expected = g_strdup_printf("%s/work\n", task_root);
  g_assert_cmpstr(output, ==, expected);
  g_free(expected);
  char *folder = project_run_folder(&app); /* F5's program starts where Run's does: the profile's cwd */
  expected = g_strdup_printf("%s/work", task_root);
  g_assert_cmpstr(folder, ==, expected);
  g_free(expected);
  g_free(folder);
  g_free(output);
  g_free(command);
  g_free(path);
  path = put(root, "single.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "no test runner detected for this file"));
  g_assert_nonnull(strstr(command, "; false"));
  g_free(command);
  g_free(path);

  g_free(put(make_root, "Makefile", "test:\n\t@echo make-test\n", 0644));
  path = put(make_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  output = shell_output(command);
  g_assert_cmpstr(output, ==, "make-test\n");
  g_free(output);
  g_free(command);
  g_free(path);
  g_free(put(fake_bin, "ctest", "#!/bin/sh\nexit 0\n", 0755));
  g_free(put(fake_bin, "meson", "#!/bin/sh\nexit 0\n", 0755));
  path_env = g_strdup_printf("%s" G_SEARCHPATH_SEPARATOR_S "%s", fake_bin, saved_path ? saved_path : "");
  g_setenv("PATH", path_env, TRUE);

  g_free(put(cmake_root, "CMakeLists.txt", "cmake_minimum_required(VERSION 3.16)\nproject(test_runner NONE)\n", 0644));
  path = put(cmake_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "cmake --build"));
  g_assert_nonnull(strstr(command, "ctest -N"));
  g_assert_nonnull(strstr(command, "ctest --output-on-failure"));
  g_assert_nonnull(strstr(command, "Total Tests: [1-9]"));
  g_free(command);
  g_free(path);
  g_free(put(meson_root, "meson.build", "project('demo', 'c')\nexecutable('demo', 'src/main.c')\n", 0644));
  path = put(meson_root, "src/main.c", "int main(void) { return 0; }\n", 0644);
  command = command_for(path, FALSE);
  g_assert_nonnull(strstr(command, "meson setup"));
  g_assert_nonnull(strstr(command, "meson compile -C"));
  g_assert_nonnull(strstr(command, "--buildtype=debug"));
  g_free(command);
  command = command_for(path, TRUE);
  g_assert_nonnull(strstr(command, "No executable in Meson build/"));
  g_assert_nonnull(strstr(command, "meson-private"));
  g_free(command);
  char *summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "Meson: meson project");
  g_free(summary);
  g_assert_cmpint(debug_way(), ==, DEBUG_BUILT);
  command = project_test_command(&app);
  g_assert_nonnull(strstr(command, "meson test -C"));
  g_free(command);
  g_setenv("PATH", saved_path ? saved_path : "", TRUE);
  g_free(path_env);
  g_free(path);

  g_free(put(node_root, "package.json", "{\"scripts\":{\"test\":\"echo node-test\"}}\n", 0644));
  path = put(node_root, "src/index.js", "console.log('app')\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "npm test"));
  g_free(command);
  g_free(path);
  g_free(put(node_empty_root, "package.json", "{\"name\":\"without-tests\"}\n", 0644));
  path = put(node_empty_root, "index.js", "console.log('app')\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "no test script in package.json"));
  g_assert_nonnull(strstr(command, "; false"));
  g_free(command);
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) { /* its quotes reach the shell */
    g_free(put(fake_bin, "npm", "#!/bin/sh\n", 0755));                            /* it may not be installed */
    path_env = g_strdup_printf("%s" G_SEARCHPATH_SEPARATOR_S "%s", fake_bin, saved_path ? saved_path : "");
    g_setenv("PATH", path_env, TRUE);
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    command = test_command_for(path);
    i18n_load_file(NULL);
    output = shell_output(command);
    g_setenv("PATH", saved_path ? saved_path : "", TRUE);
    g_free(path_env);
    g_assert_cmpstr(output, ==, "t-code: package.json'da test script'i yok\n");
    g_free(output);
    g_free(command);
  }
  g_free(path);

  g_free(put(go_root, "go.mod", "module example.test/demo\n\ngo 1.22\n", 0644));
  path = put(go_root, "main.go", "package main\nfunc main() {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "go test ./..."));
  g_free(command);
  g_free(path);

  g_free(put(cargo_root, "Cargo.toml", "[package]\nname=\"demo\"\nversion=\"0.1.0\"\n", 0644));
  path = put(cargo_root, "src/main.rs", "fn main() {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "cargo test"));
  g_free(command);
  g_free(path);

  g_free(put(python_root, "pyproject.toml", "[project]\nname = \"demo\"\n", 0644));
  path = put(python_root, "main.py", "print('app')\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "-m pytest"));
  g_free(command);
  g_free(path);
  g_free(put(maven_root, "pom.xml", "<project><modelVersion>4.0.0</modelVersion></project>\n", 0644));
  path = put(maven_root, "src/main/java/App.java", "class App {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "mvn test"));
  g_free(command);
  g_free(path);

  g_free(put(gradle_root, "build.gradle", "", 0644));
  path = put(gradle_root, "src/main/java/App.java", "class App {}\n", 0644);
  command = test_command_for(path);
  g_assert_nonnull(strstr(command, "gradle test"));
  g_free(command);
  g_free(path);

  close_all_tabs(&app);
  run_for(100);
  char *argv[] = { "rm", "-rf", root, NULL };
  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(python_root);
  g_free(cargo_root);
  g_free(go_root);
  g_free(node_root);
  g_free(gradle_root);
  g_free(maven_root);
  g_free(node_empty_root);
  g_free(cmake_root);
  g_free(make_root);
  g_free(task_root);
  g_free(meson_root);
  g_free(saved_path);
  g_free(fake_bin);
  g_free(root);
}

/* Whether Run's command for path contains part (and, when program is installed, what running it
 * prints contains output); F5 debugs Rust as it is built, Python and Go with their own debuggers. */
static void check_run(const char *path, const char *part, const char *program, const char *output)
{
  char *command = command_for(path, TRUE), *found = program ? g_find_program_in_path(program) : NULL;

  g_assert_cmpint(debug_way(), ==,
                  g_str_has_suffix(path, ".rs")   ? DEBUG_BUILT
                  : g_str_has_suffix(path, ".py") ? DEBUG_PYTHON
                  : g_str_has_suffix(path, ".go") ? DEBUG_GO
                                                  : DEBUG_CANNOT);
  if (!strstr(command, part))
    g_error("%s: no \"%s\" in: %s", path, part, command);
  if (found && output) {
    char *out = shell_output(command);
    if (!strstr(out, output))
      g_error("%s printed \"%s\", not \"%s\"", command, out, output);
    g_free(out);
  }
  g_free(found);
  g_free(command);
}

/* Other languages' files run in their own projects: Python from its root (its packages import, its
 * venv's python), Node's start script, Cargo's binary, Go's package, Maven's class, Gradle's wrapper. */
static void test_run_projects(void)
{
#ifdef G_OS_WIN32
  g_test_skip("the sh commands: Windows' cmd scripts are test_batch.c's");
  return;
#endif
  char *root = g_build_filename(app.project.root, "run projects", NULL), *path, *summary;
  char *py = g_build_filename(root, "py", NULL), *node = g_build_filename(root, "node", NULL);
  char *cargo = g_build_filename(root, "cargo", NULL), *other = g_build_filename(root, "other", NULL);

  g_free(put(py, "pyproject.toml", "[project]\nname = \"demo\"\n", 0644));
  g_free(put(py, "mypkg/__init__.py", "", 0644));
  g_free(put(py, "mypkg/util.py", "NAME = 'util'\n", 0644));
  path = put(py, "scripts/main.py",
             "import os\nfrom mypkg import util\nprint(util.NAME, os.path.basename(os.getcwd()))\n", 0644);
  check_run(path, "PYTHONPATH=", "python3", "util py\n"); /* from the root, its package found */
  g_free(path);
  /* in a package: as a module, so its relative imports work */
  path = put(py, "mypkg/tool.py", "from .util import NAME\nprint('tool', NAME)\n", 0644);
  check_run(path, "-m 'mypkg.tool'", "python3", "tool util\n");
  g_free(path);
  path = g_build_filename(py, "scripts", "main.py", NULL);
  g_free(put(py, ".venv/pyvenv.cfg", "home = /usr/bin\n", 0644));
  g_free(put(py, ".venv/bin/python", "#!/bin/sh\necho venv python\n", 0755));
  check_run(path, ".venv/bin/python", "sh", "venv python\n");
  summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "python (.venv): main.py");
  g_free(summary);
  /* the interpreter picked for the project wins ("Python: Select Interpreter…") */
  g_free(put(py, "tools/pyvenv.cfg", "home = /usr/bin\n", 0644));
  char *picked = put(py, "tools/bin/python", "#!/bin/sh\necho picked python\n", 0755);
  toolchain_set(&app, "python", picked);
  check_run(path, "tools/bin/python", "sh", "picked python\n");
  summary = project_summary(&app);
  g_assert_cmpstr(summary, ==, "python (tools): main.py");
  g_free(summary);
  toolchain_set(&app, "python", NULL);
  g_free(picked);
  g_free(path);

  g_free(put(node, "package.json", "{ \"scripts\": { \"start\": \"node index.js\" } }\n", 0644));
  g_free(put(node, "index.js", "console.log('started')\n", 0644));
  path = put(node, "lib/util.js", "module.exports = 1\n", 0644); /* not the program: the start script runs */
  check_run(path, "npm run start", "npm", "started\n");
  g_free(put(node, "pnpm-lock.yaml", "", 0644));
  check_run(path, "pnpm run start", NULL, NULL);
  g_free(path);
  path = put(other, "plain/package.json", "{ \"name\": \"plain\" }\n", 0644);
  g_free(path);
  path = put(other, "plain/tool.js", "console.log('tool')\n", 0644); /* no start script: the file */
  check_run(path, "node ", "node", "tool\n");
  g_free(path);

  g_free(put(cargo, "Cargo.toml", "[package]\nname = \"demo\"\nversion = \"0.1.0\"\nedition = \"2021\"\n", 0644));
  g_free(put(cargo, "src/main.rs", "fn main() { println!(\"main ran\"); }\n", 0644));
  path = put(cargo, "src/bin/other.rs", "fn main() { println!(\"other ran\"); }\n", 0644);
  check_run(path, "cargo run --bin 'other'", "cargo", "other ran\n");
  /* the picked features and target ("Rust: Select Features…" / "Select Target…") */
  toolchain_set(&app, "rust-features", "json,tls");
  toolchain_set(&app, "rust-target", "wasm32-unknown-unknown");
  check_run(path, "cargo run --bin 'other' --features 'json,tls' --target 'wasm32-unknown-unknown'", NULL, NULL);
  toolchain_set(&app, "rust-features", "all");
  toolchain_set(&app, "rust-target", NULL);
  check_run(path, "cargo run --bin 'other' --all-features)", NULL, NULL);
  toolchain_set(&app, "rust-features", NULL);
  g_free(path);
  /* a library in a workspace: cargo runs the workspace's program */
  g_free(put(other, "ws/Cargo.toml", "[workspace]\nmembers = [\"app\", \"lib\"]\nresolver = \"2\"\n", 0644));
  g_free(put(other, "ws/app/Cargo.toml", "[package]\nname = \"app\"\nversion = \"0.1.0\"\nedition = \"2021\"\n", 0644));
  g_free(put(other, "ws/app/src/main.rs", "fn main() { println!(\"app ran\"); }\n", 0644));
  g_free(put(other, "ws/lib/Cargo.toml", "[package]\nname = \"lib\"\nversion = \"0.1.0\"\nedition = \"2021\"\n", 0644));
  path = put(other, "ws/lib/src/lib.rs", "pub fn f() {}\n", 0644);
  check_run(path, "/ws' && cargo run", "cargo", "app ran\n");
  g_free(path);
  path = put(other, "alone.rs", "fn main() { println!(\"alone ran\"); }\n", 0644);
  check_run(path, "rustc", "rustc", "alone ran\n");
  g_free(path);

  g_free(put(other, "go/go.mod", "module demo\n\ngo 1.22\n", 0644));
  path = put(other, "go/cmd/demo/main.go", "package main\n\nfunc main() {}\n", 0644);
  check_run(path, "go run .", NULL, NULL);
  g_free(path);
  g_free(put(other, "maven/pom.xml", "<project/>\n", 0644));
  path = put(other, "maven/src/main/java/com/example/App.java", "package com.example;\n\npublic class App {}\n", 0644);
  check_run(path, "java -cp target/classes 'com.example.App'", NULL, NULL);
  g_free(path);
  g_free(put(other, "gradle/build.gradle", "", 0644));
  g_free(put(other, "gradle/gradlew", "#!/bin/sh\n", 0755));
  path = put(other, "gradle/src/main/java/App.java", "public class App {}\n", 0644);
  check_run(path, "./gradlew run", NULL, NULL);
  g_free(path);

  close_all_tabs(&app);
  run_for(100);
  char *argv[] = { "rm", "-rf", root, NULL };
  g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL));
  g_free(other);
  g_free(cargo);
  g_free(node);
  g_free(py);
  g_free(root);
}

/* Debugging ------------------------------------------------------------------------------------ */

static gboolean stopped_at(gconstpointer line)
{
  return app.debug.stop_path && app.debug.stop_line == GPOINTER_TO_INT(line);
}

/* Waits (gdb takes a moment to start) until the program stopped at line, and checks it did. */
static void wait_stop(int line)
{
  gint64 end = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

  while (!stopped_at(GINT_TO_POINTER(line)) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpint(app.debug.stop_line, ==, line);
}

/* Waits until list() (the Variables or the Watch) holds line ("m = 6*"). */
static void wait_line(char *(*list)(void), const char *line)
{
  gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  char *text = NULL;

  do {
    g_free(text);
    g_main_context_iteration(NULL, FALSE);
    text = list();
  } while (!strstr(text, line) && g_get_monotonic_time() < end);
  if (!strstr(text, line))
    g_error("no \"%s\" in:\n%s", line, text);
  g_free(text);
}

static void wait_variable(const char *line)
{
  wait_line(debug_view_variables_text, line);
}

static void wait_end(void)
{
  gint64 end = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;

  while (debug_active(&app) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_false(debug_active(&app));
}

/* A plugin's debugger listening on a TCP port (java-debug's way), played by a thread: it answers each
 * request, stops at the first breakpoint after configurationDone, and names its scope "Local". */
typedef struct {
  GSocketListener *listener;
  char *path; /* the source file the stack names */
} FakeAdapter;

static void fake_adapter_send(GOutputStream *out, const char *json)
{
  char *message = g_strdup_printf("Content-Length: %zu\r\n\r\n%s", strlen(json), json);

  g_output_stream_write_all(out, message, strlen(message), NULL, NULL, NULL);
  g_free(message);
}

static gpointer fake_adapter(gpointer data)
{
  FakeAdapter *fake = data;
  GSocketConnection *connection = g_socket_listener_accept(fake->listener, NULL, NULL, NULL);
  GDataInputStream *in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
  GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
  int seq = 100;

  for (;;) {
    gsize length = 0;
    char *line;
    while ((line = g_data_input_stream_read_line(in, NULL, NULL, NULL)) && *g_strstrip(line)) {
      if (g_str_has_prefix(line, "Content-Length:"))
        length = (gsize)g_ascii_strtoull(line + 15, NULL, 10);
      g_free(line);
    }
    if (!line)
      break;
    g_free(line);
    char *text = g_malloc0(length + 1);
    if (!g_input_stream_read_all(G_INPUT_STREAM(in), text, length, NULL, NULL, NULL)) {
      g_free(text);
      break;
    }
    JsonNode *message = json_from_string(text, NULL);
    const char *command = json_string_at(message, "command");
    const char *body = "{}";
    char *owned = NULL;
    if (g_strcmp0(command, "setBreakpoints") == 0)
      body = "{\"breakpoints\":[{\"id\":1,\"verified\":true,\"line\":5}]}";
    else if (g_strcmp0(command, "threads") == 0)
      body = "{\"threads\":[{\"id\":1,\"name\":\"main\"}]}";
    else if (g_strcmp0(command, "stackTrace") == 0) {
      char *quoted = json_quote(fake->path);
      body = owned = g_strdup_printf("{\"stackFrames\":[{\"id\":1,\"name\":\"App.twice(int)\",\"line\":5,\"column\":1,"
                                     "\"source\":{\"name\":\"App.java\",\"path\":%s}}],\"totalFrames\":1}",
                                     quoted);
      g_free(quoted);
    } else if (g_strcmp0(command, "scopes") == 0)
      body = "{\"scopes\":[{\"name\":\"Local\",\"variablesReference\":3,\"expensive\":false}]}";
    else if (g_strcmp0(command, "variables") == 0)
      body = "{\"variables\":[{\"name\":\"n\",\"value\":\"21\",\"type\":\"int\",\"variablesReference\":0}]}";
    char *quoted = json_quote(command ? command : "");
    char *reply = g_strdup_printf("{\"seq\":%d,\"type\":\"response\",\"request_seq\":%" G_GINT64_FORMAT
                                  ",\"command\":%s,\"success\":true,\"body\":%s}",
                                  ++seq, json_int_at(message, "seq", 0), quoted, body);
    fake_adapter_send(out, reply);
    if (g_strcmp0(command, "initialize") == 0)
      fake_adapter_send(out, "{\"seq\":1,\"type\":\"event\",\"event\":\"initialized\"}");
    else if (g_strcmp0(command, "configurationDone") == 0)
      fake_adapter_send(out, "{\"seq\":2,\"type\":\"event\",\"event\":\"stopped\",\"body\":{\"reason\":"
                             "\"breakpoint\",\"threadId\":1}}");
    gboolean done = g_strcmp0(command, "disconnect") == 0 || g_strcmp0(command, "continue") == 0;
    if (g_strcmp0(command, "continue") == 0) /* java-debug's way: "exited" twice */
      for (int i = 0; i < 2; i++)
        fake_adapter_send(out, "{\"seq\":4,\"type\":\"event\",\"event\":\"exited\",\"body\":{\"exitCode\":0}}");
    if (done)
      fake_adapter_send(out, "{\"seq\":3,\"type\":\"event\",\"event\":\"terminated\"}");
    g_free(reply);
    g_free(quoted);
    g_free(owned);
    json_node_unref(message);
    g_free(text);
    if (done)
      break;
  }
  g_object_unref(in);
  g_object_unref(connection);
  return NULL;
}

/* debug-start with a debugger listening on a port: it stops where it says, its "Local" scope's
 * variables show, Stop ends it; again, and Continue runs it to its end, said once. */
static void test_debugging_plugin_adapter(void)
{
  FakeAdapter fake = { g_socket_listener_new(), g_build_filename(app.project.root, "App.java", NULL) };
  GError *error = NULL;
  guint16 port = listen_loopback(fake.listener, &error);

  g_assert_no_error(error);
  g_assert_true(
      g_file_set_contents(fake.path, "class App {\n\n\n\n  int twice(int n) { return n * 2; }\n}\n", -1, NULL));
  GThread *thread = g_thread_new("adapter", fake_adapter, &fake);
  TapiConn c = tapi_connect("hello tapi_1");
  char *request = g_strdup_printf("debug-start {\"name\":\"Fake\",\"adapter-id\":\"java\",\"connect\":\"127.0.0.1:%u\","
                                  "\"arguments\":{\"mainClass\":\"App\"}}",
                                  port);
  tapi_expect(&c, request, "ok");
  g_assert_true(debug_active(&app));
  tapi_expect(&c, request, "error busy a debugging session runs already");
  wait_stop(5);
  g_assert_cmpstr(app.debug.stop_path, ==, fake.path);
  wait_variable("n = 21\n");
  debug_stop(&app);
  wait_end();
  g_thread_join(thread);

  thread = g_thread_new("adapter", fake_adapter, &fake);
  tapi_expect(&c, request, "ok");
  wait_stop(5);
  debug_start_or_continue(&app);
  wait_end();
  g_thread_join(thread);
  /* this run's lines: after its "▶"; the end comes a moment later, and only once */
  gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC, settled = 0;
  char *said = NULL;
  const char *run = NULL, *first = NULL;
  while (g_get_monotonic_time() < until && (!first || g_get_monotonic_time() < settled)) {
    g_main_context_iteration(NULL, FALSE);
    g_free(said);
    said = vte_terminal_get_text_format(app.debug.term, VTE_FORMAT_TEXT);
    run = g_strrstr(said, "▶ Fake");
    if (!first && run && (first = strstr(run, "exited with code 0")))
      settled = g_get_monotonic_time() + G_USEC_PER_SEC / 2; /* a second one would come by then */
    else if (first && run)
      first = strstr(run, "exited with code 0");
  }
  g_assert_nonnull(first);
  g_assert_null(strstr(first + 1, "exited with code 0"));
  g_free(said);
  tapi_close(&c);
  close_everything();
  g_free(request);
  g_unlink(fake.path);
  g_free(fake.path);
  g_socket_listener_close(fake.listener);
  g_object_unref(fake.listener);
}

/* F5's list of a Makefile project's programs: what a build made, not a script or a library. */
static void test_debug_program_list(void)
{
#ifdef G_OS_WIN32
  static const char program[] = "MZ\x90", *const names[] = { "prog.exe", "run.cmd", "lib.dll" };
#else
  static const char program[] = "\x7f"
                                "ELF",
                    *const names[] = { "prog", "run.sh", "lib.so" };
#endif
  char *paths[G_N_ELEMENTS(names)];

  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    paths[i] = g_build_filename(app.project.root, names[i], NULL);
    g_assert_true(g_file_set_contents(paths[i], i == 1 ? "#!/bin/sh\n" : program, -1, NULL));
    g_assert_cmpint(g_chmod(paths[i], 0755), ==, 0);
  }
  debug_select_program(&app);
  run_until(entry_focused, NULL);
  run_for(50);
  GtkListBox *list = GTK_LIST_BOX(find_widget(app.layout.search_bar, GTK_TYPE_LIST_BOX, NULL, NULL));
  g_assert_cmpstr(first_row_label(list), ==, names[0]);
  g_assert_null(gtk_list_box_get_row_at_index(list, 1));
  g_signal_emit_by_name(focused_entry(), "stop-search");
  run_for(50);
  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    g_unlink(paths[i]);
    g_free(paths[i]);
  }
}

/* A program built with -g runs under gdb: it stops at a breakpoint, which the editor shows; it steps
 * over, out, on to a breakpoint put in while it is stopped, and to its end; Stop ends it at once. */
static void test_debugging(void)
{
  static const char source[] = "#include <stdio.h>\n"        /* 1 */
                               "static int twice(int n)\n"   /* 2 */
                               "{\n"                         /* 3 */
                               "  int m = n * 2;\n"          /* 4 */
                               "  return m;\n"               /* 5 */
                               "}\n"                         /* 6 */
                               "int main(void)\n"            /* 7 */
                               "{ int b[3] = { 1, 2, 3 };\n" /* 8 */
                               "  int a = twice(3);\n"       /* 9 */
                               "  printf(\"%d\\n\", a);\n"   /* 10 */
                               "  return 0;\n"               /* 11 */
                               "}\n";                        /* 12 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "prog.c", NULL),
       *exe = g_build_filename(app.project.root, "prog", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 3); /* line 4 */

  debug_launch(&app, exe);
  g_assert_true(debug_active(&app));
  wait_stop(4);
  g_assert_cmpstr(app.debug.stop_path, ==, path);
  wait_variable("n = 3\n");
  wait_variable("m = "); /* its value before the step, garbage */
  char *stack = debug_view_stack_text();
  g_assert_cmpstr(stack, ==, "twice prog.c:4\nmain prog.c:9\n");
  g_free(stack);
  debug_step_over(&app);
  wait_stop(5);
  wait_variable("m = 6*\n"); /* changed since the last pause */
  wait_variable("n = 3\n");  /* not changed */
  debug_step_out(&app);
  wait_stop(9);
  wait_variable("b = {1, 2, 3}\n"); /* an array's value, made from its elements */
  breakpoint_toggle(tab, 9);        /* line 10, while stopped: gdb hears of it */
  debug_start_or_continue(&app);
  wait_stop(10);
  debug_start_or_continue(&app);
  wait_end();
  g_assert_null(app.debug.stop_path);

  debug_launch(&app, exe); /* again, and Stop while it is stopped */
  wait_stop(4);
  debug_stop(&app);
  wait_end();

  breakpoints_remove_all(&app);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

static int debugged_again;

static void debug_again(App *t G_GNUC_UNUSED)
{
  debugged_again++;
}

/* A test's program runs under gdb with its arguments, in the folder given; Restart asks the test's own
 * way of starting again instead of F5's build. */
static void test_debugging_arguments(void)
{
  static const char source[] = "#include <string.h>\n"                                /* 1 */
                               "int main(int argc, char **argv)\n"                    /* 2 */
                               "{\n"                                                  /* 3 */
                               "  int chosen = 0;\n"                                  /* 4 */
                               "  if (argc > 1 && strcmp(argv[1], \"--yes\") == 0)\n" /* 5 */
                               "    chosen = 1;\n"                                    /* 6 */
                               "  return !chosen;\n"                                  /* 7 */
                               "}\n";                                                 /* 8 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "args.c", NULL),
       *exe = g_build_filename(app.project.root, "args", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  const char *args[] = { "--yes", NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 5); /* line 6: only with --yes */

  debugged_again = 0;
  debug_launch_test(&app, exe, args, app.project.root, debug_again);
  g_assert_true(debug_active(&app));
  wait_stop(6);
  debug_restart(&app);
  wait_end();
  g_assert_cmpint(debugged_again, ==, 1);

  breakpoints_remove_all(&app);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

/* A breakpoint on a line without code moves to the line gdb stops at; a condition set while paused
 * stops only when it is true; a watch expression is evaluated at each pause. */
static void test_debugging_conditions(void)
{
  static const char source[] = "#include <stdio.h>\n"            /* 1 */
                               "int main(void)\n"                /* 2 */
                               "{\n"                             /* 3 */
                               "  int total = 0;\n"              /* 4 */
                               "\n"                              /* 5 */
                               "  for (int i = 0; i < 5; i++)\n" /* 6 */
                               "    total += i;\n"               /* 7 */
                               "  printf(\"%d\\n\", total);\n"   /* 8 */
                               "  return 0;\n"                   /* 9 */
                               "}\n";                            /* 10 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "loop.c", NULL),
       *exe = g_build_filename(app.project.root, "loop", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 4); /* line 5: blank */
  debug_view_add_watch(&app, "total * 10");
  char *watch = debug_view_watch_text();
  g_assert_cmpstr(watch, ==, "total * 10 = not available: the program is not paused\n");
  g_free(watch);

  debug_launch(&app, exe);
  wait_stop(6); /* gdb put it on the next line with code, and so does the editor */
  GArray *list = breakpoints_in(&app, path);
  g_assert_cmpint(list->len, ==, 1);
  g_assert_cmpint(g_array_index(list, Breakpoint, 0).line, ==, 6);

  breakpoint_toggle(tab, 5);                  /* off */
  breakpoint_set_condition(tab, 6, "i == 3"); /* line 7, while paused */
  g_assert_true(says(GTK_WIDGET(panel_dock(&app, "run")->stack), "when i == 3"));
  if (g_file_test("build/locale/tr/LC_MESSAGES/t-code.mo", G_FILE_TEST_EXISTS)) { /* the row in Turkish */
    i18n_load_file("build/locale/tr/LC_MESSAGES/t-code.mo");
    debug_view_breakpoints_changed(&app);
    i18n_load_file(NULL);
    g_assert_true(says(GTK_WIDGET(panel_dock(&app, "run")->stack), "koşul: i == 3"));
  }
  debug_start_or_continue(&app);
  wait_stop(7);
  wait_variable("i = 3\n");
  wait_line(debug_view_watch_text, "total * 10 = 30\n"); /* 0 + 1 + 2 */
  debug_stop(&app);
  wait_end();

  breakpoints_remove_all(&app);
  char *none[] = { NULL };
  debug_view_set_watches(none);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

static gboolean disassembly_ready(gconstpointer data G_GNUC_UNUSED)
{
  Tab *tab = app.debug.disassembly ? find_tab(&app, TAB_EDITOR, app.debug.disassembly) : NULL;

  return tab && !tab->view->loading && app.debug.disassembly_line > 0;
}

/* The line of the Disassembly View's text the arrow is on. */
static char *disassembly_line_text(void)
{
  Tab *tab = find_tab(&app, TAB_EDITOR, app.debug.disassembly);
  GtkTextIter start, end;

  gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(tab->buffer), &start, app.debug.disassembly_line - 1);
  end = start;
  gtk_text_iter_forward_to_line_end(&end);
  return gtk_text_buffer_get_text(GTK_TEXT_BUFFER(tab->buffer), &start, &end, FALSE);
}

/* The Disassembly View shows the paused function's instructions with its source lines, the arrow on
 * the next one; in front, F10 steps one instruction (the source line stays); the Registers are listed
 * after the variables. */
static void test_disassembly(void)
{
  static const char source[] = "int main(void)\n"   /* 1 */
                               "{\n"                /* 2 */
                               "  int x = 2;\n"     /* 3 */
                               "  x = x * 21;\n"    /* 4 */
                               "  return x - 42;\n" /* 5 */
                               "}\n";               /* 6 */
  char *gdb = g_find_program_in_path("gdb"), *gcc = g_find_program_in_path("gcc");

  if (!gdb || !gcc) {
    g_test_skip("no gdb or gcc");
    g_free(gdb);
    g_free(gcc);
    return;
  }
  char *path = g_build_filename(app.project.root, "asm.c", NULL),
       *exe = g_build_filename(app.project.root, "asm", NULL);
  const char *cc[] = { "gcc", "-g", "-O0", "-o", exe, path, NULL };
  int status = -1;
  g_assert_true(g_file_set_contents(path, source, -1, NULL));
  g_assert_true(g_spawn_sync(NULL, (char **)cc, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &status, NULL));
  g_assert_cmpint(status, ==, 0);

  open_file(&app, path);
  run_until(has_tab, path);
  Tab *tab = find_tab(&app, TAB_EDITOR, path);
  while (tab->view->loading)
    g_main_context_iteration(NULL, FALSE);
  breakpoint_toggle(tab, 3); /* line 4 */
  debug_launch(&app, exe);
  wait_stop(4);
  wait_variable("Registers = ");
  disassembly_open(&app);
  gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (!disassembly_ready(NULL) && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_true(disassembly_ready(NULL));
  Tab *view = find_tab(&app, TAB_EDITOR, app.debug.disassembly);
  g_assert_true(view->view->readonly);
  char *text = text_of(view);
  g_assert_nonnull(strstr(text, "x = x * 21;")); /* the source lines between the instructions */
  g_assert_null(strstr(text, "=>"));
  g_free(text);
  char *first = disassembly_line_text();
  g_assert_true(g_str_has_prefix(first, "   0x"));

  select_tab(view); /* in front: F10 is one instruction */
  int before = app.debug.disassembly_line;
  debug_step_over(&app);
  end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  while (app.debug.disassembly_line <= before && g_get_monotonic_time() < end)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpint(app.debug.disassembly_line, >, before);
  g_assert_cmpint(app.debug.stop_line, ==, 4); /* x = x * 21 takes more than one instruction */
  char *second = disassembly_line_text();
  g_assert_cmpstr(first, !=, second);
  g_free(second);
  g_free(first);

  debug_stop(&app);
  wait_end();
  g_assert_cmpint(app.debug.disassembly_line, ==, 0);
  breakpoints_remove_all(&app);
  close_everything();
  g_free(exe);
  g_free(path);
  g_free(gdb);
  g_free(gcc);
}

static void add_tests(void)
{
  g_test_add_func("/window/run-scripts", test_run_scripts);
  g_test_add_func("/window/run-tests", test_run_tests);
  g_test_add_func("/window/run-projects", test_run_projects);
  g_test_add_func("/window/debug-program-list", test_debug_program_list);
  g_test_add_func("/window/debugging", test_debugging);
  g_test_add_func("/window/debugging-plugin-adapter", test_debugging_plugin_adapter);
  g_test_add_func("/window/debugging-arguments", test_debugging_arguments);
  g_test_add_func("/window/debugging-conditions", test_debugging_conditions);
  g_test_add_func("/window/disassembly", test_disassembly);
}

int main(int argc, char **argv)
{
  return window_tests(argc, argv, add_tests);
}
