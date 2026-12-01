// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: memory (brk, mmap, munmap, mremap, mprotect, msync, the mlock family,
 * mincore, madvise, membarrier).
 *
 * Page size: UC.OS counts these calls in 64 KiB pages (the wasm page), Linux x86_64 in
 * 4 KiB pages. Every address and length here is a multiple of 64 KiB, which is aligned on
 * both, and "unaligned" always means one byte past a boundary. Only the first byte of a
 * mincore vector is read, since the number of entries differs.
 *
 * Memory for the calls that do not need mmap comes from mem_buf(): a private anonymous
 * mapping on Linux, and malloc memory on UC.OS (where the whole wasm memory is one
 * private anonymous mapping). No case touches memory it has made read-only. */
#include "sp.h"
#ifndef __wasm__
#include <sys/mman.h>
#include <linux/membarrier.h>
#endif
#ifndef PROT_READ
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#endif
#ifndef PROT_GROWSDOWN
#define PROT_GROWSDOWN 0x01000000
#define PROT_GROWSUP 0x02000000
#endif
#ifndef MAP_SHARED
#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#endif
#ifndef MAP_SHARED_VALIDATE
#define MAP_SHARED_VALIDATE 0x03
#endif
#ifndef MAP_FIXED
#define MAP_FIXED 0x10
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS 0x20
#endif
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifndef MREMAP_MAYMOVE
#define MREMAP_MAYMOVE 1
#define MREMAP_FIXED 2
#endif
#ifndef MS_ASYNC
#define MS_ASYNC 1
#define MS_INVALIDATE 2
#define MS_SYNC 4
#endif
#ifndef MCL_CURRENT
#define MCL_CURRENT 1
#define MCL_FUTURE 2
#endif
#ifndef MCL_ONFAULT
#define MCL_ONFAULT 4
#endif
#ifndef MLOCK_ONFAULT
#define MLOCK_ONFAULT 1
#endif
#ifndef MADV_NORMAL
#define MADV_NORMAL 0
#define MADV_RANDOM 1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED 3
#define MADV_DONTNEED 4
#endif
#ifndef MEMBARRIER_CMD_QUERY
#define MEMBARRIER_CMD_QUERY 0
#define MEMBARRIER_CMD_GLOBAL 1
#endif

#define PG 65536L                           /* a page on both systems (see the top) */
#define UNMAPPED ((void *)0xfffe0000UL)     /* unmapped on both; the range [x, x + PG) ends below 4 GiB, so it does not wrap on wasm32 */
#define NBUF 4                              /* pages in mem_buf() */

/* mmap and mremap return an address; an error is -4095..-1 (unsigned compare: on wasm32
 * an address above 2 GiB is negative as a long) */
static int is_err(long r) { return (unsigned long)r >= (unsigned long)-4095L; }
static void T_map(const char *key, long r) { if (is_err(r)) T_ret(key, r); else T_ok(key, 0); }
static long map_anon(long len) { return sc(SYS_mmap, 0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); }

