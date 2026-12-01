// SPDX-License-Identifier: GPL-2.0-or-later
/* vmbench: five candidate allocators for the address space of one wasm memory (anonymous
 * mmap, munmap, brk), measured on simulated page numbers. MEASUREMENT ONLY: nothing in the
 * kernel or the C library uses this file. docs/syscalls/memory.md, decisions D1 and D2.
 *
 * Every allocator hands out page ranges of a space of NP pages and keeps a high-water mark
 * (`top`): the memory a wasm instance would have had to grow to. No page is touched; only
 * the bookkeeping is measured.
 *   freelist  address-ordered array of free extents, first fit, coalescing
 *   buddy     power-of-two blocks, a free list per order, a byte per page for the order
 *   bitmap    one bit per page, first fit from a hint, word at a time
 *   segfit    free extents in size bins with a bitmap of bins, boundary tags at both ends
 *   slab      size classes up to 32 pages carved from 256-page spans; larger ranges and the
 *             spans themselves from a freelist
 * Usage: vmbench [PAGE_BYTES]    (4096 by default; 65536 for wasm pages) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef unsigned u32;
typedef unsigned long long u64;

#define NP (1u << 18)                 /* pages in the space: 1 GiB of 4 KiB pages */
static u32 P = 4096;                  /* bytes per page */
static u32 top, hiwater;              /* end of the highest range handed out, and its peak */
static u64 steps, maxsteps, cur_steps;/* search work: entries or words looked at */
#define STEP(n) (cur_steps += (n))
static void bump(u32 end) { if (end > top) top = end; if (top > hiwater) hiwater = top; }

/* ---------------- freelist ---------------- */
static struct ext { u32 a, n; } *fl;
static u32 nfl, fl_cap;
static void fl_reset(void) { nfl = 0; if (!fl) { fl_cap = 1 << 16; fl = malloc(fl_cap * sizeof *fl); } }
static long fl_map(u32 n) {
  for (u32 i = 0; i < nfl; i++) {
    STEP(1);
    if (fl[i].n >= n) {
      u32 a = fl[i].a;
      fl[i].a += n; fl[i].n -= n;
      if (!fl[i].n) { memmove(fl + i, fl + i + 1, (nfl - i - 1) * sizeof *fl); nfl--; }
      return a;
    }
  }
  if (top + n > NP) return -1;
  u32 a = top; bump(top + n); return a;
}
static void fl_unmap(u32 a, u32 n) {
  u32 lo = 0, hi = nfl;               /* first extent above a */
  while (lo < hi) { u32 m = (lo + hi) / 2; STEP(1); if (fl[m].a < a) lo = m + 1; else hi = m; }
  int left = lo > 0 && fl[lo - 1].a + fl[lo - 1].n == a;
  int right = lo < nfl && a + n == fl[lo].a;
  if (left && right) { fl[lo - 1].n += n + fl[lo].n; memmove(fl + lo, fl + lo + 1, (nfl - lo - 1) * sizeof *fl); nfl--; lo--; }
  else if (left) { fl[lo - 1].n += n; lo--; }
  else if (right) { fl[lo].a = a; fl[lo].n += n; }
  else {
    if (nfl == fl_cap) { fl_cap *= 2; fl = realloc(fl, fl_cap * sizeof *fl); }
    memmove(fl + lo + 1, fl + lo, (nfl - lo) * sizeof *fl);
    fl[lo].a = a; fl[lo].n = n; nfl++;
  }
  if (fl[lo].a + fl[lo].n == top) { top = fl[lo].a; nfl--; } /* the free tail goes back to the top */
}
static u64 fl_meta(void) { return (u64)nfl * sizeof *fl; }

