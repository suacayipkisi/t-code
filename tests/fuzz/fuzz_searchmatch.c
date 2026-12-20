/*
 * The Search panel's text work (src/search/searchmatch.c): the ripgrep / grep command for a query,
 * finding the matches in a printed line, the snippet the panel shows, and Replace. The input is a
 * flags byte (bit 0 match case, 1 whole word, 2 regular expression), then the query, the replacement,
 * the include and the exclude globs, each ended by a '\n', then one line as ripgrep prints it
 * ("path\0line:text").
 *
 * Checked: the commands end with NULL; each hit's match lies inside its line and its column is
 * 1-based; the replacements are in order, apart and inside the text, and can be made.
 */
#include "fuzz.h"

#include "search/searchmatch.h"

static void on_hit(const SearchHit *hit, gpointer data G_GNUC_UNUSED)
{
  size_t length = strlen(hit->text);

  FUZZ_CHECK(hit->line > 0 && hit->column >= 1);
  FUZZ_CHECK(hit->start >= 0 && hit->start <= hit->end && (size_t)hit->end <= length);
  char *match = NULL, *after = NULL, *before = search_snippet(hit->text, hit->start, hit->end, &match, &after);
  FUZZ_CHECK(before && match && after);
  g_free(before);
  g_free(match);
  g_free(after);
}

static void free_argv(char **argv)
{
  int n = 0;

  FUZZ_CHECK(argv);
  while (argv[n])
    n++;
  FUZZ_CHECK(n > 0);
  g_strfreev(argv);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, MIN(size, 4096) }; /* longer lines only make a regular expression slower */
  uint8_t flags = fuzz_take_byte(&in);
  /* the query and the replacement come from the panel's entries, which hold UTF-8: made valid (a
   * pattern that is not may crash GRegex); the globs and the printed line stay any bytes */
  char *raw = fuzz_take_until(&in, '\n', NULL), *text = g_utf8_make_valid(raw, -1);
  g_free(raw);
  raw = fuzz_take_until(&in, '\n', NULL);
  char *replacement = g_utf8_make_valid(raw, -1);
  g_free(raw);
  char *include = fuzz_take_until(&in, '\n', NULL), *exclude = fuzz_take_until(&in, '\n', NULL);
  SearchQuery q = { .text = text,
                    .match_case = flags & 1,
                    .whole_word = (flags >> 1) & 1,
                    .regex = (flags >> 2) & 1,
                    .include = include,
                    .exclude = exclude };

  for (int ripgrep = 0; ripgrep < 2; ripgrep++) {
    free_argv(search_argv(&q, ripgrep));
    free_argv(search_files_argv(&q, ripgrep));
  }

  GError *error = NULL;
  GRegex *regex = strlen(text) <= 128 ? search_regex(&q, &error) : NULL;
  g_clear_error(&error);
  (void)search_parse_line((const char *)in.data, in.size, regex, on_hit, NULL);

  if (regex) {
    char *line = fuzz_take_until(&in, '\0', NULL); /* a string: up to a NUL */
    size_t length = strlen(line);
    GArray *edits = g_utf8_validate(line, -1, NULL) ? search_edits(regex, line, replacement, q.regex, &error) : NULL;
    g_clear_error(&error);
    if (edits) {
      int end = 0;
      for (guint i = 0; i < edits->len; i++) {
        SearchEdit *e = &g_array_index(edits, SearchEdit, i);
        FUZZ_CHECK(e->start >= end && e->start <= e->end && (size_t)e->end <= length && e->text);
        end = e->end;
      }
      char *made = search_apply_edits(line, edits);
      FUZZ_CHECK(made);
      g_free(made);
      search_edits_free(edits);
    }
    g_free(line);
    g_regex_unref(regex);
  }
  g_free(text);
  g_free(replacement);
  g_free(include);
  g_free(exclude);
  return 0;
}
