// SPDX-License-Identifier: GPL-2.0-or-later
/* native stress test of a prototype allocator: random malloc/free/realloc, every block filled
 * with a pattern and checked before it is freed; also checks 16-byte alignment and overlap */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
void *pm_malloc(size_t), pm_free(void *), *pm_realloc(void *, size_t), *pm_calloc(size_t, size_t);
#define N 4000
static unsigned char *p[N]; static size_t sz[N]; static unsigned char tag[N];
int main(int argc, char **argv) {
  unsigned x = argc > 1 ? atoi(argv[1]) : 1; long ops = 0, bad = 0;
  for (long it = 0; it < 3000000; it++) {
    x = x * 1103515245u + 12345u; int i = (x >> 8) % N; unsigned r = x >> 20;
    if (p[i]) { for (size_t k = 0; k < sz[i]; k++) if (p[i][k] != (unsigned char)(tag[i] + k)) { bad++; break; } }
    if (p[i] && (r & 3) == 0) { /* realloc */
      size_t n = (r >> 2) % 3000 + 1; size_t keep = n < sz[i] ? n : sz[i];
      unsigned char *q = pm_realloc(p[i], n); if (!q) { puts("realloc NULL"); return 1; }
      for (size_t k = 0; k < keep; k++) if (q[k] != (unsigned char)(tag[i] + k)) { bad++; break; }
      p[i] = q; sz[i] = n;
    } else {
      pm_free(p[i]); p[i] = 0;
      size_t n = (r & 1) ? (r >> 1) % 64 : (r >> 1) % ((r & 2) ? 200000 : 4000);
      p[i] = (r & 4) ? pm_calloc(1, n) : pm_malloc(n); sz[i] = n;
      if (!p[i]) { puts("malloc NULL"); return 1; }
      if ((uintptr_t)p[i] & 15) { printf("misaligned %p\n", p[i]); return 1; }
      if (r & 4) for (size_t k = 0; k < n; k++) if (p[i][k]) { bad++; break; }
    }
    tag[i] = x; for (size_t k = 0; k < sz[i]; k++) p[i][k] = (unsigned char)(tag[i] + k);
    ops++;
  }
  printf("%ld operations, %ld corrupt\n", ops, bad); return bad != 0;
}
