/*
 * Tests for Build / Run / F5 / Test on Windows without sh (src/project/run/batch.c, tasks.c's
 * tasks_batch()): the cmd scripts they make, and the programs "t-code --find-program" and
 * "--cargo-program" print (src/project/run/programs.c). Text only: they run on every platform.
 */
#define _DEFAULT_SOURCE /* struct utimbuf */
#include "project/run/programs.h"
#include "project/run/runner.h"
#include "util.h"

#include <glib/gstdio.h>
#include <string.h>
#include <utime.h>

#ifdef G_OS_WIN32
#define EXE ".exe" /* what a program's name ends in */
#else
#define EXE ""
#endif

/* run.c's, which these files call. */
gboolean has_ext(const char *file, const char *const *exts)
{
  const char *name = file ? strrchr(file, '/') : NULL;
  const char *ext = name ? strrchr(name, '.') : NULL;

  return ext && g_strv_contains(exts, ext);
}

char *send_verb(const char *verb, const char *what)
{
  return g_strdup_printf("t-code --send \"%s \"%s", verb, what);
}

char *if_installed(const char *program G_GNUC_UNUSED, char *what)
{
  return what;
}

char *say_command(const char *text, gboolean fails)
{
  return g_strdup_printf("echo '%s'%s", text, fails ? "; false" : "");
}

static const char *const *missing; /* the programs find() does not find */

/* Every program is in C:/bin, but the missing ones. */
static char *find(const char *name)
{
  if (missing && g_strv_contains(missing, name))
    return NULL;
  return g_strdup_printf("C:/bin/%s.exe", name);
}

static char *tmp_dir;

/* A file under tmp_dir, made with its folders; its path. */
static char *put(const char *name, const char *text)
{
  return write_at(tmp_dir, name, text, -1, 0644);
}

/* path as the scripts write it: in quotes, with '\'. */
static char *win(const char *path)
{
  return batch_path(path);
}

static void assert_has(const char *script, const char *part)
{
  if (!strstr(script, part))
    g_error("the script has no \"%s\":\n%s", part, script);
}

/* No step of a script needs sh or the Unix tools. */
static void assert_no_sh(const char *script)
{
  static const char *const unix_only[] = { "$(",    "${",     "sh -c",  "mkdir -p", "command -v",
                                           "| sed", "| sort", " find ", "cd '",     NULL };

  for (int i = 0; unix_only[i]; i++)
    if (strstr(script, unix_only[i]))
      g_error("the script has \"%s\":\n%s", unix_only[i], script);
}

/* A C file alone: compiled into build/a.exe next to it with gcc, run in its folder. */
static void test_file_run(void)
{
  char *file = put("one/a.c", "int main(void) { return 0; }\n"), *dir = g_path_get_dirname(file);
  char *out = g_build_filename(dir, "build", "a.exe", NULL), *out_dir = g_path_get_dirname(out);
  Project p = { .kind = PROJECT_FILE, .root = file, .file = file };
  char *script = batch_command(&p, GOAL_RUN, "C:/t/t-code.exe", find);
  char *qfile = win(file), *qout = win(out), *qdir = win(dir), *qout_dir = win(out_dir);
  char *compile = g_strdup_printf(
      "call \"C:\\bin\\gcc.exe\" -std=c17 -Wall -Wextra -g %s -o %s -lm <con || goto failed", qfile, qout);
  char *mkdir = g_strdup_printf("if not exist %s mkdir %s || goto failed", qout_dir, qout_dir);
  char *cd = g_strdup_printf("cd /d %s || goto failed", qdir),
       *run = g_strdup_printf("call %s <con || goto failed", qout);

  g_assert_true(g_str_has_prefix(script, "@echo off\r\nchcp 65001 >nul\r\nsetlocal\r\n"));
  assert_has(script, mkdir);
  assert_has(script, compile);
  g_assert_true(strstr(script, compile) < strstr(script, cd) && strstr(script, cd) < strstr(script, run));
  assert_has(script, "exit /b 0\r\n:failed\r\n");
  g_assert_null(strstr(script, "_debug"));
  assert_no_sh(script);
  g_free(run);
  g_free(cd);
  g_free(mkdir);
  g_free(compile);
  g_free(qout_dir);
  g_free(qdir);
  g_free(qout);
  g_free(qfile);
  g_free(script);

  /* F5: the program goes to the debugger, a failed build says so */
  script = batch_command(&p, GOAL_DEBUG, "C:/t/t-code.exe", find);
  char *debug = g_strdup_printf("call \"C:\\t\\t-code.exe\" --send \"_debug %s\" <con || goto failed", out);
  char *failed = g_strdup_printf(":failed\r\nset \"code=%%errorlevel%%\"\r\nif \"%%code%%\"==\"0\" set \"code=1\"\r\n"
                                 "call \"C:\\t\\t-code.exe\" --send \"_debug-failed %s\"\r\nexit /b %%code%%\r\n",
                                 dir);
  assert_has(script, debug);
  g_assert_true(g_str_has_suffix(script, failed));
  g_free(failed);
  g_free(debug);
  g_free(script);

  /* g++ for C++, rustc for Rust */
  char *cpp = put("one/b.cpp", ""), *rs = put("one/c.rs", "");
  p.root = cpp;
  p.file = cpp;
  script = batch_command(&p, GOAL_BUILD, "t-code", find);
  assert_has(script, "call \"C:\\bin\\g++.exe\" -std=c++20 -Wall -Wextra -g ");
  g_free(script);
  p.kind = PROJECT_RUSTC;
  p.root = rs;
  p.file = rs;
  script = batch_command(&p, GOAL_BUILD, "t-code", find);
  assert_has(script, "call \"C:\\bin\\rustc.exe\" -g -o ");
  assert_has(script, "c.exe\" ");
  g_free(script);
  g_free(rs);
  g_free(cpp);
  g_free(out_dir);
  g_free(out);
  g_free(dir);
  g_free(file);
}

