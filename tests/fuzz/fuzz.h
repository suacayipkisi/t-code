/*
 * What the fuzz targets share (tests/fuzz/fuzz_*.c, built by make fuzz with clang's libFuzzer, under
 * AddressSanitizer and UBSan). Each target is one LLVMFuzzerTestOneInput: it cuts libFuzzer's bytes
 * into the arguments of the code it tries, calls it, and checks what can be checked about the result;
 * a broken check ends the run like a crash, with the input that broke it saved.
 */
#pragma once

#include <glib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* A check about the result: when it fails, says which and stops, so libFuzzer keeps the input. */
#define FUZZ_CHECK(condition)                                                                                          \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                                    \
      abort();                                                                                                         \
    }                                                                                                                  \
  } while (0)

/* Bytes that are read one part at a time: up to a separator byte, or a count of them. */
typedef struct {
  const uint8_t *data;
  size_t size;
} FuzzInput;

/* The bytes up to the next sep (dropped) or to the end, as a NUL-terminated copy (g_free); *length
 * gets their count. A NUL inside stays, so the copy may look shorter as a string. */
static inline char *fuzz_take_until(FuzzInput *in, uint8_t sep, size_t *length)
{
  const uint8_t *end = memchr(in->data, sep, in->size);
  size_t n = end ? (size_t)(end - in->data) : in->size;
  char *part = g_malloc(n + 1);

  memcpy(part, in->data, n);
  part[n] = '\0';
  in->data += end ? n + 1 : n;
  in->size -= end ? n + 1 : n;
  if (length)
    *length = n;
  return part;
}

/* One byte (0 when none is left). */
static inline uint8_t fuzz_take_byte(FuzzInput *in)
{
  if (in->size == 0)
    return 0;
  in->size--;
  return *in->data++;
}

/* GLib's log: what the code warns about broken input is dropped (it is expected, and slow to print);
 * a critical (a g_return_if_fail broken: a bug) or an error ends the run like a crash. */
static GLogWriterOutput fuzz_log(GLogLevelFlags level, const GLogField *fields, gsize n, gpointer data G_GNUC_UNUSED)
{
  if (!(level & (G_LOG_LEVEL_CRITICAL | G_LOG_LEVEL_ERROR)))
    return G_LOG_WRITER_HANDLED;
  g_log_writer_standard_streams(level, fields, n, NULL);
  abort();
}

static inline void fuzz_quiet(void)
{
  static gboolean set;

  if (!set)
    g_log_set_writer_func(fuzz_log, NULL, NULL);
  set = TRUE;
}
