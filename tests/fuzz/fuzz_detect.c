/*
 * What the editor reads from a file's text (src/editor/text/detect.c): its indentation, whether a
 * header is C++, and the web link under the pointer. The input is the text, as it is (any bytes) for
 * the first two and made valid UTF-8 for the link; its first two bytes also pick the byte url_at()
 * looks at.
 *
 * Checked: a found indentation is tabs or 2 to 8 spaces; a found link covers the byte asked about and
 * lies inside the line.
 */
#include "fuzz.h"

#include "editor/text/detect.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  const char *text = (const char *)data;
  gboolean tabs = FALSE;
  int width = 4;

  if (detect_indent(text, size, &tabs, &width) && !tabs)
    FUZZ_CHECK(width >= 2 && width <= 8);
  (void)is_cxx_text(text, size);

  /* url_at() reads a line of the editor's buffer, which is UTF-8: the bytes made valid first (a
   * regular expression in UTF-8 mode may crash on bytes that are not) */
  if (size >= 2) {
    char *line = g_utf8_make_valid(text, size);
    size_t length = strlen(line);
    int index = length ? (data[0] | data[1] << 8) % (int)length : 0, start = -1, end = -1;
    if (url_at(line, length, index, &start, &end))
      FUZZ_CHECK(start >= 0 && start <= index && index < end && (size_t)end <= length);
    g_free(line);
  }
  return 0;
}
