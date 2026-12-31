/*
 * Build, Run, F5 and Test on Windows without sh (see runner.h): the same projects as run.c and
 * languages.c find, as a cmd script the terminal's cmd or PowerShell runs. cmd has no find, sed or
 * sort: the program a build made comes from "t-code --find-program" (or "--cargo-program" for cargo's
 * JSON lines). A script stops at the first step that fails ("|| goto failed"); F5's then tells t-code
 * ("_debug-failed"). setlocal keeps its cd and set to itself; chcp 65001 reads its UTF-8 paths. Every
 * program starts with call: npm, mvn and gradle are .cmd scripts, and cmd runs one without call in
 * place of the rest of the script.
 *
 * GLib-only text: built and tested on every platform; run.c uses it on Windows.
 */
#include "project/run/runner.h"

#include "application/i18n.h"

#include <string.h>

/* Windows' gcc (MinGW) has no sanitizers. */
#define C_FLAGS "-std=c17 -Wall -Wextra -g"
#define CXX_FLAGS "-std=c++20 -Wall -Wextra -g"

#define DEBUGS_NOT N_("t-code: F5 debugs C, C++, Rust, Python and Go; Ctrl+F5 runs this file")

GString *batch_begin(void)
{
  return g_string_new("@echo off\r\nchcp 65001 >nul\r\nsetlocal\r\n");
}

/* word with "%" doubled (a script reads "%x%" as a variable) and '"' as \" (the program's own
 * reading). */
static void append_word(GString *out, const char *word)
{
  for (const char *c = word; *c; c++)
    if (*c == '%')
      g_string_append(out, "%%");
    else if (*c == '"')
      g_string_append(out, "\\\"");
    else
      g_string_append_c(out, *c);
}

char *batch_quote(const char *word)
{
  GString *quoted = g_string_new("\"");

  append_word(quoted, word);
  g_string_append_c(quoted, '"');
  return g_string_free(quoted, FALSE);
}

char *batch_path(const char *path)
{
  char *quoted = batch_quote(path);

  g_strdelimit(quoted, "/", '\\');
  return quoted;
}

char *batch_echo(const char *text)
{
  GString *line = g_string_new("echo ");

  if (!*text)
    g_string_append_c(line, '.'); /* "echo." : an empty line, not "ECHO is off." */
  for (const char *c = text; *c; c++)
    if (*c == '%')
      g_string_append(line, "%%");
    else if (strchr("^&|<>()", *c))
      g_string_append_printf(line, "^%c", *c);
    else
      g_string_append_c(line, *c);
  return g_string_free(line, FALSE);
}

char *batch_send(const char *tcode, const char *verb, const char *what)
{
  char *qtcode = batch_path(tcode);
  GString *line = g_string_new(NULL);

  g_string_printf(line, "call %s --send \"%s ", qtcode, verb);
  if (strcmp(what, "%exe%") == 0) /* the variable, not a path */
    g_string_append(line, what);
  else
    append_word(line, what);
  g_string_append_c(line, '"');
  g_free(qtcode);
  return g_string_free(line, FALSE);
}

#define STEP_END " || goto failed" /* how a step's line ends */

/* script with its "call" lines made ready for cmd. A '%' of their text ("%%") becomes "%%%%": call
 * reads the line's variables a second time, so "%%" alone would come to the program as nothing
 * ("50%" as "50"). A step's program reads the console ("<con"): the script itself runs with no input
 * (run.c), so that Ctrl+C ends it without cmd's "Terminate batch job (Y/N)?" taking the next line
 * typed. A line with a pipe stays: each side of it runs in a cmd of its own, which reads "%%" as '%'. */
