// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _FTW_H
#define _FTW_H
#include <sys/stat.h>
/* ftw(3) and nftw(3), POSIX (libc/src/ftw.c) */
#define FTW_F 0   /* a file that is not a directory */
#define FTW_D 1   /* a directory, before its contents */
#define FTW_DNR 2 /* a directory that cannot be read */
#define FTW_NS 3  /* stat failed */
#define FTW_SL 4  /* a symbolic link (FTW_PHYS) */
#define FTW_DP 5  /* a directory, after its contents (FTW_DEPTH) */
#define FTW_SLN 6 /* a symbolic link to nothing */
#define FTW_PHYS 1  /* do not follow symbolic links */
#define FTW_MOUNT 2 /* stay on one file system */
#define FTW_CHDIR 4 /* chdir into each directory before reading it */
#define FTW_DEPTH 8 /* report a directory after its contents */
struct FTW { int base, level; };
int ftw(const char *path, int (*fn)(const char *, const struct stat *, int), int fds);
int nftw(const char *path, int (*fn)(const char *, const struct stat *, int, struct FTW *), int fds, int flags);
#endif
