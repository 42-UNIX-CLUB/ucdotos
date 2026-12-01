// SPDX-License-Identifier: GPL-2.0-or-later
/* Memory calls: madvise, mincore, msync, the mlock family, membarrier.
 *
 * Model (the current design, ARCHITECTURE.md section 6): a process's whole wasm memory,
 * from address 0 to its current size, is one private anonymous mapping. There is no
 * mmap yet, so nothing else can be mapped; a range is "mapped" when it lies inside the
 * memory. Pages are the size programs are told (getpagesize, libc/src/posix.c): 64 KiB.
 * Every check follows Linux's order and error codes (mm/madvise.c, mm/mincore.c,
 * mm/msync.c, mm/mlock.c, kernel/sched/membarrier.c). docs/syscalls/memory.md has the
 * reasons behind each answer. */
#include "kernel.h"

#define MM_PAGE 65536u

/* Kernel memory that is never written: reading it costs the browser nothing (the pages
 * are never touched), and copying from it zeroes a range of the process. */
static u8 zeros[65536];

/* 1 if [addr, addr + len) lies inside the caller's memory */
static int mapped(u32 addr, u64 len) {
  return (u64)addr + len <= ((u64)cur->mem_pages() << 16);
}
/* How much of [addr, addr + len) lies inside the memory, from addr on. The only hole in
 * this model is past the end, so the mapped part is always a prefix. */
static u64 mapped_prefix(u32 addr, u64 len) {
  u64 end = (u64)cur->mem_pages() << 16;
  return addr >= end ? 0 : addr + len <= end ? len : end - addr;
}
/* A length rounded up to whole pages in 32 bits, as Linux does on a 32-bit machine: a
 * length within a page of 4 GiB wraps to 0, and each call reacts to that its own way. */
static u32 page_len(u32 len) { return (len + MM_PAGE - 1) & ~(MM_PAGE - 1); }

static long zero_range(u32 addr, u32 len) {
  while (len) {
    u32 n = len > sizeof zeros ? sizeof zeros : (u32)len;
    if (copy_to_user(addr, zeros, n)) return -EFAULT;
    addr += n; len -= n;
  }
  return 0;
}

static long sys_madvise(u32 addr, u32 len_in, int advice) {
  switch (advice) {
  case MADV_NORMAL: case MADV_RANDOM: case MADV_SEQUENTIAL: case MADV_WILLNEED:
  case MADV_DONTNEED: case MADV_DONTNEED_LOCKED: case MADV_FREE:
  case MADV_DONTFORK: case MADV_DOFORK: case MADV_KEEPONFORK:
  /* Assumed: these succeed as on a kernel with transparent huge pages and KSM (a kernel
   * without them answers EINVAL). They are hints either way: nothing changes. To reverse,
   * move them to the EINVAL group below. */
  case MADV_MERGEABLE: case MADV_UNMERGEABLE: case MADV_HUGEPAGE: case MADV_NOHUGEPAGE: case MADV_COLLAPSE:
  case MADV_DONTDUMP: case MADV_DODUMP: case MADV_COLD: case MADV_PAGEOUT:
  case MADV_POPULATE_READ: case MADV_POPULATE_WRITE:
    break;
  /* Refused the way a kernel without the feature refuses them, so that programs take the
   * fallback they already have for older kernels:
   * REMOVE needs a shared mapping (there are none); WIPEONFORK needs fork to leave the
   * range out of the child's copy (the clone primitive copies all of memory); the guard
   * pages need a fault on access (wasm has none); HWPOISON and SOFT_OFFLINE need
   * CONFIG_MEMORY_FAILURE. */
  default:
    return -EINVAL;
  }
  if (addr & (MM_PAGE - 1)) return -EINVAL;
  u32 len = page_len(len_in);
  if (len_in && !len) return -EINVAL; /* rounded up past 4 GiB */
  if (addr + len < addr) return -EINVAL;
  if (!len) return 0;
  /* Like Linux, the advice applies to the mapped part of the range, and a hole makes the
   * call return ENOMEM afterwards. */
  u64 have = mapped_prefix(addr, len);
  /* Private anonymous memory reads as zero after DONTNEED. Without page tables the only
   * way is to write the zeros: pages of the range that were never touched get committed
   * by this (docs/syscalls/memory.md, section 2 and D2). FREE may keep the old contents
   * until the page is written again, so doing nothing is a correct FREE. The rest are
   * hints. */
  if ((advice == MADV_DONTNEED || advice == MADV_DONTNEED_LOCKED) && have) {
    long r = zero_range(addr, (u32)have);
    if (r) return r;
  }
  return have < len ? -ENOMEM : 0;
}