static char *call_lines(GString *script)
{
  char **lines = g_strsplit(script->str, "\r\n", -1);
  GString *out = g_string_sized_new(script->len + 16);

  for (char **l = lines; *l; l++) {
    if (l != lines)
      g_string_append(out, "\r\n");
    if (g_str_has_prefix(*l, "call ") && !strstr(*l, " | ")) {
      for (const char *c = *l; *c; c++)
        if (c[0] == '%' && c[1] == '%') {
          g_string_append(out, "%%%%");
          c++;
        } else
          g_string_append_c(out, *c);
      if (g_str_has_suffix(*l, STEP_END) && !strchr(*l, '<')) { /* before " || goto failed" */
        g_string_truncate(out, out->len - strlen(STEP_END));
        g_string_append(out, " <con" STEP_END);
      }
    } else
      g_string_append(out, *l);
  }
  g_strfreev(lines);
  g_string_free(script, TRUE);
  return g_string_free(out, FALSE);
}

char *batch_end(GString *script, const char *failed)
{
  g_string_append(script,
                  "exit /b 0\r\n:failed\r\nset \"code=%errorlevel%\"\r\nif \"%code%\"==\"0\" set \"code=1\"\r\n");
  if (failed)
    g_string_append_printf(script, "%s\r\n", failed);
  g_string_append(script, "exit /b %code%\r\n");
  return call_lines(script);
}

/* A line of the script. */
static void line(GString *script, const char *text)
{
  g_string_append_printf(script, "%s\r\n", text);
}

/* A step: the script stops when it fails. */
G_GNUC_PRINTF(2, 3) static void step(GString *script, const char *format, ...)
{
  va_list args;

  va_start(args, format);
  g_string_append_vprintf(script, format, args);
  va_end(args);
  g_string_append(script, " || goto failed\r\n");
}

/* text, then the script fails. */
static void fail(GString *script, const char *text)
{
  char *echo = batch_echo(text);

  line(script, echo);
  line(script, "goto failed");
  g_free(echo);
}

/* text, and the script ends well. */
static void say(GString *script, const char *text)
{
  char *echo = batch_echo(text);

  line(script, echo);
  g_free(echo);
}

/* A step into dir. */
static void cd(GString *script, const char *dir)
{
  char *qdir = batch_path(dir);

  step(script, "cd /d %s", qdir);
  g_free(qdir);
}

/* program found and quoted for the script; NULL (the script says so and fails) when it is not installed. */
static char *need(GString *script, FindProgram find, const char *program)
{
  char *path = find(program);

  if (!path) {
    char *text = g_strdup_printf(_("t-code: %s is not installed"), program);
    fail(script, text);
    g_free(text);
    return NULL;
  }
  char *quoted = batch_path(path);
  g_free(path);
  return quoted;
}

/* The program in exe ("t-code --find-program dir" or cargo's), run or handed to the debugger. */
static void run_exe(GString *script, Goal goal, const char *tcode, const char *none)
{
  char *missing = batch_echo(none);

  g_string_append_printf(script, "if not defined exe (%s& goto failed)\r\n", missing);
  if (goal == GOAL_DEBUG) {
    char *send = batch_send(tcode, "_debug", "%exe%");
    step(script, "%s", send);
    g_free(send);
  } else {
    line(script, "echo ▶ %exe%");
    step(script, "call \"%%exe:/=\\%%\"");
  }
  g_free(missing);
}

/* exe: the program "t-code --find-program dir" finds. */
static void find_exe(GString *script, const char *tcode, const char *dir)
{
  char *qtcode = batch_path(tcode), *qdir = batch_quote(dir);

  line(script, "set \"exe=\"");
  g_string_append_printf(script, "for /f \"delims=\" %%%%e in ('call %s --find-program %s') do set \"exe=%%%%e\"\r\n",
                         qtcode, qdir);
  g_free(qdir);
  g_free(qtcode);
}

/* CMake: configure and build in build/ (Ninja, else MinGW's make, else CMake's own pick, for a new
 * build/), then its program, or CTest. */
