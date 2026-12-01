// SPDX-License-Identifier: GPL-2.0-or-later
/* Memory calls self-test (kernel/mm.c, libc/src/mman.c): madvise, posix_madvise, mincore,
 * msync, the mlock family, membarrier. Prints ok/FAIL per check, like ktest.
 *   mmtest          the checks
 *   mmtest bench    nanoseconds per call of the cheapest memory calls */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)
/* -1 with this errno */
#define ERR(call, e) (errno = 0, (call) == -1 && errno == (e))

#define PG 65536u
static unsigned mem_end(void) { return __builtin_wasm_memory_size(0) << 16; }
/* a page-aligned window of `pages` pages inside a fresh heap block, filled with `fill` */
static unsigned char *window(unsigned pages, int fill, unsigned char **block) {
  unsigned char *b = malloc((pages + 1) * PG);
  if (!b) return 0;
  memset(b, fill, (pages + 1) * PG);
  *block = b;
  return (unsigned char *)(((unsigned long)b + PG - 1) & ~(unsigned long)(PG - 1));
}
static double now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }

static void madvise_checks(void) {
  unsigned char *blk, *w = window(3, 0x5a, &blk);
  int ok;
  CHECK("madvise: a window for the tests", w != 0);
  if (!w) return;
  CHECK("madvise: page size is the 64 KiB wasm page", getpagesize() == (int)PG && sysconf(_SC_PAGESIZE) == (long)PG);
  /* DONTNEED zeroes exactly the advised pages, and only them */
  CHECK("madvise DONTNEED: returns 0", madvise(w + PG, PG, MADV_DONTNEED) == 0);
  ok = 1;
  for (unsigned i = 0; i < PG; i++) if (w[PG + i]) { ok = 0; break; }
  CHECK("madvise DONTNEED: the page reads as zero", ok);
  ok = 1;
  for (unsigned i = 0; i < PG; i++) if (w[i] != 0x5a || w[2 * PG + i] != 0x5a) { ok = 0; break; }
  CHECK("madvise DONTNEED: the pages on either side keep their contents", ok && w[-1] == 0x5a);
  /* a length that is not a whole page is rounded up, as Linux does */
  memset(w, 0x33, 3 * PG);
  CHECK("madvise DONTNEED: a length of 1 covers the whole page", madvise(w, 1, MADV_DONTNEED) == 0 && w[0] == 0 && w[PG - 1] == 0 && w[PG] == 0x33);
  CHECK("madvise DONTNEED_LOCKED: zeroes too", madvise(w + PG, PG, MADV_DONTNEED_LOCKED) == 0 && w[PG] == 0 && w[2 * PG] == 0x33);
  /* FREE and the hints leave the contents alone */
  memset(w, 0x44, 3 * PG);
  ok = madvise(w, 3 * PG, MADV_FREE) == 0;
  int adv[] = {MADV_NORMAL, MADV_RANDOM, MADV_SEQUENTIAL, MADV_WILLNEED, MADV_DONTFORK, MADV_DOFORK, MADV_KEEPONFORK,
               MADV_MERGEABLE, MADV_UNMERGEABLE, MADV_HUGEPAGE, MADV_NOHUGEPAGE, MADV_COLLAPSE, MADV_DONTDUMP, MADV_DODUMP,
               MADV_COLD, MADV_PAGEOUT, MADV_POPULATE_READ, MADV_POPULATE_WRITE};
  for (unsigned i = 0; i < sizeof adv / sizeof *adv; i++) ok &= madvise(w, 3 * PG, adv[i]) == 0;
  CHECK("madvise: FREE and 18 hints succeed", ok);
  CHECK("madvise: FREE and the hints keep the contents", w[0] == 0x44 && w[PG] == 0x44 && w[3 * PG - 1] == 0x44);
  /* errors, in Linux's order: advice, alignment, zero length, mapping */
  CHECK("madvise: unknown advice is EINVAL", ERR(madvise(w, PG, 77), EINVAL));
  CHECK("madvise: unknown advice is EINVAL before an unaligned address", ERR(madvise(w + 1, PG, 77), EINVAL));
  CHECK("madvise: REMOVE (needs a shared mapping) is EINVAL", ERR(madvise(w, PG, MADV_REMOVE), EINVAL));
  CHECK("madvise: WIPEONFORK is EINVAL, as on a kernel without it", ERR(madvise(w, PG, MADV_WIPEONFORK), EINVAL));
  CHECK("madvise: GUARD_INSTALL is EINVAL, as on a kernel without it", ERR(madvise(w, PG, MADV_GUARD_INSTALL), EINVAL));
  CHECK("madvise: HWPOISON is EINVAL", ERR(madvise(w, PG, MADV_HWPOISON), EINVAL));
  CHECK("madvise: an unaligned address is EINVAL", ERR(madvise(w + 4096, PG, MADV_DONTNEED), EINVAL));
  CHECK("madvise: a zero length succeeds and changes nothing", madvise(w, 0, MADV_DONTNEED) == 0 && w[0] == 0x44);
  CHECK("madvise: past the end of memory is ENOMEM", ERR(madvise((void *)(unsigned long)mem_end(), PG, MADV_NORMAL), ENOMEM));
  CHECK("madvise: a range running past the end is ENOMEM", ERR(madvise((void *)(unsigned long)(mem_end() - PG), 2 * PG, MADV_NORMAL), ENOMEM));
  CHECK("madvise: a length that rounds up past 4 GiB is EINVAL", ERR(madvise(w, (size_t)-1, MADV_NORMAL), EINVAL));
  CHECK("madvise: a range that wraps around 4 GiB is EINVAL", ERR(madvise(w, -(size_t)w + PG, MADV_NORMAL), EINVAL));
  /* a range running past the end of memory: the advice applies to the part inside, then
   * ENOMEM, as Linux does at a hole. Two pages grown here belong to this test only (malloc
   * starts a new region when someone else grew memory). */
  unsigned top = __builtin_wasm_memory_grow(0, 2);
  if (top != (unsigned)-1) {
    unsigned char *t = (unsigned char *)(unsigned long)(top << 16);
    if (mem_end() == (top + 2) << 16) {
      memset(t, 0x77, 2 * PG);
      CHECK("madvise DONTNEED past the end: ENOMEM", ERR(madvise(t, 3 * PG, MADV_DONTNEED), ENOMEM));
      CHECK("madvise DONTNEED past the end: the pages inside are zeroed", t[0] == 0 && t[PG] == 0 && t[2 * PG - 1] == 0);
      memset(t, 0x77, 2 * PG);
      CHECK("madvise WILLNEED past the end: ENOMEM, contents kept", ERR(madvise(t, 3 * PG, MADV_WILLNEED), ENOMEM) && t[0] == 0x77);
      unsigned char v3[4] = {9, 9, 9, 9};
      CHECK("mincore past the end: ENOMEM", ERR(mincore(t, 3 * PG, v3), ENOMEM));
      CHECK("mincore past the end: the vector is filled for the pages inside", v3[0] == 1 && v3[1] == 1 && v3[2] == 9);
    } else CHECK("madvise: memory grew in between (rerun)", 0);
  } else CHECK("madvise: two pages to grow for the tests", 0);
  /* posix_madvise: an error number, not errno; DONTNEED keeps the contents (as glibc) */
  CHECK("posix_madvise: DONTNEED returns 0 and keeps the contents", posix_madvise(w, PG, POSIX_MADV_DONTNEED) == 0 && w[0] == 0x44);
  CHECK("posix_madvise: WILLNEED returns 0", posix_madvise(w, PG, POSIX_MADV_WILLNEED) == 0);
  CHECK("posix_madvise: bad advice returns EINVAL", posix_madvise(w, PG, 9) == EINVAL);
  CHECK("posix_madvise: an unaligned address returns EINVAL", posix_madvise(w + 1, PG, POSIX_MADV_NORMAL) == EINVAL);
  free(blk);
}