/* ---------------- buddy ---------------- */
#define MAXO 18                       /* 2^18 pages = NP */
static u32 *bnext, *bprev, bhead[MAXO + 1];
static unsigned char *bord;           /* order of a free block's head; 0xff = not a free head */
static unsigned char *aord;           /* order of an allocated block's head */
#define NIL 0xffffffffu
static void b_push(u32 a, int k) { bord[a] = k; bprev[a] = NIL; bnext[a] = bhead[k]; if (bhead[k] != NIL) bprev[bhead[k]] = a; bhead[k] = a; }
static void b_del(u32 a, int k) {
  if (bprev[a] != NIL) bnext[bprev[a]] = bnext[a]; else bhead[k] = bnext[a];
  if (bnext[a] != NIL) bprev[bnext[a]] = bprev[a];
  bord[a] = 0xff;
}
static void b_reset(void) {
  if (!bnext) { bnext = malloc(NP * 4); bprev = malloc(NP * 4); bord = malloc(NP); aord = malloc(NP); }
  memset(bord, 0xff, NP);
  for (int k = 0; k <= MAXO; k++) bhead[k] = NIL;
  b_push(0, MAXO);
}
static long b_map(u32 n) {
  int k = 0;
  while ((1u << k) < n) k++;
  int j = k;
  while (j <= MAXO && bhead[j] == NIL) { j++; STEP(1); }
  if (j > MAXO) return -1;
  u32 a = bhead[j];
  b_del(a, j);
  while (j > k) { j--; b_push(a + (1u << j), j); STEP(1); }
  aord[a] = k;
  bump(a + (1u << k));
  return a;
}
static void b_free_block(u32 a, int k) {
  while (k < MAXO) {
    u32 b = a ^ (1u << k);
    STEP(1);
    if (bord[b] != k) break;
    b_del(b, k);
    a &= b; k++;
  }
  b_push(a, k);
}
static void b_unmap(u32 a, u32 n) {
  int k = aord[a];
  if ((1u << k) >= n && (n > (1u << k) / 2 || k == 0)) { b_free_block(a, k); }
  else {                              /* a partial unmap: the range as aligned power-of-two pieces */
    u32 end = a + n;
    while (a < end) { int j = 0; while (!(a & (1u << j)) && a + (2u << j) <= end && j < MAXO) j++; b_free_block(a, j); a += 1u << j; }
  }
}
static u64 b_meta(void) { return (u64)NP * 10; } /* next, prev, two order bytes per page */

/* ---------------- bitmap ---------------- */
static u32 *bm, bm_hint;
static void bm_reset(void) { if (!bm) bm = malloc(NP / 8); memset(bm, 0, NP / 8); bm_hint = 0; }
static int bm_get(u32 p) { return bm[p >> 5] >> (p & 31) & 1; }
static void bm_set(u32 a, u32 n, int v) {
  while (n) {
    u32 w = a >> 5, o = a & 31, k = 32 - o < n ? 32 - o : n;
    u32 m = (k == 32 ? 0xffffffffu : ((1u << k) - 1)) << o;
    if (v) bm[w] |= m; else bm[w] &= ~m;
    a += k; n -= k;
  }
}
static long bm_map(u32 n) {          /* runs of zero bits found a word at a time (count trailing zeros) */
  u32 p = bm_hint, start = p, run = 0;
  while (p < NP) {
    STEP(1);
    u32 o = p & 31, w = bm[p >> 5] >> o, avail = 32 - o, k;
    if (w & 1) { k = ~w ? (u32)__builtin_ctz(~w) : 32; if (k > avail) k = avail; p += k; run = 0; continue; }
    k = w ? __builtin_ctz(w) : avail;
    if (k > avail) k = avail;
    if (!run) start = p;
    run += k; p += k;
    if (run >= n) break;
  }
  if (run < n) return -1;
  bm_set(start, n, 1);
  if (start == bm_hint) bm_hint = start + n;
  bump(start + n);
  return start;
}
static void bm_unmap(u32 a, u32 n) {
  bm_set(a, n, 0);
  if (a < bm_hint) bm_hint = a;
  if (a + n == top) { while (top && !bm_get(top - 1)) { top--; STEP(1); } }
}
static u64 bm_meta(void) { return NP / 8; }

/* ---------------- segfit ---------------- */
/* Free extents in 64 size bins (powers of two, 4 sub-bins each) with a bitmap of non-empty
 * bins; boundary tags (the length of a free extent at its first and last page) find the
 * neighbours in O(1). The same design as tools/bench/malloc/malloc-bins.c, on pages. */