/* CMake: Ninja for a new build/, else MinGW's make; Run takes the program t-code finds in build/. */
static void test_cmake(void)
{
  char *list = put("cm/CMakeLists.txt", "project(app)\n"), *root = g_path_get_dirname(list);
  char *build = g_build_filename(root, "build", NULL), *qbuild = win(build);
  Project p = { .kind = PROJECT_CMAKE, .root = root, .file = list };
  char *script = batch_command(&p, GOAL_RUN, "C:/t/t-code.exe", find);
  char *configure = g_strdup_printf("-B %s -G Ninja -DCMAKE_BUILD_TYPE=Debug", qbuild);
  char *find_line = g_strdup_printf("for /f \"delims=\" %%%%e in ('call \"C:\\t\\t-code.exe\" --find-program \"%s\"') "
                                    "do set \"exe=%%%%e\"",
                                    build);

  assert_has(script, configure);
  assert_has(script, find_line);
  assert_has(script, "if not defined exe (echo No executable in build/& goto failed)");
  assert_has(script, "call \"%exe:/=\\%\" <con || goto failed");
  assert_no_sh(script);
  g_free(script);

  missing = (const char *const[]){ "ninja", NULL };
  script = batch_command(&p, GOAL_BUILD, "t-code", find);
  assert_has(script, "-G \"MinGW Makefiles\" -DCMAKE_BUILD_TYPE=Debug");
  g_assert_null(strstr(script, "--find-program"));
  g_free(script);

  /* a build/ CMake made already keeps its generator */
  g_free(put("cm/build/CMakeCache.txt", "CMAKE_PROJECT_NAME:STATIC=app\n"));
  missing = NULL;
  script = batch_command(&p, GOAL_TEST, "t-code", find);
  g_assert_null(strstr(script, "-G "));
  assert_has(script, "call \"C:\\bin\\ctest.exe\" -N | findstr /r /c:\"Total Tests: [1-9]\" >nul || "
                     "(echo No CTest tests configured& goto failed)");
  assert_has(script, "call \"C:\\bin\\ctest.exe\" --output-on-failure <con || goto failed");
  g_free(script);

  /* without cmake the script says so and runs nothing */
  missing = (const char *const[]){ "cmake", NULL };
  script = batch_command(&p, GOAL_RUN, "t-code", find);
  assert_has(script, "echo t-code: cmake is not installed\r\ngoto failed\r\n");
  g_assert_null(strstr(script, "call "));
  missing = NULL;
  g_free(script);
  g_free(find_line);
  g_free(configure);
  g_free(qbuild);
  g_free(build);
  g_free(root);
  g_free(list);
}