static void cmake_script(GString *script, const char *root, Goal goal, const char *tcode, FindProgram find)
{
  char *build = g_build_filename(root, "build", NULL), *cache = g_build_filename(build, "CMakeCache.txt", NULL);
  char *cmake = need(script, find, "cmake"), *ctest = cmake && goal == GOAL_TEST ? need(script, find, "ctest") : NULL;

  if (cmake && (goal != GOAL_TEST || ctest)) {
    gboolean fresh = !g_file_test(cache, G_FILE_TEST_EXISTS);
    char *ninja = fresh ? find("ninja") : NULL, *make = fresh && !ninja ? find("mingw32-make") : NULL;
    char *qroot = batch_path(root), *qbuild = batch_path(build);
    step(script, "call %s -S %s -B %s %s-DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >nul", cmake, qroot,
         qbuild,
         ninja  ? "-G Ninja "
         : make ? "-G \"MinGW Makefiles\" "
                : "");
    step(script, "call %s --build %s", cmake, qbuild);
    if (goal == GOAL_TEST) {
      cd(script, build);
      g_string_append_printf(script,
                             "call %s -N | findstr /r /c:\"Total Tests: [1-9]\" >nul || (echo No CTest tests "
                             "configured& goto failed)\r\n",
                             ctest);
      step(script, "call %s --output-on-failure", ctest);
    } else if (goal != GOAL_BUILD) {
      find_exe(script, tcode, build);
      run_exe(script, goal, tcode, _("No executable in build/"));
    }
    g_free(qbuild);
    g_free(qroot);
    g_free(make);
    g_free(ninja);
  }
  g_free(ctest);
  g_free(cmake);
  g_free(cache);
  g_free(build);
}

/* Meson: set up (again) and compile in build/, then its program, or meson test. */
static void meson_script(GString *script, const char *root, Goal goal, const char *tcode, FindProgram find)
{
  char *build = g_build_filename(root, "build", NULL), *meson = need(script, find, "meson");

  if (meson) {
    char *qroot = batch_path(root), *qbuild = batch_path(build);
    char *data = g_build_filename(build, "meson-private", "coredata.dat", NULL), *qdata = batch_path(data);
    g_string_append_printf(script, "if exist %s (set \"again=--reconfigure\") else (set \"again=\")\r\n", qdata);
    g_free(qdata);
    g_free(data);
    step(script, "call %s setup %%again%% %s %s --buildtype=debug", meson, qbuild, qroot);
    step(script, "call %s compile -C %s", meson, qbuild);
    if (goal == GOAL_TEST)
      step(script, "call %s test -C %s --print-errorlogs", meson, qbuild);
    else if (goal != GOAL_BUILD) {
      find_exe(script, tcode, build);
      run_exe(script, goal, tcode, _("No executable in Meson build/"));
    }
    g_free(qbuild);
    g_free(qroot);
  }
  g_free(meson);
  g_free(build);
}

/* make (MSYS2's, else MinGW's mingw32-make), then "make run" when the Makefile has it, or the debugger
 * with the folder. */
static void make_script(GString *script, const char *root, Goal goal, const char *tcode, FindProgram find)
{
  char *found = find("make");
  char *make = found ? batch_path(found) : need(script, find, "mingw32-make");

  if (make) {
    char *qroot = batch_path(root);
    if (goal == GOAL_TEST)
      step(script, "call %s --no-print-directory -C %s test", make, qroot);
    else
      step(script, "call %s --no-print-directory -C %s", make, qroot);
    if (goal == GOAL_RUN) {
      g_string_append_printf(script, "call %s -C %s -n run >nul 2>&1\r\n", make, qroot);
      char *none = batch_echo(_("Build OK (no 'run' target in Makefile)"));
      g_string_append_printf(script, "if errorlevel 1 (%s& exit /b 0)\r\n", none);
      g_free(none);
      step(script, "call %s -s --no-print-directory -C %s run", make, qroot);
    } else if (goal == GOAL_DEBUG) {
      char *send = batch_send(tcode, "_debug", root);
      step(script, "%s", send);
      g_free(send);
    }
    g_free(qroot);
  }
  g_free(make);
  g_free(found);
}

