// SPDX-License-Identifier: GPL-2.0-or-later
/* What a write at a large offset costs today, and two sparse layouts simulated in a
 * program (same engine, same wasm): a table of 64 KiB blocks, and sorted extents.
 * The program behind docs/syscalls/files.md sections 3.4 and 4.1.
 * Kept as it ran on 2026-12-01 (recovered from the session log; it was deleted from bin/
 * after the run). To run it: copy it to bin/, then
 *   make B=build-NAME PROGS="sparsebench"
 *   node tools/run.mjs --build=build-NAME --init=/bin/sparsebench
 * Why these choices:
 * - part 1 runs on the real kernel: one pwrite of one byte at 256 MiB into a new file in
 *   /tmp (not stored), timed once (it is 30 ms, far above the clock); memory from
 *   sysinfo(): bufferram is the kernel heap in use, totalram - freeram what the kernel has
 *   claimed from the browser (kernel/syscall.c, sysinfo);
 * - part 2 runs in this program's own memory, not in the kernel: it compares the two
 *   layouts with each other, not with the kernel. Figures are best of 10 for the
 *   sequential and random cases, one run for the single write and the scattered writes;
 * - 64 KiB blocks: the store already keeps files in 64 KiB blocks (kernel/store.c);
 * - extents start at 4 KiB and grow by doubling; a write that would join two extents does
 *   not merge them (left out), so the extent write figures are optimistic;
 * - random offsets come from a fixed linear congruential generator, so runs repeat. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/sysinfo.h>
#include <sys/syscall.h>
static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
static void mem(const char *what) {
  struct sysinfo si; sysinfo(&si);
  printf("  %-44s kernel heap in use %8lu KiB, memory claimed from the browser %8lu MiB\n", what, (unsigned long)si.bufferram / 1024, (unsigned long)((si.totalram - si.freeram) >> 20));
}
/* ---- layout A: a table of block pointers, BLK bytes each, NULL = hole ---- */
#define BLK 65536u
struct ta { unsigned char **blk; unsigned n; unsigned size; };
static void ta_write(struct ta *t, unsigned off, const void *src, unsigned len) {
  unsigned end = off + len, need = (end + BLK - 1) / BLK;
  if (need > t->n) { t->blk = realloc(t->blk, need * sizeof *t->blk); memset(t->blk + t->n, 0, (need - t->n) * sizeof *t->blk); t->n = need; }
  while (len) {
    unsigned b = off / BLK, o = off % BLK, k = BLK - o < len ? BLK - o : len;
    if (!t->blk[b]) t->blk[b] = calloc(1, BLK);
    memcpy(t->blk[b] + o, src, k);
    off += k; src = (const char *)src + k; len -= k;
  }
  if (end > t->size) t->size = end;
}
static void ta_read(struct ta *t, unsigned off, void *dst, unsigned len) {
  while (len) {
    unsigned b = off / BLK, o = off % BLK, k = BLK - o < len ? BLK - o : len;
    if (b < t->n && t->blk[b]) memcpy(dst, t->blk[b] + o, k); else memset(dst, 0, k);
    off += k; dst = (char *)dst + k; len -= k;
  }
}
/* ---- layout B: sorted extents (offset, length, data), binary search ---- */
struct ext { unsigned off, len, cap; unsigned char *d; };
struct tb { struct ext *e; unsigned n, cap, size; };
static int tb_find(struct tb *t, unsigned off) { int lo = 0, hi = (int)t->n - 1, r = -1; while (lo <= hi) { int m = (lo + hi) / 2; if (t->e[m].off <= off) { r = m; lo = m + 1; } else hi = m - 1; } return r; }
static void tb_write(struct tb *t, unsigned off, const void *src, unsigned len) {
  int i = tb_find(t, off);
  if (i >= 0 && off <= t->e[i].off + t->e[i].len) { /* extend the extent that reaches here (merging the next is left out: enough for the measurement) */
    struct ext *x = &t->e[i];
    unsigned need = off - x->off + len;
    if (need > x->cap) { unsigned c = x->cap * 2 > need ? x->cap * 2 : need; x->d = realloc(x->d, c); x->cap = c; }
    memcpy(x->d + (off - x->off), src, len);
    if (need > x->len) x->len = need;
  } else {
    if (t->n == t->cap) { t->cap = t->cap ? t->cap * 2 : 8; t->e = realloc(t->e, t->cap * sizeof *t->e); }
    int at = i + 1;
    memmove(t->e + at + 1, t->e + at, (t->n - at) * sizeof *t->e);
    t->e[at].off = off; t->e[at].len = len; t->e[at].cap = len < 4096 ? 4096 : len; t->e[at].d = malloc(t->e[at].cap);
    memcpy(t->e[at].d, src, len);
    t->n++;
  }
  if (off + len > t->size) t->size = off + len;
}
static void tb_read(struct tb *t, unsigned off, void *dst, unsigned len) {
  while (len) {
    int i = tb_find(t, off);
    unsigned k;
    if (i >= 0 && off < t->e[i].off + t->e[i].len) { k = t->e[i].off + t->e[i].len - off; if (k > len) k = len; memcpy(dst, t->e[i].d + (off - t->e[i].off), k); }
    else { unsigned nx = (unsigned)i + 1 < t->n ? t->e[i + 1].off : ~0u; k = nx - off; if (k > len) k = len; memset(dst, 0, k); }
    off += k; dst = (char *)dst + k; len -= k;
  }
}
static unsigned char buf[1 << 16];
static unsigned rnd = 1;
static unsigned r32(void) { rnd = rnd * 1103515245 + 12345; return rnd >> 1; }
#define BEST(label, expr, reps) do { double b = 1e18; for (int _r = 0; _r < (reps); _r++) { double t0 = now_ms(); expr; double t = now_ms() - t0; if (t < b) b = t; } printf("  %-60s %9.3f ms\n", label, b); } while (0)
int main(void) {
  printf("1. today's dense files\n");
  mem("before");
  int fd = open("/tmp/sp", O_RDWR | O_CREAT | O_TRUNC, 0644);
  double t0 = now_ms();
  pwrite(fd, "x", 1, 256u << 20);
  printf("  one byte written at 256 MiB: %.1f ms\n", now_ms() - t0);
  mem("after the write");
  t0 = now_ms();
  ftruncate(fd, 0);
  close(fd);
  unlink("/tmp/sp");
  printf("  truncated and removed: %.1f ms\n", now_ms() - t0);
  mem("after removing the file");
  printf("2. the same in the two layouts (in this program's memory)\n");
  struct ta a = {0}; struct tb b = {0};
  memset(buf, 7, sizeof buf);
  t0 = now_ms(); ta_write(&a, 256u << 20, "x", 1); printf("  block table: one byte at 256 MiB %.3f ms, table %u entries = %u KiB + one block of %u KiB\n", now_ms() - t0, a.n, a.n * 4 / 1024, BLK / 1024);
  t0 = now_ms(); tb_write(&b, 256u << 20, "x", 1); printf("  extents: one byte at 256 MiB %.3f ms, %u extent of %u KiB\n", now_ms() - t0, b.n, b.e[0].cap / 1024);
  /* 8 MiB sequential in 64 KiB writes, then read back */
  struct ta a2 = {0}; struct tb b2 = {0};
  BEST("block table: 8 MiB sequential writes of 64 KiB", for (unsigned o = 0; o < (8u << 20); o += 65536) ta_write(&a2, o, buf, 65536), 10);
  BEST("extents: 8 MiB sequential writes of 64 KiB", for (unsigned o = 0; o < (8u << 20); o += 65536) tb_write(&b2, o, buf, 65536), 10);
  BEST("block table: 8 MiB sequential reads of 64 KiB", for (unsigned o = 0; o < (8u << 20); o += 65536) ta_read(&a2, o, buf, 65536), 10);
  BEST("extents: 8 MiB sequential reads of 64 KiB", for (unsigned o = 0; o < (8u << 20); o += 65536) tb_read(&b2, o, buf, 65536), 10);
  BEST("block table: 2048 random 4 KiB reads in 8 MiB", for (int i = 0; i < 2048; i++) ta_read(&a2, r32() % ((8u << 20) - 4096), buf, 4096), 10);
  BEST("extents: 2048 random 4 KiB reads in 8 MiB", for (int i = 0; i < 2048; i++) tb_read(&b2, r32() % ((8u << 20) - 4096), buf, 4096), 10);
  /* a sparse file with many small pieces: 1000 writes of 512 B at random places in 1 GiB */
  struct ta a3 = {0}; struct tb b3 = {0};
  rnd = 7; t0 = now_ms(); for (int i = 0; i < 1000; i++) ta_write(&a3, (r32() % (1u << 30)) & ~511u, buf, 512); double ta3 = now_ms() - t0;
  rnd = 7; t0 = now_ms(); for (int i = 0; i < 1000; i++) tb_write(&b3, (r32() % (1u << 30)) & ~511u, buf, 512); double tb3 = now_ms() - t0;
  unsigned ablocks = 0; for (unsigned i = 0; i < a3.n; i++) ablocks += !!a3.blk[i];
  printf("  1000 scattered 512 B writes in 1 GiB: block table %.2f ms, %u blocks = %u MiB of data + %u KiB table\n", ta3, ablocks, ablocks * (BLK >> 10) >> 10, a3.n * 4 / 1024);
  printf("  1000 scattered 512 B writes in 1 GiB: extents %.2f ms, %u extents = %u KiB of data\n", tb3, b3.n, b3.n * 4);
  return 0;
}
