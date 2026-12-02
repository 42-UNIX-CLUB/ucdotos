// SPDX-License-Identifier: GPL-2.0-or-later
/* Decode one PNG or JPEG file and write width, height (4 bytes each, little
 * endian) and the RGBA pixels to standard output, for imgcompare.py. */
#include <stdio.h>
#include <stdlib.h>
#include "web.h"
int main(int argc, char **argv) {
  FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  unsigned char *b = malloc(n); fread(b, 1, n, f); fclose(f);
  unsigned *px; int w, h;
  if ((b[0]==0xFF ? image_decode_jpeg(b, n, &px, &w, &h) : image_decode_png(b, n, &px, &w, &h)) < 0) { printf("FAIL\n"); return 1; }
  fwrite(&w, 4, 1, stdout); fwrite(&h, 4, 1, stdout); fwrite(px, 4, (size_t)w * h, stdout);
  return 0;
}
