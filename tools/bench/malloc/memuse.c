// SPDX-License-Identifier: GPL-2.0-or-later
/* memory held by the allocator after workloads: wasm pages (64 KiB) at the end of each phase */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned pages(void) { return __builtin_wasm_memory_size(0); }
static unsigned x = 12345;
static unsigned rnd(void) { x = x * 1103515245u + 12345u; return x >> 8; }
static void *live[100000];
int main(void) {
  unsigned p0 = pages();
  /* 1: ubench churn, 1000 live blocks of 16..1040 bytes */
  for (int i = 0; i < 200000; i++) { int s = rnd() % 1000; free(live[s]); live[s] = malloc(16 + (rnd() & 1023)); }
  for (int i = 0; i < 1000; i++) { free(live[i]); live[i] = 0; }
  printf("churn: %u pages (%u KiB) grown\n", pages() - p0, (pages() - p0) * 64);
  /* 2: 100,000 small blocks (32..288 B), free 90% at random, then allocate 4 KiB blocks */
  unsigned p1 = pages(); size_t want = 0;
  for (int i = 0; i < 100000; i++) live[i] = malloc(32 + rnd() % 256);
  for (int i = 0; i < 100000; i++) if (rnd() % 10) { free(live[i]); live[i] = 0; }
  for (int i = 0; i < 3000; i++) { void *q = malloc(4096); memset(q, 1, 4096); want += 4096; }
  printf("fragment: %u more pages (%u KiB) for %zu KiB of 4 KiB blocks\n", pages() - p1, (pages() - p1) * 64, want >> 10);
  /* 3: growing buffer by realloc doubling to 32 MiB, then 32 x 1 MiB */
  unsigned p2 = pages(); char *b = 0; size_t n = 4096;
  while (n <= (32u << 20)) { b = realloc(b, n); memset(b, 2, n); n *= 2; }
  free(b);
  for (int i = 0; i < 32; i++) memset(malloc(1 << 20), 3, 1 << 20);
  printf("realloc then 32 MiB: %u more pages (%u MiB)\n", pages() - p2, (pages() - p2) / 16);
  printf("total %u MiB\n", pages() / 16);
  return 0;
}
