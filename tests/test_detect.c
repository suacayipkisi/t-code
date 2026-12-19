/*
 * Tests for src/editor/detect.c (a file's own indentation, whether a header is C++),
 * src/editor/indentconf.c (what .editorconfig and .clang-format say about it) and
 * src/editor/blocks.c (the { } blocks folding and sticky scroll use).
 */
#include "editor/text/blocks.h"
#include "editor/text/detect.h"
#include "editor/text/indentconf.h"

/* Runs detect_indent on text starting from tabs = FALSE, width = 4 (the settings). */
static gboolean indent(const char *text, gboolean *tabs, int *width)
{
  *tabs = FALSE;
  *width = 4;
  return detect_indent(text, -1, tabs, width);
}

static void test_spaces(void)
{
  gboolean tabs;
  int width;

  g_assert_true(indent("int f(void)\n{\n  if (x) {\n    y();\n  }\n}\n", &tabs, &width));
  g_assert_false(tabs);
  g_assert_cmpint(width, ==, 2);

  g_assert_true(indent("void f()\n{\n        a();\n        if (b)\n                c();\n}\n", &tabs, &width));
  g_assert_false(tabs);
  g_assert_cmpint(width, ==, 8);
}

static void test_tabs(void)
{
  gboolean tabs;
  int width;

  g_assert_true(indent("void f()\n{\n\ta();\n\tif (b)\n\t\tc();\n}\n", &tabs, &width));
  g_assert_true(tabs);
}

/* Block comments (" * ") and blank lines say nothing; without indented lines the settings stay. */
static void test_nothing_to_go_by(void)
{
  gboolean tabs;
  int width;

  g_assert_false(indent("/*\n * A comment.\n */\nint x;\n\n\nint y;\n", &tabs, &width));
  g_assert_false(tabs);
  g_assert_cmpint(width, ==, 4);
  g_assert_false(indent("", &tabs, &width));
}

/* Windows line ends: a line of "\r" alone is blank, not indented. */
static void test_crlf(void)
{
  gboolean tabs;
  int width;

  g_assert_true(indent("a\r\n  b\r\n    c\r\n\r\n  d\r\n", &tabs, &width));
  g_assert_cmpint(width, ==, 2);
}

static void test_cxx_headers(void)
{
  g_assert_true(is_cxx_text("#pragma once\n\nclass Widget {\npublic:\n    int x;\n};\n", -1));
  g_assert_true(is_cxx_text("#include <vector>\nstd::vector<int> v;\n", -1));
  g_assert_true(is_cxx_text("namespace app {\n}\n", -1));
  g_assert_true(is_cxx_text("template <typename T>\nT max(T a, T b);\n", -1));
  g_assert_false(is_cxx_text("#pragma once\n#include <stdio.h>\nstruct point { int x, y; };\n", -1));
  /* C23 has constexpr; "class" inside a C name or comment is no class. */
  g_assert_false(is_cxx_text("constexpr int size = 4;\nint subclass;\n/* a class of errors */\n", -1));
}

/* A file with text under folder, its folders made. */
static void put(const char *folder, const char *name, const char *text)
{
  char *path = g_build_filename(folder, name, NULL), *parent = g_path_get_dirname(path);

  g_mkdir_with_parents(parent, 0700);
  g_assert_true(g_file_set_contents(path, text, -1, NULL));
  g_free(parent);
  g_free(path);
}

