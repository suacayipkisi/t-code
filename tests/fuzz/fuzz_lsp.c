/*
 * How a language server's messages are cut out of what it writes ("Content-Length: n\r\n\r\n" then n
 * bytes, src/lsp/channel.c). channel.c is included here, to reach its parse() without a server. The
 * input is a byte that sets how big the pieces it comes in are, then the server's output.
 *
 * Checked: the output read whole and read in pieces gives the same messages, and the channel closes
 * (on a header without a length, or one too long) the same way.
 */
#include "fuzz.h"

#include "lsp/channel.c"

typedef struct {
  GPtrArray *messages;
  gboolean closed;
} Got;

static void on_message(gpointer owner, const char *body)
{
  g_ptr_array_add(((Got *)owner)->messages, g_strdup(body));
}

static void on_closed(gpointer owner)
{
  ((Got *)owner)->closed = TRUE;
}

/* data read in pieces of piece bytes (0: at once), as on_read() does */
static Got read_all(const uint8_t *data, size_t size, size_t piece)
{
  Got got = { g_ptr_array_new_with_free_func(g_free), FALSE };
  Channel ch = { .cancel = g_cancellable_new(),
                 .buf = g_byte_array_new(),
                 .message = on_message,
                 .on_closed = on_closed,
                 .owner = &got };

  for (size_t at = 0; at < size && !ch.closed;) {
    size_t n = piece ? MIN(piece, size - at) : size;
    g_byte_array_append(ch.buf, data + at, n);
    parse(&ch);
    at += n;
  }
  g_byte_array_unref(ch.buf);
  g_object_unref(ch.cancel);
  return got;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  FuzzInput in = { data, size };
  size_t piece = 1 + fuzz_take_byte(&in) * 7; /* 1 to 1786 bytes at a time */

  fuzz_quiet();
  Got whole = read_all(in.data, in.size, 0), pieces = read_all(in.data, in.size, piece);
  FUZZ_CHECK(whole.messages->len == pieces.messages->len);
  for (guint i = 0; i < whole.messages->len; i++)
    FUZZ_CHECK(strcmp(whole.messages->pdata[i], pieces.messages->pdata[i]) == 0);
  FUZZ_CHECK(whole.closed == pieces.closed);
  g_ptr_array_unref(whole.messages);
  g_ptr_array_unref(pieces.messages);
  return 0;
}