/* Make: MSYS2's make, else mingw32-make; Run: "make run" when the Makefile has it. */
static void test_make(void)
{
  char *makefile = put("mk/Makefile", "all:\n"), *root = g_path_get_dirname(makefile), *qroot = win(root);
  Project p = { .kind = PROJECT_MAKE, .root = root, .file = makefile };
  char *script = batch_command(&p, GOAL_RUN, "t-code", find);
  char *probe = g_strdup_printf("call \"C:\\bin\\make.exe\" -C %s -n run >nul 2>&1\r\n"
                                "if errorlevel 1 (echo Build OK ^(no 'run' target in Makefile^)& exit /b 0)\r\n",
                                qroot);

  assert_has(script, probe);
  assert_no_sh(script);
  g_free(script);
  missing = (const char *const[]){ "make", NULL };
  script = batch_command(&p, GOAL_BUILD, "t-code", find);
  assert_has(script, "call \"C:\\bin\\mingw32-make.exe\" --no-print-directory -C ");
  missing = NULL;
  g_free(script);
  g_free(probe);
  g_free(qroot);
  g_free(root);
  g_free(makefile);
}

/* A Python file in a package runs as a module from its project's root, which goes into PYTHONPATH;
 * Build checks its syntax; a venv's python is used as it is. */
static void test_python(void)
{
  char *toml = put("py/pyproject.toml", ""), *root = g_path_get_dirname(toml);
  g_free(put("py/app/__init__.py", ""));
  char *file = put("py/app/cli.py", "print(1)\n");
  Project p = { .kind = PROJECT_SCRIPT, .root = file, .file = file, .script = script_of(file), .python = root };
  char *script = batch_command(&p, GOAL_RUN, "t-code", find);
  char *path = g_strdup_printf("set \"PYTHONPATH=%s;%%PYTHONPATH%%\"\r\n", root);

  assert_has(script, path);
  assert_has(script, "call \"C:\\bin\\python3.exe\" -m \"app.cli\" <con || goto failed");
  assert_no_sh(script);
  g_free(script);
  script = batch_command(&p, GOAL_BUILD, "t-code", find);
  assert_has(script, "-c \"import sys; compile(open(sys.argv[1], 'rb').read(), sys.argv[1], 'exec')\"");
  assert_has(script, "echo t-code: no syntax errors");
  g_free(script);
  p.interpreter = (char *)"C:/proj/.venv/Scripts/python.exe";
  script = batch_command(&p, GOAL_TEST, "t-code", find);
  assert_has(script, "call \"C:\\proj\\.venv\\Scripts\\python.exe\" -m pytest <con || goto failed");
  g_free(script);
  g_free(path);
  g_free(file);
  g_free(root);
  g_free(toml);
}

/* Cargo: F5 builds with JSON lines that t-code reads the program from. */
static void test_cargo(void)
{
  char *toml = put("rs/Cargo.toml", "[package]\nname = \"x\"\n"), *root = g_path_get_dirname(toml);
  char *file = put("rs/src/bin/tool.rs", "fn main() {}\n");
  g_free(put("rs/src/main.rs", "fn main() {}\n"));
  Project p = { .kind = PROJECT_CARGO, .root = root, .file = file, .features = (char *)"a b" };
  char *script = batch_command(&p, GOAL_DEBUG, "C:/t/t-code.exe", find);

  assert_has(script, "for /f \"delims=\" %%e in ('call \"C:\\bin\\cargo.exe\" build --bin \"tool\" --features \"a b\" "
                     "--message-format=json-render-diagnostics ^| \"C:\\t\\t-code.exe\" --cargo-program') "
                     "do set \"exe=%%e\"");
  assert_has(script, "call \"C:\\t\\t-code.exe\" --send \"_debug %exe%\" <con || goto failed");
  assert_no_sh(script);
  g_free(script);
  p.features = (char *)"all";
  script = batch_command(&p, GOAL_TEST, "t-code", find);
  assert_has(script, "call \"C:\\bin\\cargo.exe\" test --all-features <con || goto failed");
  g_free(script);
  g_free(file);
  g_free(root);
  g_free(toml);
}