/* One file compiled into build/ next to it (gcc or g++, or rustc), then run in its folder or handed
 * to the debugger. */
static void file_script(GString *script, const char *file, Goal goal, const char *tcode, FindProgram find)
{
  gboolean rust = g_str_has_suffix(file, ".rs");
  const char *ext = strrchr(file, '.');
  gboolean cxx = ext && (strcmp(ext, ".cpp") == 0 || strcmp(ext, ".cc") == 0 || strcmp(ext, ".cxx") == 0);

  if (goal == GOAL_TEST) {
    fail(script, _("t-code: no test runner detected for this file"));
    return;
  }
  char *compiler = need(script, find, rust ? "rustc" : cxx ? "g++" : "gcc");
  if (!compiler)
    return;
  char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
  *strrchr(base, '.') = '\0';
  char *out_dir = g_build_filename(dir, "build", NULL), *name = g_strconcat(base, ".exe", NULL);
  char *out = g_build_filename(out_dir, name, NULL);
  char *qout_dir = batch_path(out_dir), *qfile = batch_path(file), *qout = batch_path(out);

  step(script, "if not exist %s mkdir %s", qout_dir, qout_dir);
  if (rust)
    step(script, "call %s -g -o %s %s", compiler, qout, qfile);
  else
    step(script, "call %s %s %s -o %s -lm", compiler, cxx ? CXX_FLAGS : C_FLAGS, qfile, qout);
  if (goal == GOAL_RUN) {
    cd(script, dir);
    step(script, "call %s", qout);
  } else if (goal == GOAL_DEBUG) {
    char *send = batch_send(tcode, "_debug", out);
    step(script, "%s", send);
    g_free(send);
  }
  g_free(qout);
  g_free(qfile);
  g_free(qout_dir);
  g_free(out);
  g_free(name);
  g_free(out_dir);
  g_free(base);
  g_free(dir);
  g_free(compiler);
}

/* The interpreter: the picked one (a venv's python), else the one found; NULL when not installed. */
static char *interpreter(GString *script, const Project *p, FindProgram find, const char *program)
{
  if (p->interpreter)
    return batch_path(p->interpreter);
  return need(script, find, program);
}

/* A script by its interpreter in its folder (a Python file from its project's root, in PYTHONPATH),
 * Build: its syntax checked; a Python project's Test: pytest. */
static void script_script(GString *script, const Project *p, Goal goal, FindProgram find)
{
  static const char *const python[] = { ".py", NULL };
  const Script *how = p->script;
  gboolean py = has_ext(p->file, python);

  if (goal == GOAL_DEBUG) {
    fail(script, _(DEBUGS_NOT));
    return;
  }
  if (goal == GOAL_TEST) {
    char *run = p->python ? interpreter(script, p, find, "python3") : NULL;
    if (!p->python)
      fail(script, _("t-code: no Python test project found"));
    else if (run) {
      cd(script, p->python);
      step(script, "call %s -m pytest", run);
    }
    g_free(run);
    return;
  }
  if (goal == GOAL_BUILD && !how->check) {
    say(script, _("t-code: nothing to build, Ctrl+F5 runs this file"));
    return;
  }
  /* the program and the rest of its words ("go" and " run"; "luac" and " -p" to check a .lua); none: the
   * file runs itself */
  const char *words = goal == GOAL_BUILD && !py ? how->check : how->run;
  size_t n = words ? strcspn(words, " ") : 0;
  char *program = words ? g_strndup(words, n) : NULL;
  char *run = py ? interpreter(script, p, find, "python3") : program ? need(script, find, program) : g_strdup("");

  if (run) {
    char *dir = p->python ? g_strdup(p->python) : g_path_get_dirname(p->file), *qfile = batch_path(p->file);
    cd(script, dir);
    if (p->python) { /* set "PYTHONPATH=<root>;%PYTHONPATH%" */
      g_string_append(script, "set \"PYTHONPATH=");
      append_word(script, p->python);
      g_string_append(script, ";%PYTHONPATH%\"\r\n");
    }
    if (goal == GOAL_BUILD) {
      if (py)
        step(script, "call %s -c \"import sys; compile(open(sys.argv[1], 'rb').read(), sys.argv[1], 'exec')\" %s", run,
             qfile);
      else
        step(script, "call %s%s %s", run, words + n, qfile);
      say(script, _("t-code: no syntax errors"));
    } else {
      char *module = p->python ? python_module(p->python, p->file) : NULL;
      if (module) {
        char *qmodule = batch_quote(module);
        step(script, "call %s -m %s", run, qmodule);
        g_free(qmodule);
      } else if (!words)
        step(script, "call %s", qfile);
      else
        step(script, "call %s%s %s", run, py ? "" : words + n, qfile);
      g_free(module);
    }
    g_free(qfile);
    g_free(dir);
  }
  g_free(run);
  g_free(program);
}

