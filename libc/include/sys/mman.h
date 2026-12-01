// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_MMAN_H
#define _SYS_MMAN_H
#include <stddef.h>
#include <sys/syscall.h>
/* Memory advice, residency and locking (kernel/mm.c). The MADV_, MS_ and MCL_ values come
 * from abi/abi.h (Linux's). mmap, munmap, mremap and mprotect are not here yet: until they
 * exist, a program that tests for MAP_ANONYMOUS takes its path without mmap instead of
 * failing to link. See docs/syscalls/memory.md. */
#define POSIX_MADV_NORMAL 0
#define POSIX_MADV_RANDOM 1
#define POSIX_MADV_SEQUENTIAL 2
#define POSIX_MADV_WILLNEED 3
#define POSIX_MADV_DONTNEED 4
int madvise(void *addr, size_t len, int advice);
int posix_madvise(void *addr, size_t len, int advice);
int mincore(void *addr, size_t len, unsigned char *vec);
int msync(void *addr, size_t len, int flags);
int mlock(const void *addr, size_t len);
int mlock2(const void *addr, size_t len, unsigned flags);
int munlock(const void *addr, size_t len);
int mlockall(int flags);
int munlockall(void);
#endif