/* Node: npm is a .cmd script, so it starts with call (else cmd never comes back to the script). */
static void test_node(void)
{
  char *json = put("js/package.json", "{\"scripts\": {\"dev\": \"vite\"}}"), *root = g_path_get_dirname(json);
  char *file = put("js/index.js", "");
  Project p = { .kind = PROJECT_NODE, .root = root, .file = file };
  char *script = batch_command(&p, GOAL_RUN, "t-code", find);

  assert_has(script, "call \"C:\\bin\\npm.exe\" run dev <con || goto failed");
  g_free(script);
  script = batch_command(&p, GOAL_TEST, "t-code", find);
  assert_has(script, "echo t-code: no test script in package.json\r\ngoto failed");
  g_free(script);
  script = batch_command(&p, GOAL_DEBUG, "t-code", find);
  assert_has(script, "echo t-code: F5 debugs C, C++, Rust, Python and Go; Ctrl+F5 runs this file\r\ngoto failed");
  g_free(script);
  g_free(file);
  g_free(root);
  g_free(json);
}

/* tasks.json: the user's commands as they are, its env set, its args in quotes. */
static void test_tasks(void)
{
  char *tasks = put("tk/.t-code/tasks.json", "{\"build\": \"mingw32-make all\", \"run\": \"out\\\\app.exe\","
                                             " \"args\": [\"a b\", \"50%\"], \"env\": {\"MODE\": \"fast\"}}");
  char *root = g_build_filename(tmp_dir, "tk", NULL), *qroot = win(root);
  char *script = tasks_batch(root, GOAL_RUN, "t-code");
  char *cd = g_strdup_printf("cd /d %s || goto failed\r\n", qroot);

  assert_has(script, cd);
  /* '%' as "%%" where the script reads it once, as "%%%%" on a "call" line, which reads it twice */
  assert_has(script, "call mingw32-make all <con || goto failed\r\nset \"MODE=fast\"\r\n"
                     "call out\\app.exe \"a b\" \"50%%%%\" <con || goto failed\r\n");
  g_free(script);
  script = tasks_batch(root, GOAL_TEST, "t-code");
  assert_has(script, "echo t-code: no test command configured in tasks.json\r\ngoto failed");
  g_free(script);
  /* the sh command on Linux stays as it was */
  script = tasks_command(root, GOAL_RUN);
  g_assert_cmpstr(strstr(script, "MODE="), ==, "MODE='fast' out\\app.exe 'a b' '50%'");
  g_free(script);
  g_free(cd);
  g_free(qroot);
  g_free(root);
  g_free(tasks);
}

/* Quoting: '%' doubled, '/' as '\' in paths, echo's special characters with '^'. */
static void test_quoting(void)
{
  char *quoted = batch_quote("50% off"), *path = batch_path("C:/a b/c.exe");
  char *echo = batch_echo("Build OK (no 'run' target) & more | 5% <x>"), *empty = batch_echo("");

  g_assert_cmpstr(quoted, ==, "\"50%% off\"");
  g_assert_cmpstr(path, ==, "\"C:\\a b\\c.exe\"");
  g_assert_cmpstr(echo, ==, "echo Build OK ^(no 'run' target^) ^& more ^| 5%% ^<x^>");
  g_assert_cmpstr(empty, ==, "echo .");
  g_free(empty);
  g_free(echo);
  g_free(path);
  g_free(quoted);
}

/* A '%' in a path: "%%" where cmd reads it once (cd, mkdir), "%%%%" on a "call" line. */
static void test_percent(void)
{
  char *file = put("50%/a.c", "int main(void) { return 0; }\n");
  Project p = { .kind = PROJECT_FILE, .root = file, .file = file };
  char *script = batch_command(&p, GOAL_RUN, "C:/t/t-code.exe", find);

  assert_has(script, "50%%\\build\" mkdir ");
  assert_has(script, "cd /d ");
  assert_has(script, "50%%\" || goto failed");
  assert_has(script, "50%%%%\\a.c\" -o ");
  assert_has(script, "call \"C:\\bin\\gcc.exe\"");
  g_free(script);
  g_free(file);
}

/* A file under dir with mode and its time seconds ago. */
static void put_program(const char *dir, const char *name, int mode, int ago)
{
  char *path = write_at(dir, name, "x", -1, mode);
  struct utimbuf times = { .actime = time(NULL) - ago, .modtime = time(NULL) - ago };

  g_assert_cmpint(g_utime(path, &times), ==, 0);
  g_free(path);
}