/* cargo's features and target, as cmd words. */
static char *cargo_flags(const Project *p)
{
  GString *flags = g_string_new(NULL);

  if (g_strcmp0(p->features, "all") == 0)
    g_string_append(flags, " --all-features");
  else if (p->features && *p->features) {
    char *quoted = batch_quote(p->features);
    g_string_append_printf(flags, " --features %s", quoted);
    g_free(quoted);
  }
  if (p->target && *p->target) {
    char *quoted = batch_quote(p->target);
    g_string_append_printf(flags, " --target %s", quoted);
    g_free(quoted);
  }
  return g_string_free(flags, FALSE);
}

/* Cargo: test, run or build the file's target; F5: build it, the program from cargo's JSON lines. */
static void cargo_script(GString *script, const Project *p, Goal goal, const char *tcode, FindProgram find)
{
  char *cargo = need(script, find, "cargo");

  if (!cargo)
    return;
  gboolean example;
  char *name = cargo_target_name(p->root, p->file, &example), *where = cargo_root(p->root);
  char *flags = cargo_flags(p), *qname = name ? batch_quote(name) : NULL;
  char *target = name ? g_strdup_printf(" %s %s", example ? "--example" : "--bin", qname) : g_strdup("");

  cd(script, where);
  if (goal == GOAL_DEBUG) {
    char *qtcode = batch_path(tcode);
    line(script, "set \"exe=\"");
    g_string_append_printf(script,
                           "for /f \"delims=\" %%%%e in ('call %s build%s%s --message-format=json-render-diagnostics "
                           "^| %s --cargo-program') do set \"exe=%%%%e\"\r\n",
                           cargo, target, flags, qtcode);
    run_exe(script, goal, tcode, _("t-code: cargo built no program"));
    g_free(qtcode);
  } else
    step(script, "call %s %s%s%s", cargo,
         goal == GOAL_TEST  ? "test"
         : goal == GOAL_RUN ? "run"
                            : "build",
         goal == GOAL_TEST ? "" : target, flags);
  g_free(target);
  g_free(qname);
  g_free(flags);
  g_free(where);
  g_free(name);
  g_free(cargo);
}

