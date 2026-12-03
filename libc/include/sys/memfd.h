// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_MEMFD_H
#define _SYS_MEMFD_H
#include <sys/syscall.h>
/* memfd_create(2). glibc declares it in <sys/mman.h>; this C library has no sys/mman.h
 * yet, so it is here, and sys/mman.h should include this file once it exists.
 * MFD_* and the F_SEAL_* values come from abi/abi.h. */
int memfd_create(const char *name, unsigned flags);
#endif