/* Web links in a line: the one under an index, without the sentence's or brackets' punctuation. */
static void test_urls(void)
{
  const char *line = "// see https://example.org/a_(b). or (www.gnu.org), mailto:x@y.z";
  int start, end;

  g_assert_true(url_at(line, -1, 10, &start, &end));
  g_assert_cmpint(start, ==, 7);
  g_assert_cmpint(end, ==, 32); /* https://example.org/a_(b) */
  g_assert_false(url_at(line, -1, 32, &start, &end));
  g_assert_false(url_at(line, -1, 3, &start, &end));
  g_assert_true(url_at(line, -1, 40, &start, &end));
  g_assert_cmpint(start, ==, 38);
  g_assert_cmpint(end, ==, 49); /* www.gnu.org, not "www.gnu.org)" */
  g_assert_true(url_at(line, -1, (int)strlen(line) - 1, &start, &end));
  g_assert_cmpint(end, ==, (int)strlen(line));
  line = "[https://x.org/v/coc.html][v2.1]. and [docs](https://y.org/a.) too";
  g_assert_true(url_at(line, -1, 3, &start, &end));
  g_assert_cmpint(start, ==, 1);
  g_assert_cmpint(end, ==, 25); /* https://x.org/v/coc.html */
  g_assert_true(url_at(line, -1, 50, &start, &end));
  g_assert_cmpint(start, ==, 45);
  g_assert_cmpint(end, ==, 60); /* https://y.org/a */
  g_assert_false(url_at("char *s = \"http\";", -1, 12, &start, &end));
  g_assert_true(url_at("\"https://x.org/q?a=1\"", -1, 3, &start, &end));
  g_assert_cmpint(start, ==, 1);
  g_assert_cmpint(end, ==, 20);
}

/* .m: Objective-C by its text, else by a .mm or a same-named header next to it; MATLAB otherwise. */
static void test_objc_m(void)
{
  char *dir = g_dir_make_tmp("t-code-objc-XXXXXX", NULL);
  char *plain = g_build_filename(dir, "plain", "script.m", NULL);
  char *klass = g_build_filename(dir, "objc", "Widget.m", NULL);
  char *mixed = g_build_filename(dir, "mixed", "other.m", NULL);

  put(dir, "plain/script.m", "x = 1;\n");
  put(dir, "plain/helper.h", "int helper(void);\n"); /* a MEX header: another name */
  put(dir, "objc/Widget.h", "@interface Widget\n@end\n");
  put(dir, "mixed/thing.mm", "");
  g_assert_false(is_objc_m(plain, NULL));
  g_assert_false(is_objc_m(plain, "x = 1;\n"));
  g_assert_true(is_objc_m(plain, "#import <Foundation/Foundation.h>\n"));
  g_assert_true(is_objc_m(plain, "\n@implementation Widget\n@end\n"));
  g_assert_true(is_objc_m(klass, NULL));
  g_assert_true(is_objc_m(klass, ""));
  g_assert_false(is_objc_m(klass, "% a MATLAB script\nx = 1;\n"));
  g_assert_false(is_objc_m(klass, "function y = f(x)\ny = x;\nend\n"));
  g_assert_true(is_objc_m(mixed, NULL));
  g_assert_false(is_objc_m("/nowhere/a.c", "#import <x.h>\n"));
  g_free(mixed);
  g_free(klass);
  g_free(plain);
  g_free(dir);
}

/* The indentation config says for root/name. */
static const char *config_of(const char *root, const char *name, IndentStyle *style)
{
  char *file = g_build_filename(root, name, NULL);
  const char *from = indent_from_config(file, style);

  g_free(file);
  return from;
}

