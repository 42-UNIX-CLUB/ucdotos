// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_SENDFILE_H
#define _SYS_SENDFILE_H
#include <stddef_extra.h>
ssize_t sendfile(int out_fd, int in_fd, off_t *offset, size_t count); /* libc/src/fileio.c */
#endif
