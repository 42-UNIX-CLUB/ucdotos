// SPDX-License-Identifier: GPL-2.0-or-later
/* PROTOTYPE, for measurement only. Boundary tags plus segregated free lists with a bitmap:
 * free() merges with both neighbours in O(1), malloc() finds a bin in O(1) and scans at most
 * one list. Chunks: [u32 prev_size][u32 size|flags][payload]; payload is 16-byte aligned. */
#include <stddef.h>
#include <string.h>
#include <errno.h>
typedef unsigned u32;
extern unsigned char __heap_base;
void free(void *);
#define INUSE 1u
#define PINUSE 2u
#define FLAGS 3u
struct ch { u32 prev_size, size; struct ch *next, *prev; };
#define CH(p) ((struct ch *)((unsigned char *)(p) - 8))
#define MEM(c) ((void *)((unsigned char *)(c) + 8))
#define SZ(c) ((c)->size & ~FLAGS)
#define NEXT(c) ((struct ch *)((unsigned char *)(c) + SZ(c)))
#define NBIN 160
static struct ch *bins[NBIN];
static u32 bitmap[(NBIN + 31) / 32];
static struct ch *top;     /* the last chunk of the heap, free or not: grows in place */
static unsigned char *heap_end;

static int bin_of(u32 s) {
  if (s < 1024) return s >> 4;
  int l = 31 - __builtin_clz(s);              /* 10..31 */
  return 64 + (l - 10) * 4 + ((s >> (l - 2)) & 3);
}
static void unlink_ch(struct ch *c) {
  int i = bin_of(SZ(c));
  if (c->prev) c->prev->next = c->next; else { bins[i] = c->next; if (!c->next) bitmap[i >> 5] &= ~(1u << (i & 31)); }
  if (c->next) c->next->prev = c->prev;
}
static void link_ch(struct ch *c) {
  int i = bin_of(SZ(c));
  c->prev = 0; c->next = bins[i];
  if (c->next) c->next->prev = c;
  bins[i] = c; bitmap[i >> 5] |= 1u << (i & 31);
}
static void set_free(struct ch *c, u32 s) {  /* mark c free with size s; tell the next chunk */
  c->size = s | (c->size & PINUSE);
  struct ch *n = NEXT(c);
  n->prev_size = s; n->size &= ~PINUSE;
}
/* the heap ends with a 16-byte in-use fence chunk so NEXT() of the last chunk is valid */
static int grow(u32 need) {
  u32 pages = (need + 32 + 65535) >> 16;
  u32 old = __builtin_wasm_memory_grow(0, pages);
  if (old == (u32)-1) return 0;
  unsigned char *start = (unsigned char *)(size_t)(old << 16), *end = start + (pages << 16);
  struct ch *c;
  if (!heap_end) { start = (unsigned char *)((((size_t)&__heap_base + 15) & ~15u) + 8); c = (struct ch *)start; c->size = PINUSE; }
  else if (start == heap_end) c = (struct ch *)(heap_end - 16 - 8); /* reuse the old fence */
  else { c = (struct ch *)(start + 8); c->size = PINUSE; }       /* someone else grew memory */
  struct ch *fence = (struct ch *)(end - 16 - 8);
  u32 s = (unsigned char *)fence - (unsigned char *)c;
  c->size = s | (c->size & PINUSE) | INUSE;
  fence->size = 16 | INUSE | PINUSE;
  heap_end = end;
  free(MEM(c));
  return 1;
}
static struct ch *take(u32 need) {
  int i = bin_of(need);
  for (struct ch *c = bins[i]; c; c = c->next) if (SZ(c) >= need) return c;
  int w = (i + 1) >> 5;
  u32 m = (i + 1) & 31 ? bitmap[w] & (~0u << ((i + 1) & 31)) : bitmap[w];
  while (!m) { if (++w >= (NBIN + 31) / 32) return 0; m = bitmap[w]; }
  return bins[(w << 5) + __builtin_ctz(m)];
}
#define MALLOC_MAX 0x7fffffffu
void *malloc(size_t n) {
  if (n > MALLOC_MAX - 64) { errno = ENOMEM; return 0; }
  u32 need = n + 8 < 16 ? 16 : ((u32)n + 8 + 15) & ~15u;
  struct ch *c = take(need);
  if (!c) { if (!grow(need)) { errno = ENOMEM; return 0; } c = take(need); }
  unlink_ch(c);
  u32 s = SZ(c);
  if (s - need >= 32) {
    struct ch *r = (struct ch *)((unsigned char *)c + need);
    c->size = need | (c->size & PINUSE) | INUSE;
    r->size = PINUSE; set_free(r, s - need); link_ch(r);
  } else {
    c->size |= INUSE; NEXT(c)->size |= PINUSE;
  }
  return MEM(c);
}
void free(void *p) {
  if (!p) return;
  struct ch *c = CH(p);
  u32 s = SZ(c);
  struct ch *n = NEXT(c);
  if (!(n->size & INUSE)) { unlink_ch(n); s += SZ(n); }
  if (!(c->size & PINUSE)) { struct ch *pv = (struct ch *)((unsigned char *)c - c->prev_size); unlink_ch(pv); s += SZ(pv); c = pv; }
  set_free(c, s);
  link_ch(c);
}
void *calloc(size_t a, size_t b) {
  if (b && a > (size_t)-1 / b) { errno = ENOMEM; return 0; }
  void *p = malloc(a * b);
  if (p) memset(p, 0, a * b);
  return p;
}
void *realloc(void *p, size_t n) {
  if (!p) return malloc(n);
  if (!n) { free(p); return 0; }
  if (n > MALLOC_MAX - 64) { errno = ENOMEM; return 0; }
  struct ch *c = CH(p);
  u32 s = SZ(c), need = n + 8 < 16 ? 16 : ((u32)n + 8 + 15) & ~15u;
  if (need <= s) return p;
  for (;;) { /* grow in place: into a free next chunk, or by growing memory when c is last */
    struct ch *nx = NEXT(c);
    if (!(nx->size & INUSE) && s + SZ(nx) >= need) {
      unlink_ch(nx); s += SZ(nx);
      if (s - need >= 32) {
        struct ch *r = (struct ch *)((unsigned char *)c + need);
        c->size = need | (c->size & FLAGS);
        r->size = PINUSE; set_free(r, s - need); link_ch(r);
      } else { c->size = s | (c->size & FLAGS); NEXT(c)->size |= PINUSE; }
      return p;
    }
    unsigned char *fence = (unsigned char *)nx + ((nx->size & INUSE) ? 0 : SZ(nx));
    if (fence + 16 + 8 != heap_end || !grow(need - s)) break;
  }
  void *q = malloc(n);
  if (!q) return 0;
  memcpy(q, p, s - 8);
  free(p);
  return q;
}
