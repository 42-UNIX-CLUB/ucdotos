// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_TIMEX_H
#define _SYS_TIMEX_H
#include <stddef_extra.h>
#include <time.h>
/* adjtimex(2). The layout is Linux's struct __kernel_timex (every field 64 bits wide), the
 * same one the kernel uses on every architecture with a 64-bit time_t. Reading works;
 * changing the clock is refused with EPERM (docs/syscalls/time.md). */
struct timex {
  unsigned modes; int :32;
  long long offset, freq, maxerror, esterror;
  int status; int :32;
  long long constant, precision, tolerance;
  struct { long long tv_sec, tv_usec; } time;
  long long tick, ppsfreq, jitter;
  int shift; int :32;
  long long stabil, jitcnt, calcnt, errcnt, stbcnt;
  int tai;
  int :32; int :32; int :32; int :32; int :32; int :32; int :32; int :32; int :32; int :32; int :32;
};
#define ADJ_OFFSET 0x0001
#define ADJ_FREQUENCY 0x0002
#define ADJ_MAXERROR 0x0004
#define ADJ_ESTERROR 0x0008
#define ADJ_STATUS 0x0010
#define ADJ_TIMECONST 0x0020
#define ADJ_TAI 0x0080
#define ADJ_SETOFFSET 0x0100
#define ADJ_MICRO 0x1000
#define ADJ_NANO 0x2000
#define ADJ_TICK 0x4000
#define ADJ_OFFSET_SINGLESHOT 0x8001
#define ADJ_OFFSET_SS_READ 0xa001
#define STA_PLL 0x0001
#define STA_UNSYNC 0x0040
#define STA_NANO 0x2000
#define TIME_OK 0
#define TIME_INS 1
#define TIME_DEL 2
#define TIME_OOP 3
#define TIME_WAIT 4
#define TIME_ERROR 5
int adjtimex(struct timex *);
int clock_adjtime(clockid_t, struct timex *);
int ntp_adjtime(struct timex *);
#endif
