// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _FCNTL_H
#define _FCNTL_H
#include <stddef_extra.h>
#include <sys/syscall.h>
#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define FD_CLOEXEC 1
int open(const char *, int, ...);
int openat(int, const char *, int, ...);
int fcntl(int, int, ...);
/* ---- appended (libc/src/fs_posix.c) ---- */
#include <sys/types.h>
int creat(const char *, mode_t);
int fallocate(int, int, off_t, off_t);
int posix_fallocate(int, off_t, off_t);
/* ---- appended (libc/src/fileio.c): moving bytes inside the kernel, advice ---- */
#ifndef _LOFF_T_DEFINED
#define _LOFF_T_DEFINED
typedef long long loff_t;
#endif
struct iovec;
ssize_t splice(int, loff_t *, int, loff_t *, size_t, unsigned);
ssize_t tee(int, int, size_t, unsigned);
ssize_t vmsplice(int, const struct iovec *, size_t, unsigned);
int posix_fadvise(int, off_t, off_t, int);
ssize_t readahead(int, off_t, size_t);
int sync_file_range(int, off_t, off_t, unsigned);
#endif