/* .editorconfig: the sections matching the file, later ones and nearer files winning, up to root. */
static void test_editorconfig(void)
{
  char *root = g_dir_make_tmp("t-code-indent-XXXXXX", NULL);
  IndentStyle style;

  put(root, ".editorconfig",
      "root = true\n\n[*]\nindent_style = space\nindent_size = 4\n\n"
      "[Makefile]\nindent_style = tab\n\n[*.{c,h}]\nindent_size = 2\n\n"
      "[lib/**.py]\nindent_size = 8\n\n[vendor/*]\nindent_style = tab\ntab_width = 3\nindent_size = tab\n");
  g_assert_cmpstr(config_of(root, "notes.txt", &style), ==, ".editorconfig");
  g_assert_cmpint(style.tabs, ==, 0);
  g_assert_cmpint(style.width, ==, 4);
  config_of(root, "src/main.c", &style); /* no "/" in the glob: any folder */
  g_assert_cmpint(style.width, ==, 2);
  config_of(root, "Makefile", &style);
  g_assert_cmpint(style.tabs, ==, 1);
  g_assert_cmpint(style.width, ==, 4);
  config_of(root, "lib/a/b.py", &style);
  g_assert_cmpint(style.width, ==, 8);
  config_of(root, "vendor/x.txt", &style); /* indent_size = tab: tab_width */
  g_assert_cmpint(style.tabs, ==, 1);
  g_assert_cmpint(style.width, ==, 3);
  config_of(root, "vendor/deep/x.txt", &style); /* "*" stays in its folder */
  g_assert_cmpint(style.tabs, ==, 0);

  /* A nearer one wins; one above "root = true" is not read. */
  put(root, "sub/.editorconfig", "[*.c]\nindent_size = 3\n");
  config_of(root, "sub/x.c", &style);
  g_assert_cmpint(style.width, ==, 3);
  g_assert_cmpint(style.tabs, ==, 0);
  put(root, "other/.editorconfig", "# own rules\nroot = true\n[*.c]\nindent_style = tab\n");
  config_of(root, "other/x.c", &style);
  g_assert_cmpint(style.tabs, ==, 1);
  g_assert_cmpint(style.width, ==, 0); /* not said */
  g_free(root);
}

/* .clang-format: for C and C++ files only, its Cpp section, with the styles' defaults. */
static void test_clang_format(void)
{
  char *root = g_dir_make_tmp("t-code-indent-XXXXXX", NULL);
  IndentStyle style;

  put(root, ".clang-format",
      "---\nLanguage: JavaScript\nIndentWidth: 8\n---\nLanguage: Cpp\nBasedOnStyle: LLVM\nIndentWidth: 3 # ours\n"
      "UseTab: ForIndentation\n...\n");
  g_assert_cmpstr(config_of(root, "a.cpp", &style), ==, ".clang-format");
  g_assert_cmpint(style.tabs, ==, 1);
  g_assert_cmpint(style.width, ==, 3);
  g_assert_null(config_of(root, "a.py", &style));
  g_assert_cmpint(style.tabs, ==, -1);
  g_assert_cmpint(style.width, ==, 0);

  put(root, "webkit/.clang-format", "BasedOnStyle: WebKit\n");
  config_of(root, "webkit/a.h", &style);
  g_assert_cmpint(style.tabs, ==, 0);
  g_assert_cmpint(style.width, ==, 4);

  /* .editorconfig first, .clang-format for the rest. */
  put(root, "both/.editorconfig", "root = true\n[*]\nindent_style = space\n");
  g_assert_cmpstr(config_of(root, "both/a.c", &style), ==, ".editorconfig");
  g_assert_cmpint(style.tabs, ==, 0);
  g_assert_cmpint(style.width, ==, 3);
  g_free(root);
}

/* "head open close" of each block, in order: "0 0 3, 1 2 4". */
static char *blocks(const char *text)
{
  GArray *found = blocks_of(text);
  GString *out = g_string_new(NULL);

  for (guint i = 0; i < found->len; i++) {
    Block *b = &g_array_index(found, Block, i);
    g_string_append_printf(out, "%s%d %d %d", i ? ", " : "", b->head, b->open_line, b->close_line);
  }
  g_array_free(found, TRUE);
  return g_string_free(out, FALSE);
}

static void assert_blocks(const char *text, const char *want)
{
  char *now = blocks(text);

  g_assert_cmpstr(now, ==, want);
  g_free(now);
}

/* A block's head is its '{' line, or the line before a '{' that starts its own line; braces in
 * strings, characters and comments do not count; unclosed blocks are left out. */