static u32 *sg_head, *sg_tail, *sg_next, *sg_prev, sg_bin[64], sg_bits[2];
static int sg_binof(u32 n) { int l = 31 - __builtin_clz(n); return l < 2 ? (int)n - 1 : 4 * (l - 1) + (int)((n >> (l - 2)) & 3) - 4 + 3; }
static void sg_link(u32 a, u32 n) {
  int b = sg_binof(n);
  sg_head[a] = n; sg_tail[a + n - 1] = n;
  sg_prev[a] = NIL; sg_next[a] = sg_bin[b];
  if (sg_bin[b] != NIL) sg_prev[sg_bin[b]] = a;
  sg_bin[b] = a; sg_bits[b >> 5] |= 1u << (b & 31);
}
static void sg_unlink(u32 a) {
  u32 n = sg_head[a]; int b = sg_binof(n);
  if (sg_prev[a] != NIL) sg_next[sg_prev[a]] = sg_next[a]; else { sg_bin[b] = sg_next[a]; if (sg_bin[b] == NIL) sg_bits[b >> 5] &= ~(1u << (b & 31)); }
  if (sg_next[a] != NIL) sg_prev[sg_next[a]] = sg_prev[a];
  sg_head[a] = 0; sg_tail[a + n - 1] = 0;
}
static void sg_reset(void) {
  if (!sg_head) { sg_head = calloc(NP + 1, 4); sg_tail = calloc(NP + 1, 4); sg_next = malloc(NP * 4); sg_prev = malloc(NP * 4); }
  memset(sg_head, 0, (NP + 1) * 4); memset(sg_tail, 0, (NP + 1) * 4);
  for (int b = 0; b < 64; b++) sg_bin[b] = NIL;
  sg_bits[0] = sg_bits[1] = 0;
}
static long sg_map(u32 n) {
  int b = sg_binof(n);
  for (u32 a = sg_bin[b]; a != NIL; a = sg_next[a]) { STEP(1); if (sg_head[a] >= n) { b = -1; u32 len = sg_head[a]; sg_unlink(a); if (len > n) sg_link(a + n, len - n); return a; } }
  for (int w = (b + 1) >> 5; w < 2; w++) {
    u32 m = sg_bits[w] & (w == (b + 1) >> 5 ? ~0u << ((b + 1) & 31) : ~0u);
    STEP(1);
    if (m) { u32 a = sg_bin[w * 32 + __builtin_ctz(m)], len = sg_head[a]; sg_unlink(a); if (len > n) sg_link(a + n, len - n); return a; }
  }
  if (top + n > NP) return -1;
  u32 a = top; bump(top + n); return a;
}
static void sg_unmap(u32 a, u32 n) {
  if (a && sg_tail[a - 1]) { u32 l = sg_tail[a - 1]; sg_unlink(a - l); a -= l; n += l; }
  if (a + n < top && sg_head[a + n]) { u32 l = sg_head[a + n]; sg_unlink(a + n); n += l; }
  if (a + n == top) { top = a; return; }  /* the free tail goes back to the top */
  sg_link(a, n);
}
static u64 sg_meta(void) { return (u64)NP * 16; }

