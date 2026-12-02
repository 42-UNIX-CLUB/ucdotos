// SPDX-License-Identifier: GPL-2.0-or-later
/* Mutation fuzzing of the PNG and JPEG decoders.
 *   imgfuzz ITERATIONS FILE... */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"
static unsigned rng = 99;
static unsigned rnd(void) { rng = rng * 1103515245 + 12345; return rng >> 8; }
int main(int argc, char **argv) {
  int iters = atoi(argv[1]), total = 0, decoded = 0;
  for (int f = 2; f < argc; f++) {
    FILE *fp = fopen(argv[f], "rb"); fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
    unsigned char *orig = malloc(n); fread(orig, 1, n, fp); fclose(fp);
    unsigned char *b = malloc(n + 64);
    for (int it = 0; it < iters; it++) {
      long m = n;
      memcpy(b, orig, n);
      int muts = 1 + rnd() % 8;
      for (int k = 0; k < muts; k++) {
        int op = rnd() % 3;
        long pos = rnd() % m;
        if (op == 0) b[pos] = rnd();
        else if (op == 1) b[pos] ^= 1 << (rnd() % 8);
        else if (op == 2 && m > 10) m = pos + 1;   /* truncate */
      }
      unsigned *px; int w, h;
      int r = b[0] == 0xFF ? image_decode_jpeg(b, m, &px, &w, &h) : image_decode_png(b, m, &px, &w, &h);
      if (r == 0) { decoded++; free(px); }
      total++;
    }
    free(orig); free(b);
  }
  printf("image fuzz: %d files tried, %d still decoded, no crash\n", total, decoded);
  return 0;
}
