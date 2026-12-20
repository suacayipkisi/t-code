/*
 * Line by line differences (src/git/linediff.c), behind the editor's diff gutter and the side by
 * side comparison. The input is the old text, a NUL, and the new text.
 *
 * Checked: the hunks are in order, apart, and inside both texts; there is one mark per line of the
 * new text; and the gaps, spans and marks are worked out for both sides without going out of bounds.
 */
#include "fuzz.h"

#include "git/linediff.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, size };
  char *old = fuzz_take_until(&in, '\0', NULL), *new = fuzz_take_until(&in, '\0', NULL);
  guint old_lines = line_count(old), new_lines = line_count(new);

  GArray *hunks = line_diff_hunks(old, new);
  guint old_end = 0, new_end = 0;
  for (guint i = 0; i < hunks->len; i++) {
    DiffHunk *h = &g_array_index(hunks, DiffHunk, i);
    FUZZ_CHECK(h->deleted > 0 || h->added > 0);
    FUZZ_CHECK(h->old_start >= old_end && h->new_start >= new_end);
    FUZZ_CHECK(h->old_start + h->deleted <= old_lines && h->new_start + h->added <= new_lines);
    old_end = h->old_start + h->deleted;
    new_end = h->new_start + h->added;
  }
  if (strcmp(old, new) == 0)
    FUZZ_CHECK(hunks->len == 0);

  GArray *marks = line_diff(old, new);
  FUZZ_CHECK(marks->len == new_lines);
  for (guint i = 0; i < marks->len; i++)
    FUZZ_CHECK(g_array_index(marks, guint8, i) <= LINE_DELETED_ABOVE);
  g_array_unref(marks);

  for (int side = 0; side < 2; side++) {
    GArray *gaps = line_diff_gaps(old, new, hunks, NULL, NULL, side);
    for (guint i = 0; i < gaps->len; i++) {
      DiffGap *g = &g_array_index(gaps, DiffGap, i);
      FUZZ_CHECK(g->line >= 0 && g->count >= 0 && g->pad >= 0);
    }
    g_array_unref(gaps);
    GArray *spans = line_diff_spans(old, new, hunks, side);
    for (guint i = 0; i < spans->len; i++) {
      DiffSpan *s = &g_array_index(spans, DiffSpan, i);
      FUZZ_CHECK(s->line >= 0 && (guint)s->line < (side ? old_lines : new_lines));
      FUZZ_CHECK(s->end == -1 || (s->start >= 0 && s->start <= s->end));
    }
    g_array_unref(spans);
  }

  g_array_unref(hunks);
  g_free(old);
  g_free(new);
  return 0;
}