/* --find-program: the CMake project's program, else the newest that is no test, else the newest;
 * never CMake's own checks or a shared library. */
static void test_find_program(void)
{
  char *build = g_build_filename(tmp_dir, "fp", NULL), *path;

  g_assert_null(programs_find(build));
  put_program(build, "CMakeFiles/3.31/CompilerIdC/a.out" EXE, 0755, 0);
  put_program(build, "libx.so.1", 0755, 0);
  put_program(build, "notes.txt", 0644, 0);
  g_assert_null(programs_find(build));
  put_program(build, "src/app" EXE, 0755, 300);
  put_program(build, "bin/other" EXE, 0755, 200);
  put_program(build, "tests/unit" EXE, 0755, 100);
  path = programs_find(build);
  g_assert_true(g_str_has_suffix(path, "/bin/other" EXE));
  g_free(path);
  g_free(write_at(build, "CMakeCache.txt", "# cache\nCMAKE_PROJECT_NAME:STATIC=app\nX:BOOL=ON\n", -1, 0644));
  path = programs_find(build);
  g_assert_true(g_str_has_suffix(path, "/src/app" EXE));
  g_free(path);
  g_free(build);

  char *only_tests = g_build_filename(tmp_dir, "fp2", NULL);
  put_program(only_tests, "test_a" EXE, 0755, 50);
  put_program(only_tests, "test_b" EXE, 0755, 10);
  path = programs_find(only_tests);
  g_assert_true(g_str_has_suffix(path, "/test_b" EXE));
  g_free(path);
  g_free(only_tests);
}

/* A stream to read text from (a temporary file: Windows has no fmemopen()). */
static FILE *reading(const char *text)
{
  FILE *in = tmpfile();

  g_assert_nonnull(in);
  fputs(text, in);
  rewind(in);
  return in;
}

/* What was written to out, which it closes (Windows has no open_memstream()). */
static char *written(FILE *out)
{
  GString *text = g_string_new(NULL);
  int c;

  rewind(out);
  while ((c = fgetc(out)) != EOF)
    g_string_append_c(text, (char)c);
  fclose(out);
  return g_string_free(text, FALSE);
}

/* --cargo-program: the last program in cargo's JSON lines; the compiler's messages printed. */
static void test_cargo_program(void)
{
  FILE *in = reading("{\"reason\":\"compiler-message\",\"message\":{\"rendered\":\"warning: unused\\n\"}}\n"
                     "{\"reason\":\"compiler-artifact\",\"target\":{\"name\":\"dep\"},\"executable\":null}\n"
                     "{\"reason\":\"compiler-artifact\",\"executable\":\"/w/target/debug/tool\"}\n"
                     "plain text\n"
                     "{\"reason\":\"build-finished\",\"success\":true}\n");
  FILE *out = tmpfile();
  char *program = programs_cargo(in, out), *printed = written(out);

  fclose(in);
  g_assert_cmpstr(program, ==, "/w/target/debug/tool");
  g_assert_cmpstr(printed, ==, "warning: unused\nplain text\n");
  g_free(program);
  g_free(printed);

  in = reading("{\"reason\":\"build-finished\",\"success\":false}\n");
  out = tmpfile();
  g_assert_null(programs_cargo(in, out));
  fclose(out);
  fclose(in);
}

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  tmp_dir = g_dir_make_tmp("t-code-batch-XXXXXX", NULL);
  g_test_add_func("/batch/file-run", test_file_run);
  g_test_add_func("/batch/cmake", test_cmake);
  g_test_add_func("/batch/make", test_make);
  g_test_add_func("/batch/python", test_python);
  g_test_add_func("/batch/cargo", test_cargo);
  g_test_add_func("/batch/node", test_node);
  g_test_add_func("/batch/tasks", test_tasks);
  g_test_add_func("/batch/quoting", test_quoting);
  g_test_add_func("/batch/percent", test_percent);
  g_test_add_func("/programs/find", test_find_program);
  g_test_add_func("/programs/cargo", test_cargo_program);
  int result = g_test_run();
  char *rm[] = { "rm", "-rf", tmp_dir, NULL };
  g_spawn_sync(NULL, rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
  g_free(tmp_dir);
  return result;
}
