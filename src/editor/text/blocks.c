/*
 * The { } blocks of a text (see blocks.h).
 */
#include "editor/text/blocks.h"

#include <string.h>

/* The start of the line ending at end (end points to its '\n' or inside the line). */
static const char *line_start_of(const char *text, const char *end)
{
  const char *p = end;

  while (p > text && p[-1] != '\n')
    p--;
  return p;
}

/* The last non-space code character on [start, end), skipping comments and strings, or NULL when
 * the line is blank, a preprocessor directive, comment-only or a standalone label ("case x:",
 * "public:", "out:"). */
static const char *line_end_code(const char *start, const char *end)
{
  const char *p = start, *last = NULL;
  gboolean has_paren = FALSE;

  while (p < end && g_ascii_isspace(*p))
    p++;
  if (p == end || *p == '#' || (p + 1 < end && p[0] == '/' && p[1] == '/'))
    return NULL;
  if (*p == '*' && (p + 1 == end || g_ascii_isspace(p[1]) || p[1] == '/'))
    return NULL;
  for (; p < end; p++) {
    if (p + 1 < end && p[0] == '/' && p[1] == '/') {
      break;
    } else if (p + 1 < end && p[0] == '/' && p[1] == '*') {
      for (p += 2; p + 1 < end && !(p[0] == '*' && p[1] == '/'); p++)
        ;
      if (p + 1 < end && p[0] == '*' && p[1] == '/')
        p++;
      else
        break;
    } else if (p + 1 < end && p[0] == '*' && p[1] == '/') {
      /* Closing a multi-line block comment that started above: nothing before it is code. */
      last = NULL;
      p++;
    } else if (*p == '"' || *p == '\'') {
      char quote = *p;
      last = p;
      for (p++; p < end && *p != quote; p++)
        if (*p == '\\' && p + 1 < end)
          p++;
      if (p < end)
        last = p;
    } else if (!g_ascii_isspace(*p)) {
      if (*p == '(' || *p == ')')
        has_paren = TRUE;
      last = p;
    }
  }
  if (last && *last == ':' && !has_paren)
    return NULL;
  return last;
}

/* Whether the ' at p separates a number's digits (C++14, C23: 1'000, 0xFF'FF), not a character literal
 * (u8'a', L'x'): the word before it starts with a digit and a digit or letter follows. */
static gboolean digit_separator(const char *line_start, const char *p)
{
  const char *q = p;

  if (!g_ascii_isalnum(p[1]))
    return FALSE;
  while (q > line_start && (g_ascii_isalnum(q[-1]) || q[-1] == '_' || q[-1] == '.' || q[-1] == '\''))
    q--;
  return q < p && g_ascii_isdigit(*q);
}

/* The ')' minus the '(' in the code of [start, limit), past comments, strings and character literals:
 * above 0, the line closes a parenthesis opened on a line above. */
static int paren_balance(const char *start, const char *limit)
{
  int balance = 0;

  for (const char *p = start; p < limit; p++) {
    if (p + 1 < limit && p[0] == '/' && p[1] == '/')
      break;
    if (p + 1 < limit && p[0] == '/' && p[1] == '*') {
      for (p += 2; p + 1 < limit && !(p[0] == '*' && p[1] == '/'); p++)
        ;
      if (p + 1 >= limit)
        break;
      p++;
    } else if (*p == '\'' && digit_separator(start, p)) {
      /* 1'000: part of the number */
    } else if (*p == '"' || *p == '\'') {
      char quote = *p;
      for (p++; p < limit && *p != quote; p++)
        if (*p == '\\' && p + 1 < limit)
          p++;
    } else if (*p == '(') {
      balance--;
    } else if (*p == ')') {
      balance++;
    }
  }
  return balance;
}

/* The first line of the header whose last line is line (starting at line_start, its code up to limit):
 * the lines above it belong to it while a parenthesis it closes is still open ("void f(int a," over
 * "int b) {"). A line ending in ',' alone ("a: 1," over "b: {") never makes the header longer. */
static int find_header_start(const char *text, const char *line_start, int line, const char *limit)
{
  int balance = paren_balance(line_start, limit);

  while (balance > 0 && line > 0 && line_start > text) {
    const char *prev_end = line_start - 1;
    const char *prev_start = line_start_of(text, prev_end);
    if (!line_end_code(prev_start, prev_end)) /* blank, a comment, a directive */
      break;
    balance += paren_balance(prev_start, prev_end);
    line--;
    line_start = prev_start;
  }
  return line;
}

const char *code_next(CodeScan *scan)
{
  const char *p;

  for (p = scan->p; *p; p++) {
    if (*p == '\n') {
      scan->line++;
      scan->line_start = p + 1;
    } else if (scan->comment) {
      if (p[0] == '*' && p[1] == '/') {
        scan->comment = FALSE;
        p++;
      }
    } else if (p[0] == '/' && p[1] == '/') {
      while (p[1] && p[1] != '\n')
        p++;
    } else if (p[0] == '/' && p[1] == '*') {
      scan->comment = TRUE;
      p++;
    } else if (*p == '\'' && digit_separator(scan->line_start, p)) {
      /* 1'000: part of the number */
    } else if (*p == '"' || *p == '\'') {
      char quote = *p;
      for (p++; *p && *p != quote && *p != '\n'; p++)
        if (*p == '\\' && p[1])
          p++;
      if (!*p)
        break;
      if (*p == '\n') {
        scan->line++;
        scan->line_start = p + 1;
      }
    } else {
      scan->p = p + 1;
      return p;
    }
  }
  scan->p = p;
  return NULL;
}

GArray *blocks_of(const char *text)
{
  GArray *blocks = g_array_new(FALSE, FALSE, sizeof(Block)), *closed;
  GArray *open = g_array_new(FALSE, FALSE, sizeof(guint)); /* indexes of the blocks still open */
  CodeScan scan = { text, text, 0, FALSE };

  for (const char *p; (p = code_next(&scan));) {
    if (*p == '{') {
      gboolean starts_line = TRUE;
      for (const char *q = scan.line_start; q < p; q++)
        starts_line = starts_line && g_ascii_isspace(*q);
      int head = scan.line, head_end = scan.line;
      if (starts_line) {
        const char *prev_end = scan.line_start > text ? scan.line_start - 1 : NULL;
        const char *prev_start = prev_end ? line_start_of(text, prev_end) : NULL;
        const char *last = prev_start ? line_end_code(prev_start, prev_end) : NULL;
        if (last && !strchr(";{}", *last)) {
          head_end = scan.line - 1;
          head = find_header_start(text, prev_start, head_end, prev_end);
        }
      } else {
        head = find_header_start(text, scan.line_start, scan.line, p);
      }
      Block b = { head, head_end, scan.line, -1 };
      guint index = blocks->len;
      g_array_append_val(blocks, b);
      g_array_append_val(open, index);
    } else if (*p == '}' && open->len > 0) {
      g_array_index(blocks, Block, g_array_index(open, guint, open->len - 1)).close_line = scan.line;
      g_array_set_size(open, open->len - 1);
    }
  }
  closed = g_array_sized_new(FALSE, FALSE, sizeof(Block), blocks->len);
  for (guint i = 0; i < blocks->len; i++)
    if (g_array_index(blocks, Block, i).close_line >= 0)
      g_array_append_val(closed, g_array_index(blocks, Block, i));
  g_array_free(open, TRUE);
  g_array_free(blocks, TRUE);
  return closed;
}