static void test_blocks(void)
{
  assert_blocks("int f(void) {\n  if (x) {\n    y();\n  }\n}\n", "0 0 4, 1 1 3");
  assert_blocks("void f()\n{\n  a();\n}\n", "0 1 3"); /* Allman */
  assert_blocks("int a;\n{\n  b();\n}\n", "1 1 3");   /* a bare block */
  assert_blocks("\n{\n}\n", "1 1 2");                 /* nothing above */
  assert_blocks("int a = 1'000; {\n}\n", "0 0 1");    /* a digit separator */
  assert_blocks("x = 0xFF'FF'00 + 1.5'0; {\n}\n", "0 0 1");
  assert_blocks("char c = L'{'; {\n}\n", "0 0 1");                      /* a character, not a separator */
  assert_blocks("s = \"{\"; c = '}'; // {\n/* { */ x {\n}\n", "1 1 2"); /* not the quoted ones */
  assert_blocks("namespace a {\nvoid f() {\n", "");                     /* never closed */
  assert_blocks("struct S {\n  int x;\n};\n", "0 0 2");

  /* Multi-line headers: Allman and K&R, stopping at comments, preprocessor directives and statements. */
  {
    const char *src = "/* doc */\n"
                      "#ifdef X\n"
                      "static void foo(int a,\n"
                      "                int b)\n"
                      "{\n"
                      "  if (a &&\n"
                      "      b) {\n"
                      "    work();\n"
                      "  }\n"
                      "}\n";
    GArray *found = blocks_of(src);
    g_assert_cmpuint(found->len, ==, 2);
    Block *fn = &g_array_index(found, Block, 0);
    g_assert_cmpint(fn->head, ==, 2);
    g_assert_cmpint(fn->head_end, ==, 3);
    g_assert_cmpint(fn->open_line, ==, 4);
    g_assert_cmpint(fn->close_line, ==, 9);
    Block *cond = &g_array_index(found, Block, 1);
    g_assert_cmpint(cond->head, ==, 5);
    g_assert_cmpint(cond->head_end, ==, 6);
    g_assert_cmpint(cond->open_line, ==, 6);
    g_assert_cmpint(cond->close_line, ==, 8);
    g_array_free(found, TRUE);
  }
  /* "} else if (" stops at its own line and does not pull the previous block into the header. */
  {
    const char *src = "if (a) {\n"
                      "  x();\n"
                      "} else if (b &&\n"
                      "           c) {\n"
                      "  y();\n"
                      "}\n";
    GArray *found = blocks_of(src);
    g_assert_cmpuint(found->len, ==, 2);
    Block *el = &g_array_index(found, Block, 1);
    g_assert_cmpint(el->head, ==, 2);
    g_assert_cmpint(el->head_end, ==, 3);
    g_assert_cmpint(el->open_line, ==, 3);
    g_array_free(found, TRUE);
  }
  /* A ';' inside the parentheses does not end the header; lines ending in ',' outside any parenthesis
   * (object members, match arms, initializers) are not part of the next block's header. */
  {
    const char *src = "for (int i = 0;\n"
                      "     i < n;\n"
                      "     i++) {\n"
                      "}\n"
                      "o = {\n"
                      "  a: 1,\n"
                      "  b: {\n"
                      "  },\n"
                      "};\n";
    GArray *found = blocks_of(src);
    g_assert_cmpuint(found->len, ==, 3);
    Block *loop = &g_array_index(found, Block, 0);
    g_assert_cmpint(loop->head, ==, 0);
    g_assert_cmpint(loop->head_end, ==, 2);
    Block *member = &g_array_index(found, Block, 2);
    g_assert_cmpint(member->head, ==, 6);
    g_assert_cmpint(member->head_end, ==, 6);
    g_array_free(found, TRUE);
  }
}

int main(int argc, char **argv)
{
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/detect/spaces", test_spaces);
  g_test_add_func("/detect/tabs", test_tabs);
  g_test_add_func("/detect/nothing-to-go-by", test_nothing_to_go_by);
  g_test_add_func("/detect/crlf", test_crlf);
  g_test_add_func("/detect/cxx-headers", test_cxx_headers);
  g_test_add_func("/detect/objc-m", test_objc_m);
  g_test_add_func("/detect/urls", test_urls);
  g_test_add_func("/detect/editorconfig", test_editorconfig);
  g_test_add_func("/detect/clang-format", test_clang_format);
  g_test_add_func("/blocks/heads", test_blocks);
  return g_test_run();
}