static long sys_mincore(u32 addr, u32 len_in, u32 uvec) {
  if (addr & (MM_PAGE - 1)) return -EINVAL;
  u64 len = ((u64)len_in + MM_PAGE - 1) & ~(u64)(MM_PAGE - 1); /* Linux counts pages here without wrapping */
  if (!len) return 0;
  /* Like Linux, the vector is filled for the mapped pages in front of a hole, then the
   * call returns ENOMEM. A range that starts in the hole is ENOMEM before the vector is
   * looked at. */
  u64 have = mapped_prefix(addr, len);
  if (!have) return -ENOMEM;
  /* Whether the browser has committed a page cannot be seen from here. Every page of the
   * memory can be read without waiting for anything, which is what "resident" promises. */
  static u8 ones[256];
  if (!ones[0]) for (u32 i = 0; i < sizeof ones; i++) ones[i] = 1;
  for (u64 pages = have / MM_PAGE, done = 0; done < pages; ) {
    u32 n = pages - done > sizeof ones ? sizeof ones : (u32)(pages - done);
    if (copy_to_user(uvec + (u32)done, ones, n)) return -EFAULT;
    done += n;
  }
  return have < len ? -ENOMEM : 0;
}

static long sys_msync(u32 addr, u32 len_in, int flags) {
  if (flags & ~(MS_ASYNC | MS_INVALIDATE | MS_SYNC)) return -EINVAL;
  if (addr & (MM_PAGE - 1)) return -EINVAL;
  if ((flags & MS_ASYNC) && (flags & MS_SYNC)) return -EINVAL;
  u32 len = page_len(len_in);
  if (addr + len < addr) return -ENOMEM;
  if (!len) return 0;
  if (!mapped(addr, len)) return -ENOMEM;
  return 0; /* nothing is backed by a file: there is nothing to write back */
}

/* mlock rounds the start down to a page instead of refusing it (mm/mlock.c). There is no
 * swap, so every page is always locked in memory; RLIMIT_MEMLOCK is not checked (there are
 * no resource limits yet; they belong to the processes area). */
static long lock_range(u32 addr, u32 len) {
  u32 l = page_len(len + (addr & (MM_PAGE - 1))), start = addr & ~(MM_PAGE - 1);
  if (start + l < start) return -EINVAL;
  if (!l) return 0;
  return mapped(start, l) ? 0 : -ENOMEM;
}

static long sys_mlockall(int flags) {
  if (!flags || (flags & ~(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT)) || flags == MCL_ONFAULT) return -EINVAL;
  return 0;
}

/* One thread per process, and processes run one at a time: every running thread has
 * passed a barrier before the call returns. Only the commands that need no registration
 * are offered; QUERY says so. */
static long sys_membarrier(int cmd, unsigned flags, int cpu) {
  if (flags) return -EINVAL;
  if (cmd == MEMBARRIER_CMD_QUERY) return MEMBARRIER_CMD_GLOBAL;
  if (cmd == MEMBARRIER_CMD_GLOBAL) return 0;
  return -EINVAL;
}

long sys_mm_call(long nr, long a, long b, long c, long d) {
  switch (nr) {
  case SYS_madvise: return sys_madvise(a, b, c);
  case SYS_mincore: return sys_mincore(a, b, c);
  case SYS_msync: return sys_msync(a, b, c);
  case SYS_mlock: case SYS_munlock: return lock_range(a, b);
  case SYS_mlock2: return (c & ~MLOCK_ONFAULT) ? -EINVAL : lock_range(a, b);
  case SYS_mlockall: return sys_mlockall(a);
  case SYS_munlockall: return 0;
  case SYS_membarrier: return sys_membarrier(a, b, c);
  }
  return -ENOSYS;
}
