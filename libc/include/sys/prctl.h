// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_PRCTL_H
#define _SYS_PRCTL_H
/* prctl (Linux). The PR_* values UC.OS knows come from abi/abi.h. */
#include <sys/syscall.h>
int prctl(int, ...);
#endif