/* Go, Node, Maven and Gradle projects. */
static void language_script(GString *script, const Project *p, Goal goal, FindProgram find)
{
  static const char *const starts[] = { "start", "dev", NULL }, *const builds[] = { "build", NULL },
                           *const tests[] = { "test", NULL };

  if (goal == GOAL_DEBUG) {
    fail(script, _(DEBUGS_NOT));
    return;
  }
  switch (p->kind) {
    case PROJECT_GO: {
      char *go = need(script, find, "go"), *dir = g_path_get_dirname(p->file);
      if (go) {
        cd(script, goal == GOAL_TEST ? p->root : dir);
        step(script, "call %s %s", go, goal == GOAL_TEST ? "test ./..." : goal == GOAL_RUN ? "run ." : "vet .");
      }
      g_free(dir);
      g_free(go);
      break;
    }
    case PROJECT_NODE: {
      const char *manager = node_manager(p->root);
      char *wanted = node_script(p->root, goal == GOAL_TEST ? tests : goal == GOAL_RUN ? starts : builds);
      if (!wanted && goal == GOAL_TEST)
        fail(script, _("t-code: no test script in package.json"));
      else if (!wanted && goal == GOAL_BUILD)
        say(script, _("t-code: no build script in package.json"));
      else {
        char *program = need(script, find, wanted ? manager : "node");
        if (program) {
          cd(script, p->root);
          if (!wanted) {
            char *qfile = batch_path(p->file);
            step(script, "call %s %s", program, qfile);
            g_free(qfile);
          } else if (goal == GOAL_TEST)
            step(script, "call %s test", program);
          else
            step(script, "call %s run %s", program, wanted);
        }
        g_free(program);
      }
      g_free(wanted);
      break;
    }
    case PROJECT_MAVEN: {
      char *mvn = need(script, find, "mvn");
      if (mvn) {
        cd(script, p->root);
        if (goal == GOAL_TEST)
          step(script, "call %s test", mvn);
        else
          step(script, "call %s -q compile", mvn);
        if (goal == GOAL_RUN) {
          char *java = need(script, find, "java"), *class = java_class(p->file), *qclass = batch_quote(class);
          if (java)
            step(script, "call %s -cp target/classes %s", java, qclass);
          g_free(qclass);
          g_free(class);
          g_free(java);
        }
      }
      g_free(mvn);
      break;
    }
    case PROJECT_GRADLE: {
      char *wrapper = g_build_filename(p->root, "gradlew.bat", NULL);
      char *gradle = g_file_test(wrapper, G_FILE_TEST_IS_REGULAR) ? batch_path(wrapper) : need(script, find, "gradle");
      if (gradle) {
        cd(script, p->root);
        step(script, "call %s %s", gradle, goal == GOAL_TEST ? "test" : goal == GOAL_RUN ? "run" : "build");
      }
      g_free(gradle);
      g_free(wrapper);
      break;
    }
    default: break;
  }
}

char *batch_command(const Project *p, Goal goal, const char *tcode, FindProgram find)
{
  GString *script = batch_begin();
  char *failed = NULL;

  switch (p->kind) {
    case PROJECT_TASKS: g_string_free(script, TRUE); return tasks_batch(p->root, goal, tcode);
    case PROJECT_CMAKE: cmake_script(script, p->root, goal, tcode, find); break;
    case PROJECT_MESON: meson_script(script, p->root, goal, tcode, find); break;
    case PROJECT_MAKE: make_script(script, p->root, goal, tcode, find); break;
    case PROJECT_FILE:
    case PROJECT_RUSTC: file_script(script, p->root, goal, tcode, find); break;
    case PROJECT_SCRIPT: script_script(script, p, goal, find); break;
    case PROJECT_CARGO: cargo_script(script, p, goal, tcode, find); break;
    case PROJECT_GO:
    case PROJECT_NODE:
    case PROJECT_MAVEN:
    case PROJECT_GRADLE: language_script(script, p, goal, find); break;
    default:
      if (goal == GOAL_TEST)
        fail(script, _("t-code: no test runner detected for this project"));
      else
        say(script, _("t-code: nothing to build here (open a C file, or add a Makefile or CMakeLists.txt)"));
  }
  if (goal == GOAL_DEBUG && p->kind != PROJECT_NONE) { /* a failed build says so: the debugger stops waiting */
    gboolean alone = p->kind == PROJECT_FILE || p->kind == PROJECT_SCRIPT || p->kind == PROJECT_RUSTC;
    char *dir = alone ? g_path_get_dirname(p->root) : g_strdup(p->root);
    failed = batch_send(tcode, "_debug-failed", dir);
    g_free(dir);
  }
  char *text = batch_end(script, failed);
  g_free(failed);
  return text;
}