static void residency_checks(void) {
  unsigned char *blk, *w = window(4, 1, &blk), vec[8];
  if (!w) { CHECK("mincore: a window", 0); return; }
  memset(vec, 9, sizeof vec);
  CHECK("mincore: every page of memory is resident", mincore(w, 4 * PG, vec) == 0 && vec[0] == 1 && vec[3] == 1 && vec[4] == 9);
  memset(vec, 9, sizeof vec);
  CHECK("mincore: a partial page counts as one", mincore(w, PG + 1, vec) == 0 && vec[1] == 1 && vec[2] == 9);
  CHECK("mincore: an unaligned address is EINVAL", ERR(mincore(w + 8, PG, vec), EINVAL));
  CHECK("mincore: past the end of memory is ENOMEM", ERR(mincore((void *)(unsigned long)mem_end(), PG, vec), ENOMEM));
  CHECK("mincore: a vector outside memory is EFAULT", ERR(mincore(w, PG, (unsigned char *)(unsigned long)mem_end()), EFAULT));
  CHECK("mincore: a zero length succeeds", mincore(w, 0, vec) == 0);
  /* a big range: more pages than the kernel's buffer of ones */
  unsigned char *v = malloc(mem_end() / PG + 64); /* this malloc may grow memory: count after it */
  unsigned pages = mem_end() / PG;
  int all = v != 0 && pages < mem_end() / PG + 64;
  if (v) { v[pages] = 7; all = mincore(0, mem_end(), v) == 0; for (unsigned i = 0; all && i < pages; i++) all = v[i] == 1; all = all && v[pages] == 7; }
  CHECK("mincore: all of memory, page by page", all);
  free(v);

  CHECK("msync: MS_SYNC succeeds", msync(w, PG, MS_SYNC) == 0);
  CHECK("msync: MS_ASYNC | MS_INVALIDATE succeeds", msync(w, 2 * PG, MS_ASYNC | MS_INVALIDATE) == 0);
  CHECK("msync: MS_ASYNC with MS_SYNC is EINVAL", ERR(msync(w, PG, MS_ASYNC | MS_SYNC), EINVAL));
  CHECK("msync: an unknown flag is EINVAL", ERR(msync(w, PG, 8), EINVAL));
  CHECK("msync: an unaligned address is EINVAL", ERR(msync(w + 1, PG, MS_SYNC), EINVAL));
  CHECK("msync: past the end of memory is ENOMEM", ERR(msync((void *)(unsigned long)mem_end(), PG, MS_SYNC), ENOMEM));
  CHECK("msync: a zero length succeeds", msync(w, 0, MS_SYNC) == 0);
  CHECK("msync: a length that rounds up to 0 succeeds, as on 32-bit Linux", msync(w, (size_t)-1, MS_SYNC) == 0);
  CHECK("msync: a range that wraps around 4 GiB is ENOMEM", ERR(msync(w, -(size_t)w + PG, MS_SYNC), ENOMEM));

  CHECK("mlock: a range succeeds", mlock(w, 2 * PG) == 0);
  CHECK("mlock: an unaligned start is rounded down, not refused", mlock(w + 100, 10) == 0);
  CHECK("munlock: succeeds", munlock(w, 2 * PG) == 0);
  CHECK("mlock: past the end of memory is ENOMEM", ERR(mlock((void *)(unsigned long)mem_end(), 1), ENOMEM));
  CHECK("mlock: an unaligned start rounded down stays inside memory", mlock((void *)(unsigned long)(mem_end() - 1), 1) == 0);
  CHECK("mlock2: MLOCK_ONFAULT succeeds", mlock2(w, PG, MLOCK_ONFAULT) == 0);
  CHECK("mlock2: an unknown flag is EINVAL", ERR(mlock2(w, PG, 2), EINVAL));
  CHECK("mlockall: MCL_CURRENT | MCL_FUTURE succeeds", mlockall(MCL_CURRENT | MCL_FUTURE) == 0);
  CHECK("mlockall: MCL_CURRENT | MCL_ONFAULT succeeds", mlockall(MCL_CURRENT | MCL_ONFAULT) == 0);
  CHECK("mlockall: no flags is EINVAL", ERR(mlockall(0), EINVAL));
  CHECK("mlockall: MCL_ONFAULT alone is EINVAL", ERR(mlockall(MCL_ONFAULT), EINVAL));
  CHECK("mlockall: an unknown flag is EINVAL", ERR(mlockall(MCL_CURRENT | 8), EINVAL));
  CHECK("munlockall: succeeds", munlockall() == 0);
  CHECK("mlock: a range that wraps around 4 GiB is EINVAL", ERR(mlock(w, -(size_t)w + PG), EINVAL));
  free(blk);
}

