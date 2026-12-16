/*
 * png2ico: PNG images into one Windows icon file, each kept as PNG (Windows Vista and later read
 * those), for t-code.exe's icon (packaging/windows/t-code.rc).
 *
 *   png2ico out.ico 16.png 32.png 48.png 256.png
 *
 * Each image's size comes from its PNG header; one 256 pixels wide is written as 0, as the format
 * wants.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *read_all(const char *path, long *size)
{
  FILE *f = fopen(path, "rb");
  unsigned char *data = NULL;

  if (!f)
    return NULL;
  if (fseek(f, 0, SEEK_END) == 0 && (*size = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 &&
      (data = malloc((size_t)*size)) && fread(data, 1, (size_t)*size, f) != (size_t)*size) {
    free(data);
    data = NULL;
  }
  fclose(f);
  return data;
}

static void put16(FILE *f, unsigned v)
{
  fputc(v & 0xff, f);
  fputc((v >> 8) & 0xff, f);
}

static void put32(FILE *f, uint32_t v)
{
  put16(f, v & 0xffff);
  put16(f, v >> 16);
}

static uint32_t big32(const unsigned char *p)
{
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

int main(int argc, char **argv)
{
  static const unsigned char signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
  int n = argc - 2;
  unsigned char **images;
  long *sizes;

  if (n < 1) {
    fprintf(stderr, "usage: png2ico out.ico image.png...\n");
    return 2;
  }
  images = calloc((size_t)n, sizeof *images);
  sizes = calloc((size_t)n, sizeof *sizes);
  for (int i = 0; i < n; i++) {
    images[i] = read_all(argv[i + 2], &sizes[i]);
    /* the signature, then IHDR first: its length, its name, width, height */
    if (!images[i] || sizes[i] < 24 || memcmp(images[i], signature, 8) != 0 || memcmp(images[i] + 12, "IHDR", 4)) {
      fprintf(stderr, "png2ico: %s is not a PNG image\n", argv[i + 2]);
      return 1;
    }
  }

  FILE *out = fopen(argv[1], "wb");
  if (!out) {
    perror(argv[1]);
    return 1;
  }
  put16(out, 0); /* reserved */
  put16(out, 1); /* an icon */
  put16(out, (unsigned)n);
  uint32_t offset = 6 + 16 * (uint32_t)n;
  for (int i = 0; i < n; i++) {
    uint32_t width = big32(images[i] + 16), height = big32(images[i] + 20);
    fputc(width >= 256 ? 0 : (int)width, out);
    fputc(height >= 256 ? 0 : (int)height, out);
    fputc(0, out); /* no palette */
    fputc(0, out);
    put16(out, 1);  /* planes */
    put16(out, 32); /* bits per pixel */
    put32(out, (uint32_t)sizes[i]);
    put32(out, offset);
    offset += (uint32_t)sizes[i];
  }
  for (int i = 0; i < n; i++)
    fwrite(images[i], 1, (size_t)sizes[i], out);
  if (fclose(out) != 0) {
    perror(argv[1]);
    return 1;
  }
  return 0;
}
