// SPDX-License-Identifier: GPL-2.0-or-later
/* Clocks and POSIX timers: thin wrappers over the kernel's calls (kernel/time.c). */
#include <time.h>
#include <errno.h>
#include <string.h>
#include <sys/time.h>
#include <sys/timex.h>

int clock_getres(clockid_t clk, struct timespec *ts) { return __sysret(__syscall2(SYS_clock_getres, clk, ts)); }
int clock_settime(clockid_t clk, const struct timespec *ts) { return __sysret(__syscall2(SYS_clock_settime, clk, ts)); }
/* returns the error number itself, not -1, as POSIX says */
int clock_nanosleep(clockid_t clk, int flags, const struct timespec *req, struct timespec *rem) {
  long r = __syscall4(SYS_clock_nanosleep, clk, flags, req, rem);
  return r < 0 ? (int)-r : 0;
}
/* Linux's encoding of another process's CPU clock (CPUCLOCK_SCHED). The kernel checks that
 * the process exists when the clock is read; clock_getres checks it now, as glibc does. */
int clock_getcpuclockid(pid_t pid, clockid_t *clk) {
  clockid_t c = pid ? CLOCK_CPU_MAKE(pid, 2) : CLOCK_PROCESS_CPUTIME_ID;
  if (pid && __syscall2(SYS_clock_getres, c, 0) < 0) return ESRCH;
  *clk = c;
  return 0;
}
int timespec_get(struct timespec *ts, int base) { return base == TIME_UTC && clock_gettime(CLOCK_REALTIME, ts) == 0 ? base : 0; }
int timespec_getres(struct timespec *ts, int base) { return base == TIME_UTC && clock_getres(CLOCK_REALTIME, ts) == 0 ? base : 0; }

int settimeofday(const struct timeval *tv, const struct timezone *tz) { return __sysret(__syscall2(SYS_settimeofday, tv, tz)); }
int adjtimex(struct timex *tx) { return __sysret(__syscall1(SYS_adjtimex, tx)); }
int ntp_adjtime(struct timex *tx) { return adjtimex(tx); }
int clock_adjtime(clockid_t clk, struct timex *tx) { return __sysret(__syscall2(SYS_clock_adjtime, clk, tx)); }
/* adjtime(3): a query (delta NULL) reports that no adjustment is in progress */
int adjtime(const struct timeval *delta, struct timeval *old) {
  struct timex tx;
  memset(&tx, 0, sizeof tx);
  if (delta) { tx.modes = ADJ_OFFSET_SINGLESHOT; tx.offset = delta->tv_sec * 1000000LL + delta->tv_usec; }
  else tx.modes = ADJ_OFFSET_SS_READ;
  if (adjtimex(&tx) < 0) return -1;
  if (old) { old->tv_sec = tx.offset / 1000000; old->tv_usec = tx.offset % 1000000; }
  return 0;
}

/* SIGEV_THREAD needs a thread to run the function in: there are no threads yet. */
int timer_create(clockid_t clk, struct sigevent *ev, timer_t *id) {
  if (ev && ev->sigev_notify == SIGEV_THREAD) { errno = ENOTSUP; return -1; }
  return __sysret(__syscall3(SYS_timer_create, clk, ev, id));
}
int timer_settime(timer_t id, int flags, const struct itimerspec *v, struct itimerspec *old) {
  return __sysret(__syscall4(SYS_timer_settime, id, flags, v, old));
}
int timer_gettime(timer_t id, struct itimerspec *v) { return __sysret(__syscall2(SYS_timer_gettime, id, v)); }
int timer_getoverrun(timer_t id) { return __sysret(__syscall1(SYS_timer_getoverrun, id)); }
int timer_delete(timer_t id) { return __sysret(__syscall1(SYS_timer_delete, id)); }
