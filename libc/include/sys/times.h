// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_TIMES_H
#define _SYS_TIMES_H
#include <time.h> /* clock_t */
/* clock ticks, sysconf(_SC_CLK_TCK) = 100 per second; system time is always 0 (the kernel
 * counts all CPU time as user time) */
struct tms { clock_t tms_utime, tms_stime, tms_cutime, tms_cstime; };
clock_t times(struct tms *);
#endif