static char *mem_buf(void) {
  static char *p;
  if (p) return p;
#ifdef __wasm__
  char *m = malloc((NBUF + 1) * PG);
  if (!m) return 0;
  p = (char *)(((unsigned long)m + PG - 1) & ~(unsigned long)(PG - 1));
#else
  void *m = mmap(0, NBUF * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (m == MAP_FAILED) return 0;
  p = m;
#endif
  return p;
}

/* ---- brk ---- */
static void brk_basic(void) {
  long cur = sc(SYS_brk, 0);
  T_ok("query", cur);
  T_bool("nonzero", cur != 0);
  T_bool("stable", sc(SYS_brk, 0) == cur);
  long r = sc(SYS_brk, cur + 4096);
  T_bool("grew", r == cur + 4096);
  if (r == cur + 4096) {
    volatile char *q = (char *)cur;
    q[0] = 7; q[4095] = 9;
    T_bool("readback", q[0] == 7 && q[4095] == 9);
  }
  T_bool("restored", sc(SYS_brk, cur) == cur);
}
static void brk_refused(void) {
  long cur = sc(SYS_brk, 0);
  T_ok("query", cur);
  /* below the start of the heap and far beyond any memory: refused by returning the old break */
  T_bool("low_unchanged", sc(SYS_brk, 4096) == cur);
  T_bool("still", sc(SYS_brk, 0) == cur);
}

/* ---- mmap ---- */
static void mmap_anon(void) {
  long r = map_anon(2 * PG);
  T_map("ret", r);
  if (is_err(r)) return;
  volatile char *p = (char *)r;
  T_bool("aligned", r % 4096 == 0);
  T_bool("zero", p[0] == 0 && p[PG] == 0 && p[2 * PG - 1] == 0);
  p[0] = 1; p[2 * PG - 1] = 2;
  T_bool("readback", p[0] == 1 && p[2 * PG - 1] == 2);
  T_ret("unmap", sc(SYS_munmap, r, 2 * PG));
}
static void mmap_errors(void) {
  T_map("no_type", sc(SYS_mmap, 0, PG, PROT_READ, MAP_ANONYMOUS, -1, 0));
  T_map("len0", sc(SYS_mmap, 0, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  T_map("bad_fd", sc(SYS_mmap, 0, PG, PROT_READ, MAP_PRIVATE, -1, 0));
  T_map("validate_unknown", sc(SYS_mmap, 0, PG, PROT_READ, MAP_SHARED_VALIDATE | MAP_ANONYMOUS | 0x8000000, -1, 0));
  long r = sc(SYS_mmap, 0, PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | 0x8000000, -1, 0);
  T_map("private_unknown_ignored", r);
  if (!is_err(r)) sc(SYS_munmap, r, PG);
  T_map("fixed_unaligned", sc(SYS_mmap, (char *)mem_buf() + 1, PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
}
static void mmap_file_private(void) {
  int mk = sp_mkfile("f", "hello");
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDWR, 0);
  sc(SYS_ftruncate, fd, PG);
  long r = sc(SYS_mmap, 0, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
  T_map("ret", r);
  T_ret("mkfile", mk);
  if (is_err(r)) return;
  volatile char *p = (char *)r;
  T_bool("content", p[0] == 'h' && p[4] == 'o' && p[5] == 0 && p[PG - 1] == 0);
  p[0] = 'J';
  char c = 0;
  T_ret("pread", sc(SYS_pread64, fd, &c, 1, 0));
  T_bool("file_unchanged", c == 'h');
  T_bool("map_changed", p[0] == 'J');
  T_ret("unmap", sc(SYS_munmap, r, PG));
}
static void mmap_file_shared(void) {
  int mk = sp_mkfile("f", "hello");
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDWR, 0);
  sc(SYS_ftruncate, fd, PG);
  long r = sc(SYS_mmap, 0, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  T_map("ret", r);
  T_ret("mkfile", mk);
  if (is_err(r)) return;
  volatile char *p = (char *)r;
  p[1] = 'E';
  T_ret("msync", sc(SYS_msync, r, PG, MS_SYNC));
  char c[2] = {0, 0};
  T_ret("pread", sc(SYS_pread64, fd, c, 2, 0));
  T_bool("file_changed", c[0] == 'h' && c[1] == 'E');
  T_ret("unmap", sc(SYS_munmap, r, PG));
  T_ret("close", sc(SYS_close, fd));
  fd = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY, 0);
  T_ret("reread", sc(SYS_pread64, fd, c, 2, 0));
  T_bool("persisted", c[1] == 'E');
}
static void mmap_shared_sees_write(void) {
  int mk = sp_mkfile("f", "hello");
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDWR, 0);
  sc(SYS_ftruncate, fd, PG);
  long r = sc(SYS_mmap, 0, PG, PROT_READ, MAP_SHARED, fd, 0);
  T_map("ret", r);
  T_ret("mkfile", mk);
  if (is_err(r)) return;
  T_ret("pwrite", sc(SYS_pwrite64, fd, "Y", 1, 2));
  T_bool("map_sees_write", ((volatile char *)r)[2] == 'Y');
  T_ret("unmap", sc(SYS_munmap, r, PG));
}
static void mmap_file_errors(void) {
  int mk = sp_mkfile("f", "hello");
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY, 0);
  T_map("offset_unaligned", sc(SYS_mmap, 0, PG, PROT_READ, MAP_PRIVATE, fd, 1));
  T_ret("mkfile", mk);
  T_map("shared_write_rdonly", sc(SYS_mmap, 0, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
  long r = sc(SYS_mmap, 0, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
  T_map("private_write_rdonly", r);
  if (!is_err(r)) sc(SYS_munmap, r, PG);
}
static void mmap_fixed(void) {
  long r = map_anon(2 * PG);
  T_map("ret", r);
  if (is_err(r)) return;
  volatile char *p = (char *)r;
  p[0] = 1; p[PG] = 2;
  long f = sc(SYS_mmap, r + PG, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  T_map("fixed", f);
  T_bool("at_addr", f == r + PG);
  T_bool("replaced_zero", p[PG] == 0);
  T_bool("neighbour_kept", p[0] == 1);
  T_ret("unmap", sc(SYS_munmap, r, 2 * PG));
}
static void mmap_fixed_noreplace(void) {
  long r = map_anon(2 * PG);
  T_map("ret", r);
  if (is_err(r)) return;
  ((volatile char *)r)[0] = 5;
  T_map("busy", sc(SYS_mmap, r, PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
  T_bool("kept", ((volatile char *)r)[0] == 5);
  T_ret("unmap_second", sc(SYS_munmap, r + PG, PG));
  long f = sc(SYS_mmap, r + PG, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  T_map("free", f);
  T_bool("at_addr", f == r + PG);
  T_ret("unmap", sc(SYS_munmap, r, 2 * PG));
}

/* ---- munmap ---- */
static void munmap_partial(void) {
  long r = map_anon(3 * PG);
  T_map("map", r);
  if (is_err(r)) return;
  volatile char *p = (char *)r;
  p[0] = 1; p[2 * PG] = 3;
  T_ret("ret", sc(SYS_munmap, r + PG, PG));
  unsigned char v[16];
  T_ret("middle_gone", sc(SYS_mincore, r + PG, PG, v));
  T_bool("ends_kept", p[0] == 1 && p[2 * PG] == 3);
  T_ret("again", sc(SYS_munmap, r + PG, PG));
  T_ret("rest", sc(SYS_munmap, r, 3 * PG));
}
static void munmap_errors(void) {
  long r = map_anon(PG);
  T_map("map", r);
  if (is_err(r)) return;
  T_ret("unaligned", sc(SYS_munmap, r + 1, PG));
  T_ret("len0", sc(SYS_munmap, r, 0));
  T_ret("ret", sc(SYS_munmap, r, PG));
}

/* ---- mremap ---- */
static void mremap_grow_inplace(void) {
  long r = map_anon(2 * PG);
  T_map("map", r);
  if (is_err(r)) return;
  ((volatile char *)r)[0] = 4;
  sc(SYS_munmap, r + PG, PG);
  long g = sc(SYS_mremap, r, PG, 2 * PG, 0, 0);
  T_map("ret", g);
  T_bool("same_addr", g == r);
  if (!is_err(g)) {
    volatile char *p = (char *)g;
    T_bool("kept", p[0] == 4);
    T_bool("new_zero", p[PG] == 0);
  }
  sc(SYS_munmap, r, 2 * PG);
}
static void mremap_shrink(void) {
  long r = map_anon(2 * PG);
  T_map("map", r);
  if (is_err(r)) return;
  ((volatile char *)r)[0] = 6;
  long s = sc(SYS_mremap, r, 2 * PG, PG, 0, 0);
  T_map("ret", s);
  T_bool("same_addr", s == r);
  T_bool("kept", ((volatile char *)r)[0] == 6);
  unsigned char v[16];
  T_ret("tail_gone", sc(SYS_mincore, r + PG, PG, v));
  sc(SYS_munmap, r, PG);
}
static void mremap_maymove(void) {
  /* the second page stays mapped, so the first cannot grow in place */
  long r = map_anon(2 * PG);
  T_map("map", r);
  if (is_err(r)) return;
  ((volatile char *)r)[PG - 1] = 8;
  ((volatile char *)r)[PG] = 9;
  T_map("nomove", sc(SYS_mremap, r, PG, 4 * PG, 0, 0));
  long m = sc(SYS_mremap, r, PG, 4 * PG, MREMAP_MAYMOVE, 0);
  T_map("ret", m);
  if (!is_err(m)) {
    volatile char *p = (char *)m;
    T_bool("moved", m != r);
    T_bool("kept", p[PG - 1] == 8);
    T_bool("new_zero", p[4 * PG - 1] == 0);
    T_bool("blocker_kept", ((volatile char *)r)[PG] == 9);
    sc(SYS_munmap, m, 4 * PG);
    sc(SYS_munmap, r + PG, PG);
  } else sc(SYS_munmap, r, 2 * PG);
}
static void mremap_errors(void) {
  long r = map_anon(PG);
  T_map("map", r);
  if (is_err(r)) return;
  T_map("bad_flags", sc(SYS_mremap, r, PG, PG, 0x80, 0));
  T_map("fixed_without_maymove", sc(SYS_mremap, r, PG, PG, MREMAP_FIXED, r));
  T_map("unaligned", sc(SYS_mremap, r + 1, PG, 2 * PG, MREMAP_MAYMOVE, 0));
  T_map("new_len0", sc(SYS_mremap, r, PG, 0, MREMAP_MAYMOVE, 0));
  T_map("unmapped", sc(SYS_mremap, UNMAPPED, PG, 2 * PG, MREMAP_MAYMOVE, 0));
  sc(SYS_munmap, r, PG);
}

/* ---- mprotect (on mem_buf, so it does not need mmap) ---- */
static void mprotect_basic(void) {
  volatile char *p = mem_buf();
  p[0] = 11;
  T_ret("ret", sc(SYS_mprotect, p, PG, PROT_READ));
  T_bool("readable", p[0] == 11);
  T_ret("rw", sc(SYS_mprotect, p, PG, PROT_READ | PROT_WRITE));
  p[0] = 12;
  T_bool("writable", p[0] == 12);
  T_ret("len0", sc(SYS_mprotect, p, 0, PROT_READ));
}
static void mprotect_errors(void) {
  char *p = mem_buf();
  T_ret("bad_prot", sc(SYS_mprotect, p, PG, PROT_READ | 0x100));
  T_ret("both_grows", sc(SYS_mprotect, p, PG, PROT_READ | PROT_GROWSDOWN | PROT_GROWSUP));
  T_ret("unaligned", sc(SYS_mprotect, p + 1, PG, PROT_READ | PROT_WRITE));
  T_ret("unmapped", sc(SYS_mprotect, UNMAPPED, PG, PROT_READ));
  T_ret("restore", sc(SYS_mprotect, p, PG, PROT_READ | PROT_WRITE));
}

/* ---- msync ---- */
static void msync_basic(void) {
  char *p = mem_buf();
  T_ret("async", sc(SYS_msync, p, PG, MS_ASYNC));
  T_ret("sync", sc(SYS_msync, p, PG, MS_SYNC));
  T_ret("invalidate", sc(SYS_msync, p, PG, MS_INVALIDATE));
  T_ret("len0", sc(SYS_msync, p, 0, MS_SYNC));
}
static void msync_errors(void) {
  char *p = mem_buf();
  T_ret("async_and_sync", sc(SYS_msync, p, PG, MS_ASYNC | MS_SYNC));
  T_ret("bad_flags", sc(SYS_msync, p, PG, 8));
  T_ret("unaligned", sc(SYS_msync, p + 1, PG, MS_SYNC));
  T_ret("unmapped", sc(SYS_msync, UNMAPPED, PG, MS_SYNC));
}

/* ---- the mlock family (one 64 KiB page: far below RLIMIT_MEMLOCK) ---- */
static void mlock_basic(void) {
  char *p = mem_buf();
  T_ret("ret", sc(SYS_mlock, p, PG));
  T_ret("unlock", sc(SYS_munlock, p, PG));
  T_ret("unaligned_rounds", sc(SYS_mlock, p + 1, PG - 1));
  T_ret("unlock2", sc(SYS_munlock, p, PG));
  T_ret("len0", sc(SYS_mlock, p, 0));
}
static void mlock_errors(void) {
  T_ret("unmapped", sc(SYS_mlock, UNMAPPED, PG));
}
static void munlock_basic(void) {
  char *p = mem_buf();
  T_ret("ret", sc(SYS_munlock, p, PG));
  T_ret("unmapped", sc(SYS_munlock, UNMAPPED, PG));
}
static void mlock2_basic(void) {
  char *p = mem_buf();
  T_ret("ret", sc(SYS_mlock2, p, PG, 0));
  T_ret("onfault", sc(SYS_mlock2, p, PG, MLOCK_ONFAULT));
  T_ret("unlock", sc(SYS_munlock, p, PG));
  T_ret("bad_flags", sc(SYS_mlock2, p, PG, 2));
  T_ret("unmapped", sc(SYS_mlock2, UNMAPPED, PG, 0));
}
/* MCL_CURRENT is left out: it locks the whole process and depends on its size against
 * the host's RLIMIT_MEMLOCK. */
static void mlockall_future(void) {
  T_ret("ret", sc(SYS_mlockall, MCL_FUTURE));
  T_ret("undo", sc(SYS_munlockall));
}
static void mlockall_errors(void) {
  T_ret("zero", sc(SYS_mlockall, 0));
  T_ret("unknown", sc(SYS_mlockall, MCL_FUTURE | 8));
  T_ret("onfault_alone", sc(SYS_mlockall, MCL_ONFAULT));
}
static void munlockall_basic(void) {
  T_ret("ret", sc(SYS_munlockall));
  T_ret("twice", sc(SYS_munlockall));
}

/* ---- mincore ---- */
static void mincore_basic(void) {
  volatile char *p = mem_buf();
  p[0] = 1;
  unsigned char v[16];
  memset(v, 0xfe, sizeof v);
  T_ret("ret", sc(SYS_mincore, p, PG, v));
  T_bool("resident", (v[0] & 1) == 1);
  T_val("low_bits_only", v[0] & 0xfe);
  T_ret("len0", sc(SYS_mincore, p, 0, v));
}
static void mincore_errors(void) {
  char *p = mem_buf();
  unsigned char v[16];
  T_ret("unaligned", sc(SYS_mincore, p + 1, PG, v));
  T_ret("unmapped", sc(SYS_mincore, UNMAPPED, PG, v));
  T_ret("bad_vec", sc(SYS_mincore, p, PG, SP_BADPTR));
}

/* ---- madvise ---- */
static void madvise_hints(void) {
  char *p = mem_buf();
  T_ret("normal", sc(SYS_madvise, p, PG, MADV_NORMAL));
  T_ret("random", sc(SYS_madvise, p, PG, MADV_RANDOM));
  T_ret("sequential", sc(SYS_madvise, p, PG, MADV_SEQUENTIAL));
  T_ret("willneed", sc(SYS_madvise, p, PG, MADV_WILLNEED));
  T_ret("back", sc(SYS_madvise, p, PG, MADV_NORMAL));
  T_ret("len0", sc(SYS_madvise, p, 0, MADV_NORMAL));
}
static void madvise_dontneed(void) {
  volatile char *p = mem_buf() + PG;
  p[0] = 0x5a; p[PG - 1] = 0x5b; p[PG] = 0x5c;
  T_ret("ret", sc(SYS_madvise, p, PG, MADV_DONTNEED));
  T_bool("zeroed", p[0] == 0 && p[PG - 1] == 0);
  T_bool("next_kept", p[PG] == 0x5c);
  p[0] = 1;
  T_bool("writable", p[0] == 1);
}
static void madvise_errors(void) {
  char *p = mem_buf();
  T_ret("bad_advice", sc(SYS_madvise, p, PG, 9999));
  T_ret("unaligned", sc(SYS_madvise, p + 1, PG, MADV_NORMAL));
  T_ret("unmapped", sc(SYS_madvise, UNMAPPED, PG, MADV_NORMAL));
}

/* ---- membarrier ---- */
static void membarrier_query(void) {
  long m = sc(SYS_membarrier, MEMBARRIER_CMD_QUERY, 0, 0);
  T_ok("ret", m);
  T_bool("global", m >= 0 && (m & MEMBARRIER_CMD_GLOBAL));
}
static void membarrier_global(void) {
  T_ret("ret", sc(SYS_membarrier, MEMBARRIER_CMD_GLOBAL, 0, 0));
}
static void membarrier_errors(void) {
  T_ret("query_flags", sc(SYS_membarrier, MEMBARRIER_CMD_QUERY, 1, 0));
  T_ret("bad_cmd", sc(SYS_membarrier, 1 << 30, 0, 0));
}

const struct tcase cases_memory[] = {
  {"brk", "basic", brk_basic},
  {"brk", "refused", brk_refused},
  {"mmap", "anon", mmap_anon},
  {"mmap", "errors", mmap_errors},
  {"mmap", "file_private", mmap_file_private},
  {"mmap", "file_shared", mmap_file_shared},
  {"mmap", "shared_sees_write", mmap_shared_sees_write},
  {"mmap", "file_errors", mmap_file_errors},
  {"mmap", "fixed", mmap_fixed},
  {"mmap", "fixed_noreplace", mmap_fixed_noreplace},
  {"munmap", "partial", munmap_partial},
  {"munmap", "errors", munmap_errors},
  {"mremap", "grow_inplace", mremap_grow_inplace},
  {"mremap", "shrink", mremap_shrink},
  {"mremap", "maymove", mremap_maymove},
  {"mremap", "errors", mremap_errors},
  {"mprotect", "basic", mprotect_basic},
  {"mprotect", "errors", mprotect_errors},
  {"msync", "basic", msync_basic},
  {"msync", "errors", msync_errors},
  {"mlock", "basic", mlock_basic},
  {"mlock", "errors", mlock_errors},
  {"munlock", "basic", munlock_basic},
  {"mlock2", "basic", mlock2_basic},
  {"mlockall", "future", mlockall_future},
  {"mlockall", "errors", mlockall_errors},
  {"munlockall", "basic", munlockall_basic},
  {"mincore", "basic", mincore_basic},
  {"mincore", "errors", mincore_errors},
  {"madvise", "hints", madvise_hints},
  {"madvise", "dontneed", madvise_dontneed},
  {"madvise", "errors", madvise_errors},
  {"membarrier", "query", membarrier_query},
  {"membarrier", "global", membarrier_global},
  {"membarrier", "errors", membarrier_errors},
  {0, 0, 0},
};

/* ---- benchmarks ---- */
static char *bp;
static int b_setup(void) { bp = mem_buf(); if (!bp) return -1; bp[0] = 1; return 0; }
SP_BATCH static int b_brk(long n) { for (long i = 0; i < n; i++) if (sc(SYS_brk, 0) == 0) return -1; return 0; }
SP_BATCH static int b_mmap(long n) {
  for (long i = 0; i < n; i++) {
    long r = map_anon(PG);
    if (is_err(r) || sc(SYS_munmap, r, PG)) return -1;
  }
  return 0;
}
SP_BATCH static int b_mremap(long n) {
  long r = map_anon(2 * PG);
  if (is_err(r)) return -1;
  for (long i = 0; i < n; i++)
    if (sc(SYS_mremap, r, 2 * PG, PG, 0, 0) != r || sc(SYS_mremap, r, PG, 2 * PG, 0, 0) != r) { sc(SYS_munmap, r, 2 * PG); return -1; }
  sc(SYS_munmap, r, 2 * PG);
  return 0;
}
SP_BATCH static int b_mprotect(long n) { for (long i = 0; i < n; i++) if (sc(SYS_mprotect, bp, PG, PROT_READ | PROT_WRITE)) return -1; return 0; }
SP_BATCH static int b_msync(long n) { for (long i = 0; i < n; i++) if (sc(SYS_msync, bp, PG, MS_ASYNC)) return -1; return 0; }
SP_BATCH static int b_mlock(long n) {
  for (long i = 0; i < n; i++) if (sc(SYS_mlock, bp, PG) || sc(SYS_munlock, bp, PG)) return -1;
  return 0;
}
SP_BATCH static int b_mincore(long n) { unsigned char v[16]; for (long i = 0; i < n; i++) if (sc(SYS_mincore, bp, PG, v)) return -1; return 0; }
SP_BATCH static int b_madvise(long n) { for (long i = 0; i < n; i++) if (sc(SYS_madvise, bp, PG, MADV_NORMAL)) return -1; return 0; }
SP_BATCH static int b_dontneed(long n) { for (long i = 0; i < n; i++) if (sc(SYS_madvise, bp + PG, PG, MADV_DONTNEED)) return -1; return 0; }
SP_BATCH static int b_membarrier(long n) { for (long i = 0; i < n; i++) if (sc(SYS_membarrier, MEMBARRIER_CMD_QUERY, 0, 0) < 0) return -1; return 0; }
SP_BATCH static int b_munlockall(long n) { for (long i = 0; i < n; i++) if (sc(SYS_munlockall)) return -1; return 0; }
const struct tbench bench_memory[] = {
  {"brk", "brk(0)", 0, b_brk, 0},
  {"mmap", "mmap+munmap 64 KiB anon", 0, b_mmap, 0},
  {"mremap", "mremap shrink+grow in place", 0, b_mremap, 0},
  {"mprotect", "mprotect RW 64 KiB", b_setup, b_mprotect, 0},
  {"msync", "msync ASYNC 64 KiB", b_setup, b_msync, 0},
  {"mlock", "mlock+munlock 64 KiB", b_setup, b_mlock, 0},
  {"mincore", "mincore 64 KiB", b_setup, b_mincore, 0},
  {"madvise", "madvise NORMAL 64 KiB", b_setup, b_madvise, 0},
  {"madvise", "madvise DONTNEED 64 KiB", b_setup, b_dontneed, 0},
  {"membarrier", "membarrier QUERY", 0, b_membarrier, 0},
  {"munlockall", "munlockall", 0, b_munlockall, 0},
  {0, 0, 0, 0, 0},
};
const struct tchild children_memory[] = {{0, 0}};
