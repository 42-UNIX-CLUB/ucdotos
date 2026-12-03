// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _ULIMIT_H
#define _ULIMIT_H
/* ulimit (POSIX, obsolescent; libc/src/proc.c): RLIMIT_FSIZE in 512-byte blocks */
#define UL_GETFSIZE 1
#define UL_SETFSIZE 2
long ulimit(int, ...);
#endif
