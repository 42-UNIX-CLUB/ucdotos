// SPDX-License-Identifier: GPL-2.0-or-later
/* timebench: what reading the time costs, per clock and per interface. Each row is a
 * noinline batch called many times; it reports the first (cold) batch and the best one,
 * in ns per call (docs/PERFORMANCE.md, "how to measure"). Batches are timed on
 * CLOCK_MONOTONIC and are much longer than the clock's resolution. */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/time.h>
#include <signal.h>

#define N 100000
#define ROUNDS 80
static volatile long sink;
static double now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e9 + ts.tv_nsec; }

#define BATCH static __attribute__((noinline)) void
BATCH b_getppid(void) { for (int i = 0; i < N; i++) sink += __syscall0(SYS_getppid); }
static int clk;
BATCH b_clock(void) { struct timespec ts; for (int i = 0; i < N; i++) { clock_gettime(clk, &ts); sink += ts.tv_nsec; } }
BATCH b_gtod_libc(void) { struct timeval tv; for (int i = 0; i < N; i++) { gettimeofday(&tv, 0); sink += tv.tv_usec; } }
BATCH b_gtod_sys(void) { struct { long long s; long u; } tv; for (int i = 0; i < N; i++) { __syscall2(SYS_gettimeofday, &tv, 0); sink += tv.u; } }
BATCH b_time(void) { for (int i = 0; i < N; i++) sink += time(0); }
static timer_t tid0;
BATCH b_tsettime(void) { struct itimerspec v = {{0, 0}, {1000, 0}}; for (int i = 0; i < N; i++) { v.it_value.tv_nsec = i % 1000; timer_settime(tid0, 0, &v, 0); } }
BATCH b_tgettime(void) { struct itimerspec v; for (int i = 0; i < N; i++) { timer_gettime(tid0, &v); sink += v.it_value.tv_nsec; } }
BATCH b_getres(void) { struct timespec ts; for (int i = 0; i < N; i++) { clock_getres(CLOCK_MONOTONIC, &ts); sink += ts.tv_nsec; } }

static void row(const char *name, void (*f)(void)) {
  double first = 0, best = 1e18;
  for (int r = 0; r < ROUNDS; r++) {
    double t0 = now_ns();
    f();
    double dt = (now_ns() - t0) / N;
    if (r == 0) first = dt;
    if (dt < best) best = dt;
  }
  printf("  %-34s first %7.1f   best %7.1f ns\n", name, first, best);
}
int main(int argc, char **argv) {
  (void)argc; (void)argv;
  printf("timebench: ns per call (first batch, best of %d batches of %d)\n", ROUNDS, N);
  row("getppid (the cheapest system call)", b_getppid);
  static const struct { int id; const char *name; } clocks[] = {
    {CLOCK_MONOTONIC, "clock_gettime(CLOCK_MONOTONIC)"}, {CLOCK_REALTIME, "clock_gettime(CLOCK_REALTIME)"},
    {CLOCK_MONOTONIC_COARSE, "clock_gettime(CLOCK_MONOTONIC_COARSE)"}, {CLOCK_PROCESS_CPUTIME_ID, "clock_gettime(CLOCK_PROCESS_CPUTIME_ID)"},
  };
  for (unsigned i = 0; i < sizeof clocks / sizeof clocks[0]; i++) { clk = clocks[i].id; row(clocks[i].name, b_clock); }
  row("gettimeofday (libc)", b_gtod_libc);
  row("gettimeofday (system call 169)", b_gtod_sys);
  row("time(NULL)", b_time);
  row("clock_getres(CLOCK_MONOTONIC)", b_getres);
  /* timer_settime re-sorts the kernel's one timer list: cost with 0 and with 255 other
   * armed timers (their deadlines are spread over the next 1,000 s) */
  struct sigevent ev;
  memset(&ev, 0, sizeof ev);
  ev.sigev_notify = SIGEV_SIGNAL; ev.sigev_signo = SIGUSR1;
  signal(SIGUSR1, SIG_IGN);
  timer_create(CLOCK_MONOTONIC, &ev, &tid0);
  row("timer_settime, no other timer armed", b_tsettime);
  row("timer_gettime", b_tgettime);
  for (int i = 0; i < 255; i++) {
    timer_t t;
    struct itimerspec v = {{0, 0}, {1 + i * 4, 0}};
    if (timer_create(CLOCK_MONOTONIC, &ev, &t) == 0) timer_settime(t, 0, &v, 0);
  }
  row("timer_settime, 255 other timers armed", b_tsettime);
  return 0;
}