/* ---------------- slab ---------------- */
#define SPAN 256
static const u32 cls[] = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32};
#define NCLS (sizeof cls / sizeof *cls)
struct span { u32 base, used, nslot; u32 bits[8]; struct span *next; int c; };
static struct span *partial[NCLS];
static struct span **span_of;         /* page -> span, for unmap */
static u32 nspans;
static int cls_of(u32 n) { for (u32 i = 0; i < NCLS; i++) if (cls[i] >= n) return i; return -1; }
static void s_reset(void) {
  fl_reset();
  if (!span_of) span_of = calloc(NP, sizeof *span_of);
  else memset(span_of, 0, NP * sizeof *span_of);
  for (u32 i = 0; i < NCLS; i++) partial[i] = 0;
  nspans = 0;
}
static long s_map(u32 n) {
  int c = cls_of(n);
  if (c < 0) return fl_map(n);
  struct span *s = partial[c];
  if (!s) {
    long b = fl_map(SPAN);
    if (b < 0) return -1;
    s = calloc(1, sizeof *s);
    s->base = b; s->c = c; s->nslot = SPAN / cls[c];
    s->next = partial[c]; partial[c] = s;
    for (u32 i = 0; i < SPAN; i++) span_of[b + i] = s;
    nspans++;
  }
  u32 i = 0;
  for (u32 w = 0; w < 8; w++) { STEP(1); if (s->bits[w] != 0xffffffffu) { i = w * 32 + __builtin_ctz(~s->bits[w]); break; } }
  s->bits[i >> 5] |= 1u << (i & 31);
  if (++s->used == s->nslot) partial[c] = s->next;
  return s->base + i * cls[c];
}
static void s_unmap(u32 a, u32 n) {
  struct span *s = span_of[a];
  if (!s) { fl_unmap(a, n); return; }
  u32 i = (a - s->base) / cls[s->c];
  int was_full = s->used == s->nslot;
  s->bits[i >> 5] &= ~(1u << (i & 31));
  s->used--;
  if (was_full) { s->next = partial[s->c]; partial[s->c] = s; }
  if (!s->used) {                     /* an empty span goes back for any use */
    struct span **pp = &partial[s->c];
    while (*pp != s) pp = &(*pp)->next;
    *pp = s->next;
    for (u32 k = 0; k < SPAN; k++) span_of[s->base + k] = 0;
    fl_unmap(s->base, SPAN);
    free(s); nspans--;
  }
}
static u64 s_meta(void) { return fl_meta() + (u64)nspans * sizeof(struct span) + (u64)NP * sizeof *span_of; }

/* ---------------- driver ---------------- */
struct alloc { const char *name; void (*reset)(void); long (*map)(u32); void (*unmap)(u32, u32); u64 (*meta)(void); u64 per_page; };
static const struct alloc A[] = {
  {"freelist", fl_reset, fl_map, fl_unmap, fl_meta, 0},
  {"buddy", b_reset, b_map, b_unmap, b_meta, 10},
  {"bitmap", bm_reset, bm_map, bm_unmap, bm_meta, 0},
  {"segfit", sg_reset, sg_map, sg_unmap, sg_meta, 16},
  {"slab", s_reset, s_map, s_unmap, s_meta, sizeof(void *)},
};
static const struct alloc *X;
static u32 rs = 1;
static u32 rnd(void) { rs = rs * 1103515245u + 12345u; return rs >> 8; }
static double now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
static u32 pages_for(u64 bytes) { u32 n = (bytes + P - 1) / P; return n ? n : 1; }
/* malloc-like sizes for mmap: 16 KiB times a power of two from 1 to 128, plus 0 to 48 KiB
 * (16 KiB to about 2 MiB, each power equally likely) */
static u64 size_malloc(void) { return ((16ull << 10) << (rnd() % 8)) + (u64)(rnd() % 4) * (16 << 10); }

#define LIVE 2000                     /* slots */
#define WIN 500                       /* live mappings in the churn tests (about 250 MiB) */
static u32 la[LIVE], ln[LIVE];
static u64 live_bytes, peak_live;
static void reset_all(void) { X->reset(); top = hiwater = 0; steps = maxsteps = 0; memset(ln, 0, sizeof ln); live_bytes = peak_live = 0; }
static void do_map(int slot, u64 bytes) {
  u32 n = pages_for(bytes);
  cur_steps = 0;
  long a = X->map(n);
  steps += cur_steps; if (cur_steps > maxsteps) maxsteps = cur_steps;
  if (a < 0) { printf("  %s: out of space\n", X->name); exit(1); }
  la[slot] = a; ln[slot] = n; live_bytes += (u64)n * P; if (live_bytes > peak_live) peak_live = live_bytes;
}
static void do_unmap(int slot) {
  if (!ln[slot]) return;
  cur_steps = 0;
  X->unmap(la[slot], ln[slot]);
  steps += cur_steps; if (cur_steps > maxsteps) maxsteps = cur_steps;
  live_bytes -= (u64)ln[slot] * P; ln[slot] = 0;
}
static __attribute__((noinline)) double batch(int pairs) {
  double t = now_ns();
  for (int i = 0; i < pairs; i++) { int s = rnd() % WIN; do_unmap(s); do_map(s, size_malloc()); }
  return (now_ns() - t) / pairs;
}