static void membarrier_checks(void) {
  CHECK("membarrier QUERY: offers GLOBAL", __syscall3(SYS_membarrier, MEMBARRIER_CMD_QUERY, 0, 0) == MEMBARRIER_CMD_GLOBAL);
  CHECK("membarrier GLOBAL: returns 0", __syscall3(SYS_membarrier, MEMBARRIER_CMD_GLOBAL, 0, 0) == 0);
  CHECK("membarrier: a command not offered is EINVAL", __syscall3(SYS_membarrier, 8, 0, 0) == -EINVAL);
  CHECK("membarrier: flags with QUERY is EINVAL", __syscall3(SYS_membarrier, MEMBARRIER_CMD_QUERY, 1, 0) == -EINVAL);
}

/* the cost of the cheapest call: best of 20 batches, and the first (cold) batch */
static __attribute__((noinline)) double batch_mlock(void *p, int n) {
  double t = now_ns();
  for (int i = 0; i < n; i++) __syscall2(SYS_mlock, p, PG);
  return (now_ns() - t) / n;
}
static __attribute__((noinline)) double batch_dontneed(void *p, int n) {
  double t = now_ns();
  for (int i = 0; i < n; i++) __syscall3(SYS_madvise, p, PG, MADV_DONTNEED);
  return (now_ns() - t) / n;
}
static void bench(void) {
  unsigned char *blk, *w = window(1, 1, &blk);
  double first = batch_mlock(w, 100000), best = first;
  for (int i = 0; i < 20; i++) { double t = batch_mlock(w, 100000); if (t < best) best = t; }
  printf("  mlock 64 KiB:             %8.1f ns best, %8.1f ns first batch\n", best, first);
  first = batch_dontneed(w, 2000); best = first;
  for (int i = 0; i < 20; i++) { double t = batch_dontneed(w, 2000); if (t < best) best = t; }
  printf("  madvise DONTNEED 64 KiB:  %8.1f ns best, %8.1f ns first batch\n", best, first);
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "bench")) { bench(); return 0; }
  madvise_checks();
  residency_checks();
  membarrier_checks();
  printf("mmtest: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