int main(int argc, char **argv) {
  if (argc > 1) P = atoi(argv[1]);
  printf("vmbench: page %u bytes, space %u pages (%llu MiB)\n", P, NP, (u64)NP * P >> 20);
  printf("%-9s %10s %10s | %9s %9s | %9s %8s %8s | %9s %9s\n", "", "pair ns", "first", "meta B", "B/map", "malloc", "arena", "arena2", "worst", "worst ns");
  for (u32 x = 0; x < sizeof A / sizeof *A; x++) {
    X = &A[x];
    /* 1. ns per unmap+map pair in steady state with 500 live mappings */
    reset_all(); rs = 1;
    for (int i = 0; i < WIN; i++) do_map(i, size_malloc());
    double first = batch(20000), best = first;
    for (int r = 0; r < 20; r++) { double t = batch(20000); if (t < best) best = t; }
    /* 2. malloc-like churn: 200,000 replacements in a window of 500; high water over peak live */
    reset_all(); rs = 7;
    for (int i = 0; i < 200000; i++) { int s = rnd() % WIN; do_unmap(s); do_map(s, size_malloc()); }
    u32 live_maps = 0; for (int i = 0; i < LIVE; i++) live_maps += ln[i] != 0;
    u64 meta = X->meta();
    double frag_m = (double)hiwater * P / peak_live;
    /* 3. arena-like: 3 rounds of 512 arenas of 256 KiB of which 7 in 8 are freed (64 survive
     * each round), then 256 regions of 1 MiB mapped and freed again */
    reset_all(); rs = 3;
    for (int r = 0; r < 3; r++) {
      for (int i = 0; i < 512; i++) do_map(r * 512 + i, 256u << 10);
      for (int i = 0; i < 512; i++) if (i & 7) do_unmap(r * 512 + i);
      for (int i = 0; i < 256; i++) do_map(1700 + i, 1u << 20);
      for (int i = 0; i < 256; i++) do_unmap(1700 + i);
    }
    double frag_a = (double)hiwater * P / peak_live;
    /* 3b. growing arenas: each round frees every other region and maps larger ones */
    reset_all(); rs = 5;
    for (int i = 0; i < 1000; i++) do_map(i, 64u << 10);
    for (int r = 1; r <= 4; r++) { for (int i = 0; i < 1000; i += 2) do_unmap(i); for (int i = 0; i < 1000; i += 2) do_map(i, (64u << 10) << r); }
    double frag_a2 = (double)hiwater * P / peak_live;
    /* 4. worst search: 20,000 single pages, every other one freed, then 200 maps of 2 pages */
    reset_all();
    static u32 wa[20000];
    for (int i = 0; i < 20000; i++) { cur_steps = 0; wa[i] = X->map(1); }
    for (int i = 0; i < 20000; i += 2) X->unmap(wa[i], 1);
    maxsteps = 0;
    double t = now_ns();
    for (int i = 0; i < 200; i++) { cur_steps = 0; X->map(2); if (cur_steps > maxsteps) maxsteps = cur_steps; }
    double wns = (now_ns() - t) / 200;
    printf("%-9s %10.1f %10.1f | %9llu %9llu | %9.2f %8.2f %8.2f | %9llu %9.0f\n", X->name, best, first,
           meta, live_maps ? meta / live_maps : 0, frag_m, frag_a, frag_a2, maxsteps, wns);
  }
  printf("pair ns: best of 20 batches of 20,000 unmap+map pairs, and the first batch. meta B: bookkeeping\n"
         "bytes after the malloc-like run, B/map: per live mapping. malloc, arena, arena2: high water over\n"
         "peak live bytes (1.00 is perfect). worst: entries or words looked at by the slowest of 200 maps\n"
         "of 2 pages among 10,000 one-page holes; worst ns: their mean time.\n");
  return 0;
}
