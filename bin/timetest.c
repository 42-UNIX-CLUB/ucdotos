// SPDX-License-Identifier: GPL-2.0-or-later
/* timetest: clocks, sleeps, POSIX timers, adjtimex (kernel/time.c) and the libc's time zones
 * and strptime. Prints ok/FAIL per check and a count; exit status 1 if any check failed.
 * Run: node tools/run.mjs --init=/bin/timetest */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <spawn.h>
#include <sys/time.h>
#include <sys/timex.h>
#include <sys/wait.h>
#include <sys/sysinfo.h>

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)
static double ms_of(clockid_t c) { struct timespec ts; clock_gettime(c, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
static double now_ms(void) { return ms_of(CLOCK_MONOTONIC); }
static long heap_used(void) { struct sysinfo si; return sysinfo(&si) ? -1 : (long)si.bufferram; }
static struct timespec ts_ms(double ms) { struct timespec t = {(time_t)(ms / 1000), (long)((ms - (time_t)(ms / 1000) * 1000.0) * 1e6)}; return t; }
static double tsd(const struct timespec *t) { return t->tv_sec * 1e3 + t->tv_nsec / 1e6; }

static volatile int hits[65], last_code, overrun_seen = -1, ovr_timer = -1;
static void on_sig(int s) { hits[s]++; }
static volatile double handler_slept = -1;
static void on_sleepy(int s) { /* sleeps 10 ms inside the handler */
  hits[s]++;
  struct timespec a, b, d = {0, 10000000};
  clock_gettime(CLOCK_MONOTONIC, &a);
  nanosleep(&d, 0);
  clock_gettime(CLOCK_MONOTONIC, &b);
  handler_slept = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
}
static void on_info(int s, siginfo_t *si, void *u) { (void)u; hits[s]++; last_code = si->si_code; if (ovr_timer >= 0) overrun_seen = timer_getoverrun(ovr_timer); }
static void install(int sig, int flags, int info) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  if (info) { sa.sa_sigaction = on_info; flags |= SA_SIGINFO; } else sa.sa_handler = on_sig;
  sa.sa_flags = flags;
  sigaction(sig, &sa, 0);
}
static int run_child(char *mode) {
  char *av[] = {"timetest", mode, 0};
  pid_t pid;
  int st;
  if (posix_spawn(&pid, "/bin/timetest", 0, 0, av, 0)) return -1;
  if (waitpid(pid, &st, 0) != pid) return -1;
  return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (st & 0x7f);
}

static void clock_checks(void) {
  printf("clocks\n");
  static const int ids[] = {CLOCK_REALTIME, CLOCK_MONOTONIC, CLOCK_PROCESS_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID, CLOCK_MONOTONIC_RAW,
                            CLOCK_REALTIME_COARSE, CLOCK_MONOTONIC_COARSE, CLOCK_BOOTTIME, CLOCK_REALTIME_ALARM, CLOCK_BOOTTIME_ALARM, CLOCK_TAI};
  int ok = 1;
  struct timespec ts;
  for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) ok &= clock_gettime(ids[i], &ts) == 0 && ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000;
  CHECK("clock_gettime: all 11 Linux clock ids answer", ok);
  CHECK("clock_gettime: ids 10 and 12 -> EINVAL", clock_gettime(10, &ts) == -1 && errno == EINVAL && clock_gettime(12, &ts) == -1 && errno == EINVAL);
  CHECK("clock_gettime: a bad pointer -> EFAULT", __syscall2(SYS_clock_gettime, CLOCK_MONOTONIC, 0xfffffff0) == -EFAULT);
  double prev = 0;
  ok = 1;
  for (int i = 0; i < 20000; i++) { double t = now_ms(); if (t < prev) ok = 0; prev = t; }
  CHECK("CLOCK_MONOTONIC never goes back (20,000 reads)", ok);
  CHECK("CLOCK_MONOTONIC_RAW, _COARSE and CLOCK_BOOTTIME follow CLOCK_MONOTONIC",
        ms_of(CLOCK_MONOTONIC_RAW) - now_ms() < 5 && now_ms() - ms_of(CLOCK_MONOTONIC_COARSE) < 5 && ms_of(CLOCK_BOOTTIME) - now_ms() < 5);
  double rt = ms_of(CLOCK_REALTIME);
  CHECK("CLOCK_REALTIME is after 2025 and agrees with time()", rt > 1735689600e3 && (time(0) - (time_t)(rt / 1000)) <= 1);
  CHECK("CLOCK_TAI and CLOCK_REALTIME_COARSE equal CLOCK_REALTIME (TAI offset 0)", ms_of(CLOCK_TAI) - rt < 50 && ms_of(CLOCK_REALTIME_COARSE) - rt < 50);
  struct timespec r;
  CHECK("clock_getres(CLOCK_REALTIME) = 1 ms (Date.now)", clock_getres(CLOCK_REALTIME, &r) == 0 && r.tv_sec == 0 && r.tv_nsec == 1000000);
  CHECK("clock_getres(CLOCK_MONOTONIC) is between 1 ns and 16 ms", clock_getres(CLOCK_MONOTONIC, &r) == 0 && r.tv_sec == 0 && r.tv_nsec >= 1 && r.tv_nsec <= 16000000);
  printf("  info  CLOCK_MONOTONIC resolution: %ld ns\n", r.tv_nsec);
  CHECK("clock_getres with a NULL result -> 0; bad clock -> EINVAL", clock_getres(CLOCK_MONOTONIC, 0) == 0 && clock_getres(42, &r) == -1 && errno == EINVAL);
  CHECK("timespec_get(TIME_UTC) and timespec_getres", timespec_get(&ts, TIME_UTC) == TIME_UTC && timespec_getres(&r, TIME_UTC) == TIME_UTC && timespec_get(&ts, 9) == 0);

  /* CPU clocks */
  /* busy until the CPU clock moved 20 ms; a park at a time slice may stretch the wall time */
  double c0 = ms_of(CLOCK_PROCESS_CPUTIME_ID), w0 = now_ms(), c1;
  while ((c1 = ms_of(CLOCK_PROCESS_CPUTIME_ID)) - c0 < 20 && now_ms() - w0 < 2000) ;
  double w1 = now_ms();
  printf("  info  busy: CPU clock grew %.2f ms in %.2f ms of wall time\n", c1 - c0, w1 - w0);
  CHECK("CLOCK_PROCESS_CPUTIME_ID grows while the process runs, never faster than the wall clock", c1 - c0 >= 20 && c1 - c0 <= w1 - w0 + 0.5);
  w0 = now_ms(); c0 = ms_of(CLOCK_PROCESS_CPUTIME_ID);
  usleep(40000);
  c1 = ms_of(CLOCK_PROCESS_CPUTIME_ID);
  CHECK("... and not while it sleeps (40 ms sleep adds under 10 ms)", c1 - c0 < 10 && now_ms() - w0 >= 39);
  CHECK("CLOCK_THREAD_CPUTIME_ID equals the process clock (one thread)", ms_of(CLOCK_THREAD_CPUTIME_ID) - ms_of(CLOCK_PROCESS_CPUTIME_ID) < 1);
  clock_t k0 = clock(); /* busy until clock() moved 15 ms (a loaded machine stretches the wall time) */
  w0 = now_ms(); while ((double)(clock() - k0) / CLOCKS_PER_SEC * 1e3 < 15 && now_ms() - w0 < 2000) ;
  double kd = (double)(clock() - k0) / CLOCKS_PER_SEC * 1e3, wd = now_ms() - w0;
  CHECK("clock() counts processor time (it grows while busy, never faster than the wall clock)", kd >= 15 && kd <= wd + 0.5);
  clockid_t cc;
  CHECK("clock_getcpuclockid(0) is CLOCK_PROCESS_CPUTIME_ID", clock_getcpuclockid(0, &cc) == 0 && cc == CLOCK_PROCESS_CPUTIME_ID);
  CHECK("clock_getcpuclockid(getpid()) reads like the process clock", clock_getcpuclockid(getpid(), &cc) == 0 && ms_of(cc) - ms_of(CLOCK_PROCESS_CPUTIME_ID) < 1);
  CHECK("clock_getcpuclockid of a pid nobody has -> ESRCH", clock_getcpuclockid(63, &cc) == ESRCH);
  CHECK("a CPU clock id with which = 3 -> EINVAL", clock_gettime(CLOCK_CPU_MAKE(getpid(), 3), &ts) == -1 && errno == EINVAL);
  char *av[] = {"timetest", "child-spin", 0};
  pid_t kid;
  if (posix_spawn(&kid, "/bin/timetest", 0, 0, av, 0) == 0) {
    usleep(60000);
    int okc = clock_getcpuclockid(kid, &cc) == 0 && clock_gettime(cc, &ts) == 0 && tsd(&ts) > 1;
    kill(kid, SIGKILL);
    waitpid(kid, 0, 0);
    CHECK("another process's CPU clock: a spinning child shows CPU time", okc);
  } else CHECK("spawn a spinning child", 0);

  /* gettimeofday and friends */
  struct { long long sec; long usec; } tv;
  int tz[2] = {7, 7};
  CHECK("gettimeofday system call: agrees with CLOCK_REALTIME; zone 0", __syscall2(SYS_gettimeofday, &tv, tz) == 0 && llabs(tv.sec - (long long)(ms_of(CLOCK_REALTIME) / 1000)) <= 1 && tv.usec >= 0 && tv.usec < 1000000 && tz[0] == 0 && tz[1] == 0);
  struct timeval ltv;
  CHECK("gettimeofday (libc)", gettimeofday(&ltv, 0) == 0 && ltv.tv_usec < 1000000);

  /* setting the clock: refused (an owner decision is pending) */
  struct timespec set = {1800000000, 0}, badset = {0, 1000000000};
  CHECK("clock_settime(CLOCK_REALTIME) -> EPERM", clock_settime(CLOCK_REALTIME, &set) == -1 && errno == EPERM);
  CHECK("clock_settime(CLOCK_MONOTONIC) and on a CPU clock -> EINVAL (as Linux 7.2)", clock_settime(CLOCK_MONOTONIC, &set) == -1 && errno == EINVAL &&
        clock_settime(CLOCK_PROCESS_CPUTIME_ID, &set) == -1 && errno == EINVAL);
  CHECK("clock_settime with a bad timespec -> EINVAL", clock_settime(CLOCK_REALTIME, &badset) == -1 && errno == EINVAL);
  CHECK("clock_settime with a bad pointer -> EFAULT", __syscall2(SYS_clock_settime, CLOCK_REALTIME, 0xfffffff0) == -EFAULT);
  struct timeval stv = {1800000000, 0}, btv = {0, 1000000};
  CHECK("settimeofday -> EPERM; a bad tv_usec -> EINVAL", settimeofday(&stv, 0) == -1 && errno == EPERM && settimeofday(&btv, 0) == -1 && errno == EINVAL);
  struct timex tx;
  memset(&tx, 0, sizeof tx);
  CHECK("struct timex is 208 bytes, as Linux's __kernel_timex", sizeof tx == 208 && sizeof(struct k_timex) == 208);
  int ar = adjtimex(&tx);
  CHECK("adjtimex read: TIME_OK, synchronised, time agrees with CLOCK_REALTIME", ar == TIME_OK && !(tx.status & STA_UNSYNC) && llabs(tx.time.tv_sec - (long long)(ms_of(CLOCK_REALTIME) / 1000)) <= 1 && tx.tick == 10000);
  tx.modes = ADJ_FREQUENCY;
  CHECK("adjtimex with ADJ_FREQUENCY -> EPERM", adjtimex(&tx) == -1 && errno == EPERM);
  struct timeval old = {9, 9};
  CHECK("adjtime query: no adjustment in progress", adjtime(0, &old) == 0 && old.tv_sec == 0 && old.tv_usec == 0);
  CHECK("adjtime with a delta -> EPERM", adjtime(&stv, 0) == -1 && errno == EPERM);
  memset(&tx, 0, sizeof tx);
  CHECK("clock_adjtime: CLOCK_REALTIME reads; CLOCK_MONOTONIC -> EOPNOTSUPP; 42 -> EINVAL",
        clock_adjtime(CLOCK_REALTIME, &tx) == TIME_OK && clock_adjtime(CLOCK_MONOTONIC, &tx) == -1 && errno == EOPNOTSUPP && clock_adjtime(42, &tx) == -1 && errno == EINVAL);
}

static void sleep_checks(void) {
  printf("sleeps\n");
  struct timespec d = ts_ms(20), rem;
  double t0 = now_ms();
  int r = clock_nanosleep(CLOCK_MONOTONIC, 0, &d, 0);
  double dt = now_ms() - t0;
  CHECK("clock_nanosleep(CLOCK_MONOTONIC, 20 ms): not early, not much late", r == 0 && dt >= 20 && dt < 250);
  struct timespec abs;
  clock_gettime(CLOCK_MONOTONIC, &abs);
  abs = ts_ms(tsd(&abs) + 25);
  t0 = now_ms();
  r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &abs, 0);
  CHECK("clock_nanosleep TIMER_ABSTIME on CLOCK_MONOTONIC wakes at the deadline", r == 0 && ms_of(CLOCK_MONOTONIC) >= tsd(&abs) - 0.001 && now_ms() - t0 < 250);
  clock_gettime(CLOCK_REALTIME, &abs);
  abs = ts_ms(tsd(&abs) + 30);
  r = clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &abs, 0);
  CHECK("clock_nanosleep TIMER_ABSTIME on CLOCK_REALTIME wakes at the deadline", r == 0 && ms_of(CLOCK_REALTIME) >= tsd(&abs) - 1);
  abs.tv_sec = 0; abs.tv_nsec = 1;
  t0 = now_ms();
  r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &abs, 0);
  dt = now_ms() - t0;
  CHECK("an absolute deadline in the past returns at once", r == 0 && dt < 5);
  struct timespec bad = {0, 1000000000};
  CHECK("clock_nanosleep returns error numbers: EINVAL (bad timespec, bad clock), EOPNOTSUPP (CLOCK_MONOTONIC_RAW, coarse)",
        clock_nanosleep(CLOCK_MONOTONIC, 0, &bad, 0) == EINVAL && clock_nanosleep(42, 0, &d, 0) == EINVAL &&
        clock_nanosleep(CLOCK_MONOTONIC_RAW, 0, &d, 0) == EOPNOTSUPP && clock_nanosleep(CLOCK_MONOTONIC_COARSE, 0, &d, 0) == EOPNOTSUPP);
  CHECK("clock_nanosleep on a thread CPU clock -> EOPNOTSUPP (the raw Linux call; glibc says EINVAL)", clock_nanosleep(CLOCK_THREAD_CPUTIME_ID, 0, &d, 0) == EOPNOTSUPP);
  {
    struct timespec cz = {0, 1};
    CHECK("clock_nanosleep on our own process CPU clock, TIMER_ABSTIME in the past: 0 at once (as Linux)", clock_nanosleep(CLOCK_PROCESS_CPUTIME_ID, TIMER_ABSTIME, &cz, 0) == 0);
    install(SIGALRM, 0, 0);
    struct itimerval ia = {{0, 0}, {0, 40000}};
    setitimer(ITIMER_REAL, &ia, 0);
    struct timespec c10 = ts_ms(10), cr = {-1, 0};
    t0 = now_ms();
    r = clock_nanosleep(CLOCK_PROCESS_CPUTIME_ID, 0, &c10, &cr);
    CHECK("... a relative one waits, using no CPU, until a signal: EINTR with almost all of it left", r == EINTR && now_ms() - t0 >= 39 && tsd(&cr) > 5 && tsd(&cr) <= 10);
    char *av[] = {"timetest", "child-spin", 0};
    pid_t kid;
    clockid_t kc;
    if (posix_spawn(&kid, "/bin/timetest", 0, 0, av, 0) == 0 && clock_getcpuclockid(kid, &kc) == 0) {
      struct timespec k0, k1, c30 = ts_ms(30);
      clock_gettime(kc, &k0);
      r = clock_nanosleep(kc, 0, &c30, 0);
      clock_gettime(kc, &k1);
      kill(kid, SIGKILL); waitpid(kid, 0, 0);
      printf("  info  slept on a spinning child's CPU clock: it used %.1f ms\n", tsd(&k1) - tsd(&k0));
      CHECK("clock_nanosleep on another process's CPU clock returns once it used 30 ms", r == 0 && tsd(&k1) - tsd(&k0) >= 29.9 && tsd(&k1) - tsd(&k0) < 60);
    } else CHECK("spawn a child for a CPU clock sleep", 0);
  }

  /* interrupted sleeps: EINTR and the time left, with or without SA_RESTART */
  for (int restart = 0; restart < 2; restart++) {
    install(SIGALRM, restart ? SA_RESTART : 0, 0);
    hits[SIGALRM] = 0;
    struct itimerval it = {{0, 0}, {0, 40000}};
    setitimer(ITIMER_REAL, &it, 0);
    struct timespec one = {1, 0};
    rem.tv_sec = rem.tv_nsec = -1;
    t0 = now_ms();
    r = nanosleep(&one, &rem);
    int e = errno;
    dt = now_ms() - t0;
    double left = tsd(&rem);
    char name[160];
    snprintf(name, sizeof name, "nanosleep(1 s) cut by SIGALRM at 40 ms%s: EINTR, rem %.0f ms (expect about %.0f)", restart ? " with SA_RESTART" : "", left, 1000 - dt);
    errno = e;
    CHECK(name, r == -1 && e == EINTR && hits[SIGALRM] == 1 && dt < 500 && left > 1000 - dt - 20 && left <= 1000 - dt + 20);
  }
  install(SIGALRM, 0, 0);
  struct itimerval it = {{0, 0}, {0, 50000}};
  setitimer(ITIMER_REAL, &it, 0);
  double ts0 = now_ms();
  unsigned left = sleep(3);
  double slept = (now_ms() - ts0) / 1000; /* about 0.05 s; more on a loaded machine */
  unsigned want = (unsigned)(3 - slept) + ((3 - slept) > (unsigned)(3 - slept));
  if (left != want) printf("  info  sleep(3) cut after %.3f s returned %u, expected %u\n", slept, left, want);
  CHECK("sleep(3) cut at 50 ms returns the seconds left, rounded up (3)", slept < 3 && (left == want || left == want + 1));
  rem.tv_sec = 77;
  setitimer(ITIMER_REAL, &it, 0);
  struct timespec dl;
  clock_gettime(CLOCK_MONOTONIC, &dl);
  dl.tv_sec += 1;
  t0 = now_ms();
  r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &dl, &rem);
  if (r != EINTR || rem.tv_sec != 77) printf("  info  absolute sleep: r=%d rem.tv_sec=%lld after %.1f ms\n", r, (long long)rem.tv_sec, now_ms() - t0);
  CHECK("an interrupted absolute sleep: EINTR, rem untouched", r == EINTR && rem.tv_sec == 77);
  { /* a handler's own sleep does not take over the deadline of the call it interrupted
     * (a 300 ms ppoll here; reported by the IPC session with mq_timedreceive) */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sleepy; sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR2, &sa, 0);
    timer_t st;
    struct sigevent e2;
    memset(&e2, 0, sizeof e2);
    e2.sigev_notify = SIGEV_SIGNAL; e2.sigev_signo = SIGUSR2;
    timer_create(CLOCK_MONOTONIC, &e2, &st);
    struct itimerspec at50 = {{0, 0}, {0, 50000000}};
    timer_settime(st, 0, &at50, 0);
    struct timespec p300 = ts_ms(300);
    handler_slept = -1;
    __syscall3(SYS_ppoll, 0, 0, &p300);
    timer_delete(st);
    printf("  info  nanosleep(10 ms) in a handler that interrupted a 300 ms ppoll slept %.1f ms\n", handler_slept);
    CHECK("a sleep inside a handler keeps its own deadline (10 ms, not the interrupted call's)", handler_slept >= 10 && handler_slept < 60);
  }
  d = ts_ms(15);
  t0 = now_ms();
  CHECK("a sleep after an interrupted one has no stale deadline", nanosleep(&d, 0) == 0 && now_ms() - t0 >= 15 && now_ms() - t0 < 250);
}

static void timer_checks(void) {
  printf("POSIX timers\n");
  timer_t a = -1, b = -1, c = -1;
  CHECK("timer_create(CLOCK_MONOTONIC, NULL) gives id 0, the next gives 1", timer_create(CLOCK_MONOTONIC, 0, &a) == 0 && a == 0 && timer_create(CLOCK_MONOTONIC, 0, &b) == 0 && b == 1);
  CHECK("timer_delete, then the smallest free id comes back", timer_delete(a) == 0 && timer_create(CLOCK_REALTIME, 0, &c) == 0 && c == 0);
  timer_delete(b); timer_delete(c);

  /* errors */
  struct sigevent ev;
  memset(&ev, 0, sizeof ev);
  ev.sigev_notify = SIGEV_SIGNAL; ev.sigev_signo = 0;
  CHECK("timer_create: signal 0 -> EINVAL; notify 99 -> EINVAL", timer_create(CLOCK_MONOTONIC, &ev, &a) == -1 && errno == EINVAL &&
        (ev.sigev_signo = SIGUSR1, ev.sigev_notify = 99, timer_create(CLOCK_MONOTONIC, &ev, &a) == -1 && errno == EINVAL));
  ev.sigev_notify = SIGEV_THREAD_ID; ev.sigev_notify_thread_id = getpid() + 1;
  CHECK("timer_create: SIGEV_THREAD_ID naming another thread -> EINVAL", timer_create(CLOCK_MONOTONIC, &ev, &a) == -1 && errno == EINVAL);
  ev.sigev_notify_thread_id = getpid();
  CHECK("timer_create: SIGEV_THREAD_ID naming ourselves", timer_create(CLOCK_MONOTONIC, &ev, &a) == 0 && timer_delete(a) == 0);
  ev.sigev_notify = SIGEV_THREAD;
  CHECK("timer_create: SIGEV_THREAD -> ENOTSUP (no threads yet)", timer_create(CLOCK_MONOTONIC, &ev, &a) == -1 && errno == ENOTSUP);
  CHECK("timer_create: bad clock -> EINVAL; coarse clock -> EOPNOTSUPP; a CPU clock of a pid nobody has -> EINVAL",
        timer_create(42, 0, &a) == -1 && errno == EINVAL && timer_create(CLOCK_MONOTONIC_COARSE, 0, &a) == -1 && errno == EOPNOTSUPP &&
        timer_create(CLOCK_CPU_MAKE(63, 2), 0, &a) == -1 && errno == EINVAL);
  struct itimerspec v, o;
  CHECK("timer_settime, timer_gettime, timer_getoverrun, timer_delete on an unknown id -> EINVAL",
        timer_settime(5, 0, &v, 0) == -1 && errno == EINVAL && timer_gettime(5, &v) == -1 && errno == EINVAL &&
        timer_getoverrun(5) == -1 && errno == EINVAL && timer_delete(5) == -1 && errno == EINVAL);
  timer_create(CLOCK_MONOTONIC, 0, &a);
  memset(&v, 0, sizeof v); v.it_value.tv_nsec = 1000000000;
  CHECK("timer_settime with a bad timespec -> EINVAL; with no new value -> EINVAL (as Linux)", timer_settime(a, 0, &v, 0) == -1 && errno == EINVAL && timer_settime(a, 0, 0, 0) == -1 && errno == EINVAL);
  CHECK("timer_create with a bad result pointer -> EFAULT", __syscall3(SYS_timer_create, CLOCK_MONOTONIC, 0, 0xfffffff0) == -EFAULT);
  timer_delete(a);

  /* one shot, SA_SIGINFO, si_code SI_TIMER, not early */
  install(SIGUSR1, 0, 1);
  hits[SIGUSR1] = 0; last_code = 0;
  ev.sigev_notify = SIGEV_SIGNAL; ev.sigev_signo = SIGUSR1;
  timer_create(CLOCK_MONOTONIC, &ev, &a);
  memset(&v, 0, sizeof v); v.it_value = ts_ms(30);
  sigset_t none, usr, oldm;
  sigemptyset(&none);
  double t0 = now_ms();
  timer_settime(a, 0, &v, 0);
  sigsuspend(&none);
  double dt = now_ms() - t0;
  CHECK("one-shot timer, 30 ms: SIGUSR1 arrives, not early, si_code SI_TIMER", hits[SIGUSR1] == 1 && dt >= 29.9 && dt < 300 && last_code == SI_TIMER);
  timer_gettime(a, &v);
  CHECK("an expired one-shot timer reads as disarmed", v.it_value.tv_sec == 0 && v.it_value.tv_nsec == 0);

  /* a timer wakes a process parked with no timeout (a read on an empty pipe) */
  int p[2];
  pipe(p);
  install(SIGUSR1, 0, 0);
  hits[SIGUSR1] = 0;
  v.it_value = ts_ms(40);
  timer_settime(a, 0, &v, 0);
  char ch;
  t0 = now_ms();
  long n = read(p[0], &ch, 1);
  CHECK("a timer interrupts a read with no timeout: EINTR at 40 ms", n == -1 && errno == EINTR && hits[SIGUSR1] == 1 && now_ms() - t0 >= 39 && now_ms() - t0 < 300);
  close(p[0]); close(p[1]);

  /* periodic */
  hits[SIGUSR1] = 0;
  v.it_value = ts_ms(10); v.it_interval = ts_ms(10);
  t0 = now_ms();
  timer_settime(a, 0, &v, 0);
  while (now_ms() - t0 < 105) sigsuspend(&none);
  timer_settime(a, 0, &(struct itimerspec){{0, 0}, {0, 0}}, &o);
  printf("  info  periodic 10 ms timer: %d signals in 105 ms\n", hits[SIGUSR1]);
  CHECK("periodic 10 ms timer: 7 to 11 signals in 105 ms; old value had the interval", hits[SIGUSR1] >= 7 && hits[SIGUSR1] <= 11 && tsd(&o.it_interval) == 10);
  timer_gettime(a, &v);
  CHECK("a zero it_value disarms", v.it_value.tv_sec == 0 && v.it_value.tv_nsec == 0 && v.it_interval.tv_sec == 0 && v.it_interval.tv_nsec == 0);

  /* overruns: the signal is blocked while the timer keeps expiring */
  install(SIGUSR1, 0, 1);
  hits[SIGUSR1] = 0;
  sigemptyset(&usr); sigaddset(&usr, SIGUSR1);
  sigprocmask(SIG_BLOCK, &usr, &oldm);
  v.it_value = ts_ms(5); v.it_interval = ts_ms(5);
  double tb = now_ms();
  timer_settime(a, 0, &v, 0);
  usleep(62000);
  ovr_timer = a; overrun_seen = -1;
  double blocked = now_ms() - tb;
  sigprocmask(SIG_SETMASK, &oldm, 0);
  timer_settime(a, 0, &(struct itimerspec){{0, 0}, {0, 0}}, 0);
  ovr_timer = -1;
  int expect = (int)(blocked / 5) - 1; /* expiries while blocked, less the one that was sent */
  printf("  info  5 ms timer blocked for %.1f ms: overrun %d (expect about %d)\n", blocked, overrun_seen, expect);
  CHECK("overrun: one signal for a blocked periodic timer, timer_getoverrun in the handler counts the rest", hits[SIGUSR1] == 1 && overrun_seen >= expect - 2 && overrun_seen <= expect + 2);
  CHECK("timer_getoverrun after re-arming is 0", timer_getoverrun(a) == 0);

  /* already due: the signal is pending when timer_settime returns */
  sigprocmask(SIG_BLOCK, &usr, &oldm);
  struct timespec past = {0, 1}; /* the monotonic clock starts at boot: 1 ns is always past */
  v.it_value = past; v.it_interval.tv_sec = v.it_interval.tv_nsec = 0;
  timer_settime(a, TIMER_ABSTIME, &v, 0);
  sigset_t pend;
  sigpending(&pend);
  CHECK("TIMER_ABSTIME in the past: the signal is pending when timer_settime returns", sigismember(&pend, SIGUSR1));
  hits[SIGUSR1] = 0;
  sigprocmask(SIG_SETMASK, &oldm, 0);
  CHECK("... and runs once unblocked", hits[SIGUSR1] == 1);
  { /* a periodic timer whose absolute start is 100 ms in the past: the 20 expiries count */
    struct timespec nowm;
    clock_gettime(CLOCK_MONOTONIC, &nowm);
    sigprocmask(SIG_BLOCK, &usr, &oldm);
    v.it_value = ts_ms(tsd(&nowm) - 100); v.it_interval = ts_ms(5);
    timer_settime(a, TIMER_ABSTIME, &v, 0);
    ovr_timer = a; overrun_seen = -1; hits[SIGUSR1] = 0;
    install(SIGUSR1, 0, 1);
    sigprocmask(SIG_SETMASK, &oldm, 0);
    ovr_timer = -1;
    timer_settime(a, 0, &(struct itimerspec){{0, 0}, {0, 0}}, 0);
    printf("  info  periodic 5 ms timer started 100 ms in the past: overrun %d\n", overrun_seen);
    CHECK("a periodic absolute start in the past counts the expiries since as overruns (about 20)", hits[SIGUSR1] == 1 && overrun_seen >= 19 && overrun_seen <= 24);
  }
  struct timespec rt;
  timer_delete(a);
  timer_create(CLOCK_REALTIME, &ev, &a);
  clock_gettime(CLOCK_REALTIME, &rt);
  v.it_value = ts_ms(tsd(&rt) + 30);
  hits[SIGUSR1] = 0;
  t0 = now_ms();
  timer_settime(a, TIMER_ABSTIME, &v, 0);
  sigsuspend(&none);
  CHECK("CLOCK_REALTIME timer, TIMER_ABSTIME now + 30 ms", hits[SIGUSR1] == 1 && now_ms() - t0 >= 28 && now_ms() - t0 < 300);
  timer_delete(a);

  /* a 1 us periodic timer whose signal is ignored, or blocked, must not eat the machine.
   * Rates measured on a loaded machine wander, so up to three attempts (as ktest does for
   * preemption); one that keeps half the rate passes. */
  for (int attempt = 1; attempt <= 3; attempt++) {
    struct sigaction ign;
    memset(&ign, 0, sizeof ign);
    long base = 0, with_ign = 0, with_blk = 0;
    double w = now_ms();
    while (now_ms() - w < 100) getppid(); /* warm up: the engine optimises the loop first */
    w = now_ms();
    while (now_ms() - w < 100) { getppid(); base++; }
    ign.sa_handler = SIG_IGN;
    sigaction(SIGUSR2, &ign, 0);
    struct sigevent e2;
    memset(&e2, 0, sizeof e2);
    e2.sigev_notify = SIGEV_SIGNAL; e2.sigev_signo = SIGUSR2;
    timer_t st;
    timer_create(CLOCK_MONOTONIC, &e2, &st);
    struct itimerspec fast = {{0, 1000}, {0, 1000}};
    timer_settime(st, 0, &fast, 0);
    w = now_ms();
    while (now_ms() - w < 100) { getppid(); with_ign++; }
    install(SIGUSR2, 0, 1);
    sigset_t u2, om;
    sigemptyset(&u2); sigaddset(&u2, SIGUSR2);
    sigprocmask(SIG_BLOCK, &u2, &om);
    w = now_ms();
    while (now_ms() - w < 100) { getppid(); with_blk++; }
    hits[SIGUSR2] = 0; ovr_timer = st; overrun_seen = -1;
    sigprocmask(SIG_SETMASK, &om, 0);
    timer_delete(st);
    ovr_timer = -1;
    printf("  info  attempt %d: loops in 100 ms: %ld alone, %ld with an ignored 1 us timer, %ld with a blocked one (overrun %d)\n", attempt, base, with_ign, with_blk, overrun_seen);
    int fast_ok = with_ign > base / 2 && with_blk > base / 2, ovr_ok = hits[SIGUSR2] == 1 && overrun_seen > 50000;
    if ((fast_ok && ovr_ok) || attempt == 3) {
      CHECK("a 1 us periodic timer whose signal is ignored or blocked costs under half of the time (it froze the page before the fix)", fast_ok);
      CHECK("... and the blocked one counts its expiries as overruns (over 50,000 in 100 ms)", ovr_ok);
      break;
    }
  }

  /* SIGEV_NONE: nothing is sent; timer_gettime works it out */
  ev.sigev_notify = SIGEV_NONE;
  timer_create(CLOCK_MONOTONIC, &ev, &a);
  v.it_value = ts_ms(50); v.it_interval.tv_sec = v.it_interval.tv_nsec = 0;
  timer_settime(a, 0, &v, 0);
  timer_gettime(a, &v);
  CHECK("SIGEV_NONE: remaining time is in (0, 50 ms]", tsd(&v.it_value) > 0 && tsd(&v.it_value) <= 50);
  usleep(60000);
  timer_gettime(a, &v);
  CHECK("SIGEV_NONE one shot: disarmed after it expires", tsd(&v.it_value) == 0);
  v.it_value = ts_ms(10); v.it_interval = ts_ms(10);
  timer_settime(a, 0, &v, 0);
  usleep(35000);
  timer_gettime(a, &v);
  CHECK("SIGEV_NONE periodic: remaining time stays in (0, 10 ms]", tsd(&v.it_value) > 0 && tsd(&v.it_value) <= 10);
  timer_delete(a);

  /* the default sigevent: SIGALRM */
  install(SIGALRM, 0, 0);
  hits[SIGALRM] = 0;
  timer_create(CLOCK_MONOTONIC, 0, &a);
  v.it_value = ts_ms(10); v.it_interval.tv_sec = v.it_interval.tv_nsec = 0;
  timer_settime(a, 0, &v, 0);
  sigsuspend(&none);
  CHECK("a timer made with a NULL sigevent sends SIGALRM", hits[SIGALRM] == 1);
  timer_delete(a);

  /* CPU-time timers */
  {
    install(SIGUSR1, 0, 0);
    hits[SIGUSR1] = 0;
    struct sigevent ce;
    memset(&ce, 0, sizeof ce);
    ce.sigev_notify = SIGEV_SIGNAL; ce.sigev_signo = SIGUSR1;
    timer_t ct;
    int ok = timer_create(CLOCK_PROCESS_CPUTIME_ID, &ce, &ct) == 0;
    struct itimerspec cv = {{0, 0}, {0, 30000000}}; /* 30 ms of CPU time */
    /* Never early is exact; how late depends on when the host parks the process, which a
     * loaded machine stretches: up to three attempts, and late by under 70 ms passes. */
    double c0 = 0, w0 = 0;
    for (int attempt = 1; attempt <= 3; attempt++) {
      hits[SIGUSR1] = 0;
      c0 = ms_of(CLOCK_PROCESS_CPUTIME_ID); w0 = now_ms();
      timer_settime(ct, 0, &cv, 0);
      usleep(60000); /* sleeping uses no CPU time: no signal */
      int early = hits[SIGUSR1];
      while (!hits[SIGUSR1] && now_ms() - w0 < 3000) getppid();
      double used = ms_of(CLOCK_PROCESS_CPUTIME_ID) - c0;
      printf("  info  attempt %d: CPU timer of 30 ms fired after %.1f ms of CPU time\n", attempt, used);
      int good = ok && !early && hits[SIGUSR1] == 1 && used >= 29.9 && used < 100;
      if (good || attempt == 3) { CHECK("timer on CLOCK_PROCESS_CPUTIME_ID: not while sleeping; fires after 30 ms of CPU time, not early", good); break; }
    }
    timer_gettime(ct, &cv);
    CHECK("... then reads as disarmed", tsd(&cv.it_value) == 0);
    timer_delete(ct);
    clockid_t kc;
    char *av[] = {"timetest", "child-spin", 0};
    pid_t kid;
    hits[SIGUSR1] = 0;
    if (posix_spawn(&kid, "/bin/timetest", 0, 0, av, 0) == 0 && clock_getcpuclockid(kid, &kc) == 0 && timer_create(kc, &ce, &ct) == 0) {
      struct itimerspec kv = {{0, 0}, {0, 20000000}};
      w0 = now_ms();
      timer_settime(ct, 0, &kv, 0);
      while (!hits[SIGUSR1] && now_ms() - w0 < 3000) usleep(5000);
      CHECK("a timer on another process's CPU clock fires while that process spins and we sleep", hits[SIGUSR1] == 1);
      kill(kid, SIGKILL); waitpid(kid, 0, 0);
      timer_gettime(ct, &kv);
      CHECK("... and reads as disarmed once that process is gone", tsd(&kv.it_value) == 0);
      timer_delete(ct);
    } else CHECK("a timer on another process's CPU clock", 0);
    /* ITIMER_VIRTUAL and ITIMER_PROF */
    install(SIGVTALRM, 0, 0); install(SIGPROF, 0, 0);
    hits[SIGVTALRM] = hits[SIGPROF] = 0;
    struct itimerval iv = {{0, 20000}, {0, 20000}}, ip = {{0, 0}, {0, 25000}}, got;
    CHECK("setitimer ITIMER_VIRTUAL (periodic 20 ms) and ITIMER_PROF (25 ms)", setitimer(ITIMER_VIRTUAL, &iv, 0) == 0 && setitimer(ITIMER_PROF, &ip, 0) == 0);
    CHECK("getitimer ITIMER_VIRTUAL reads the interval and a value in (0, 20 ms]", getitimer(ITIMER_VIRTUAL, &got) == 0 && got.it_interval.tv_usec == 20000 && got.it_value.tv_sec == 0 && got.it_value.tv_usec > 0 && got.it_value.tv_usec <= 20000);
    w0 = now_ms();
    c0 = ms_of(CLOCK_PROCESS_CPUTIME_ID);
    while (ms_of(CLOCK_PROCESS_CPUTIME_ID) - c0 < 105 && now_ms() - w0 < 5000) getppid();
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_VIRTUAL, &off, 0);
    printf("  info  105 ms of CPU time: %d SIGVTALRM, %d SIGPROF\n", hits[SIGVTALRM], hits[SIGPROF]);
    /* 5 expiries in 105 ms; the last can still be on its way when the loop stops (delivery
     * waits for the next turn), never more than 5 */
    CHECK("ITIMER_VIRTUAL: 3 to 5 signals in 105 ms of CPU time, never more than its expiries; ITIMER_PROF one shot: 1", hits[SIGVTALRM] >= 3 && hits[SIGVTALRM] <= 5 && hits[SIGPROF] == 1);
    CHECK("an interval timer survives execve (POSIX); spawn starts without one", run_child("child-itimer-exec") == 0);
  }

  /* limits and memory */
  long h0 = heap_used();
  int made = 0;
  timer_t ids[260];
  while (made < 260 && timer_create(CLOCK_MONOTONIC, 0, &ids[made]) == 0) made++;
  int e = errno;
  CHECK("256 timers per process, then EAGAIN", made == 256 && e == EAGAIN);
  memset(&v, 0, sizeof v); v.it_value = ts_ms(100000);
  for (int i = 0; i < made; i++) timer_settime(ids[i], 0, &v, 0);
  for (int i = 0; i < made; i++) timer_delete(ids[i]);
  CHECK("deleting 256 armed timers gives the kernel heap back", heap_used() == h0);
  run_child("child-timers-exit");
  h0 = heap_used();
  int okx = 1;
  for (int i = 0; i < 5; i++) okx &= run_child("child-timers-exit") == 0;
  CHECK("a process that exits with 20 armed timers leaves no kernel memory behind (5 runs)", okx && heap_used() == h0);
  CHECK("POSIX timers do not survive execve", run_child("child-timers-exec") == 0);
  CHECK("an armed timer of a dead process does not signal the next process with its pid", run_child("child-timers-exit") == 0 && run_child("child-sigusr-wait") == 0);
}


/* ---- time zones and strptime (libc) ---- */
static int fmt_is(const char *tzv, long long t, const char *want) {
  if (tzv) setenv("TZ", tzv, 1); else unsetenv("TZ");
  time_t tt = (time_t)t;
  struct tm tm;
  char out[64];
  localtime_r(&tt, &tm);
  strftime(out, sizeof out, "%Y-%m-%d %H:%M:%S %Z %z %j", &tm);
  if (strcmp(out, want)) { printf("  info  TZ=%s @%lld: got \"%s\", want \"%s\"\n", tzv ? tzv : "(unset)", t, out, want); return 0; }
  return 1;
}
static long long mk(int y, int mo, int d, int h, int mi, int isdst) {
  struct tm tm;
  memset(&tm, 0, sizeof tm);
  tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d; tm.tm_hour = h; tm.tm_min = mi; tm.tm_isdst = isdst;
  return (long long)mktime(&tm);
}
static unsigned char *put32(unsigned char *p, long v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; return p + 4; }
static unsigned char *put64(unsigned char *p, long long v) { p = put32(p, (long)(v >> 32)); return put32(p, (long)v); }
/* a version 2 zone file of our own: OLD +01 before 1e9, TDT +02 (dst) until 1.5e9, then XYZ +03
 * by the footer "XYZ-3" */
static int write_zone(const char *path) {
  unsigned char b[512], *p = b;
  memcpy(p, "TZif2", 5); memset(p + 5, 0, 15); p += 20;
  p = put32(p, 0); p = put32(p, 0); p = put32(p, 0); p = put32(p, 0); p = put32(p, 1); p = put32(p, 4);
  p = put32(p, 0); *p++ = 0; *p++ = 0; memcpy(p, "UTC", 4); p += 4; /* v1 block: one type */
  memcpy(p, "TZif2", 5); memset(p + 5, 0, 15); p += 20;
  p = put32(p, 0); p = put32(p, 0); p = put32(p, 0); p = put32(p, 2); p = put32(p, 3); p = put32(p, 12);
  p = put64(p, 1000000000); p = put64(p, 1500000000);
  *p++ = 1; *p++ = 2;
  p = put32(p, 3600); *p++ = 0; *p++ = 0;
  p = put32(p, 7200); *p++ = 1; *p++ = 4;
  p = put32(p, 10800); *p++ = 0; *p++ = 8;
  memcpy(p, "OLD\0TDT\0XYZ\0", 12); p += 12;
  memcpy(p, "\nXYZ-3\n", 7); p += 7;
  FILE *f = fopen(path, "w");
  if (!f) return 0;
  int ok = fwrite(b, 1, p - b, f) == (size_t)(p - b);
  return fclose(f) == 0 && ok;
}
static void tz_checks(void) {
  printf("time zones\n");
  unsetenv("TZ");
  time_t t = 1782907200; /* 2026-07-01 12:00:00 UTC */
  struct tm a, b;
  localtime_r(&t, &a); gmtime_r(&t, &b);
  CHECK("no TZ and no /etc/localtime: local time is UTC", a.tm_hour == b.tm_hour && a.tm_gmtoff == 0 && !strcmp(a.tm_zone, "UTC") && fmt_is(0, t, "2026-07-01 12:00:00 UTC +0000 182"));
  const char *lis = "WET0WEST,M3.5.0/1,M10.5.0", *ny = "EST5EDT,M3.2.0,M11.1.0", *syd = "AEST-10AEDT,M10.1.0,M4.1.0/3";
  /* expected values from glibc's date(1) on the build machine, 2026-12-01 */
  CHECK("POSIX TZ, Lisbon rule: both changes of 2026, winter and summer",
        fmt_is(lis, 1774745999, "2026-03-29 00:59:59 WET +0000 088") & fmt_is(lis, 1774746000, "2026-03-29 02:00:00 WEST +0100 088") &
        fmt_is(lis, 1792889999, "2026-10-25 01:59:59 WEST +0100 298") & fmt_is(lis, 1792890000, "2026-10-25 01:00:00 WET +0000 298") &
        fmt_is(lis, 1782907200, "2026-07-01 13:00:00 WEST +0100 182") & fmt_is(lis, 1768478400, "2026-01-15 12:00:00 WET +0000 015"));
  CHECK("POSIX TZ, New York rule",
        fmt_is(ny, 1772953199, "2026-03-08 01:59:59 EST -0500 067") & fmt_is(ny, 1772953200, "2026-03-08 03:00:00 EDT -0400 067") &
        fmt_is(ny, 1793512799, "2026-11-01 01:59:59 EDT -0400 305") & fmt_is(ny, 1793512800, "2026-11-01 01:00:00 EST -0500 305"));
  CHECK("POSIX TZ, Sydney rule (summer time across the new year)",
        fmt_is(syd, 1768478400, "2026-01-15 23:00:00 AEDT +1100 015") & fmt_is(syd, 1784116800, "2026-07-15 22:00:00 AEST +1000 196") &
        fmt_is(syd, 1775318399, "2026-04-05 02:59:59 AEDT +1100 095") & fmt_is(syd, 1775318400, "2026-04-05 02:00:00 AEST +1000 095"));
  CHECK("POSIX TZ: a quoted name and a half-hour offset", fmt_is("<+0330>-3:30", t, "2026-07-01 15:30:00 +0330 +0330 182"));
  CHECK("POSIX TZ: dst with no rule takes the US rule (as glibc)", fmt_is("EST5EDT", t, "2026-07-01 08:00:00 EDT -0400 182"));
  CHECK("an invalid TZ is UTC under the name it gives; TZ=\"\" is UTC", fmt_is("Foo", t, "2026-07-01 12:00:00 Foo +0000 182") & fmt_is("", t, "2026-07-01 12:00:00 UTC +0000 182"));
  setenv("TZ", lis, 1); tzset();
  CHECK("tzname, timezone, daylight: Lisbon", !strcmp(tzname[0], "WET") && !strcmp(tzname[1], "WEST") && timezone == 0 && daylight == 1);
  setenv("TZ", ny, 1); tzset();
  CHECK("tzname, timezone, daylight: New York", !strcmp(tzname[0], "EST") && !strcmp(tzname[1], "EDT") && timezone == 18000 && daylight == 1);
  setenv("TZ", lis, 1);
  CHECK("mktime: an ordinary summer time", mk(2026, 7, 1, 13, 0, -1) == 1782907200);
  CHECK("mktime: the hour that happens twice, tm_isdst -1, 1, 0 (values from glibc)",
        mk(2026, 10, 25, 1, 30, -1) == 1792891800 && mk(2026, 10, 25, 1, 30, 1) == 1792888200 && mk(2026, 10, 25, 1, 30, 0) == 1792891800);
  CHECK("mktime: a time inside the gap, tm_isdst -1, 0, 1 (values from glibc)",
        mk(2026, 3, 29, 1, 30, -1) == 1774747800 && mk(2026, 3, 29, 1, 30, 0) == 1774747800 && mk(2026, 3, 29, 1, 30, 1) == 1774744200);
  CHECK("mktime: a tm_isdst that contradicts the zone shifts by the other offset (values from glibc)",
        mk(2026, 1, 15, 12, 0, 1) == 1768474800 && mk(2026, 7, 1, 13, 0, 0) == 1782910800);
  struct tm n;
  memset(&n, 0, sizeof n);
  n.tm_year = 126; n.tm_mon = 5; n.tm_mday = 31; n.tm_hour = 13; n.tm_isdst = -1; /* June 31 is July 1 */
  CHECK("mktime normalises the fields and sets tm_wday, tm_yday, tm_isdst, tm_gmtoff", mktime(&n) == 1782907200 && n.tm_mon == 6 && n.tm_mday == 1 && n.tm_wday == 3 && n.tm_yday == 181 && n.tm_isdst == 1 && n.tm_gmtoff == 3600);
  char cbuf[32];
  CHECK("ctime and ctime_r use local time", !strcmp(ctime(&t), "Wed Jul  1 13:00:00 2026\n") && !strcmp(ctime_r(&t, cbuf), "Wed Jul  1 13:00:00 2026\n"));
  char sbuf[32];
  localtime_r(&t, &a);
  strftime(sbuf, sizeof sbuf, "%s", &a);
  CHECK("strftime %s gives the time back under a zone", atoll(sbuf) == (long long)t);

  /* zone files */
  CHECK("write our own version 2 zone file", write_zone("/tmp/tz-test"));
  CHECK("a zone file: before the first change, between, and after the last (footer)",
        fmt_is("/tmp/tz-test", 999999999, "2001-09-09 02:46:39 OLD +0100 252") & fmt_is("/tmp/tz-test", 1000000000, "2001-09-09 03:46:40 TDT +0200 252") &
        fmt_is("/tmp/tz-test", 1499999999, "2017-07-14 04:39:59 TDT +0200 195") & fmt_is("/tmp/tz-test", 1500000000, "2017-07-14 05:40:00 XYZ +0300 195") &
        fmt_is(":/tmp/tz-test", 1782907200, "2026-07-01 15:00:00 XYZ +0300 182"));
  setenv("TZ", "/tmp/tz-test", 1);
  CHECK("mktime with a zone file, in a period of the table", mk(2010, 1, 1, 2, 0, -1) == 1262304000);
  FILE *g = fopen("/tmp/not-a-zone", "w");
  if (g) { fputs("hello\n", g); fclose(g); }
  CHECK("a file that is not a zone file is UTC", fmt_is("/tmp/not-a-zone", t, "2026-07-01 12:00:00 UTC +0000 182"));
  int have_etc = write_zone("/etc/localtime");
  setenv("TZ", "UTC0", 1); tzset(); /* a different TZ first, so the unset one is read again */
  CHECK("TZ unset reads /etc/localtime", have_etc && fmt_is(0, t, "2026-07-01 15:00:00 XYZ +0300 182"));
  unlink("/etc/localtime");
  unlink("/tmp/tz-test"); unlink("/tmp/not-a-zone");
  setenv("TZ", "UTC0", 1); tzset();
  unsetenv("TZ"); tzset();

  printf("strptime\n");
  struct tm p;
  memset(&p, 0, sizeof p);
  char *e = strptime("2026-12-01 13:45:07 rest", "%Y-%m-%d %H:%M:%S", &p);
  CHECK("strptime ISO date and time; tm_wday and tm_yday filled; returns the rest",
        e && !strcmp(e, " rest") && p.tm_year == 126 && p.tm_mon == 11 && p.tm_mday == 1 && p.tm_hour == 13 && p.tm_min == 45 && p.tm_sec == 7 && p.tm_wday == 2 && p.tm_yday == 334);
  memset(&p, 0, sizeof p);
  e = strptime("Tue, 01 Dec 2026 13:45:07 +0130", "%a, %d %b %Y %H:%M:%S %z", &p);
  CHECK("strptime RFC 5322 date with %z", e && !*e && p.tm_wday == 2 && p.tm_mon == 11 && p.tm_gmtoff == 5400);
  memset(&p, 0, sizeof p);
  CHECK("strptime %D and %y (69 is 1969, 68 is 2068)", strptime("12/01/26", "%D", &p) && p.tm_year == 126 &&
        strptime("69", "%y", &p) && p.tm_year == 69 && strptime("68", "%y", &p) && p.tm_year == 168);
  memset(&p, 0, sizeof p);
  CHECK("strptime %r (11:05:00 PM is 23:05) and %I %p with 12 AM", strptime("11:05:00 PM", "%r", &p) && p.tm_hour == 23 &&
        strptime("12 AM", "%I %p", &p) && p.tm_hour == 0 && strptime("12 pm", "%I %p", &p) && p.tm_hour == 12);
  memset(&p, 0, sizeof p);
  CHECK("strptime full month and day names, any case; %j", strptime("monday DECEMBER 7", "%A %B %e", &p) && p.tm_wday == 1 && p.tm_mon == 11 && p.tm_mday == 7 &&
        strptime("335", "%j", &p) && p.tm_yday == 334);
  memset(&p, 0, sizeof p);
  CHECK("strptime %s", strptime("1782907200", "%s", &p) && p.tm_year == 126 && p.tm_mon == 6 && p.tm_mday == 1 && p.tm_hour == 12);
  CHECK("strptime refuses: a mismatch, an hour of 24, a month of 13", !strptime("2026x12", "%Y-%m", &p) && !strptime("24", "%H", &p) && !strptime("13", "%m", &p));
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "child-spin")) { for (;;) getppid(); }
  if (argc > 1 && !strcmp(argv[1], "child-timers-exit")) {
    struct sigevent ev;
    memset(&ev, 0, sizeof ev);
    ev.sigev_notify = SIGEV_SIGNAL; ev.sigev_signo = SIGUSR1;
    struct itimerspec v = {{0, 50000000}, {0, 50000000}};
    for (int i = 0; i < 20; i++) { timer_t t; if (timer_create(CLOCK_MONOTONIC, &ev, &t)) return 2; timer_settime(t, 0, &v, 0); }
    return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "child-sigusr-wait")) { /* SIGUSR1 kills us by default: a stray timer would */
    usleep(150000);
    return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "child-timers-exec")) {
    struct sigevent ev;
    memset(&ev, 0, sizeof ev);
    ev.sigev_notify = SIGEV_NONE;
    timer_t t;
    if (timer_create(CLOCK_MONOTONIC, &ev, &t) || t != 0) return 2;
    char *av[] = {"timetest", "child-timers-after-exec", 0};
    execve("/bin/timetest", av, 0);
    return 3;
  }
  if (argc > 1 && !strcmp(argv[1], "child-itimer-exec")) {
    struct itimerval g, v = {{0, 0}, {100, 0}};
    if (getitimer(ITIMER_PROF, &g) || g.it_value.tv_sec || g.it_value.tv_usec) return 5; /* spawned: none */
    if (setitimer(ITIMER_PROF, &v, 0)) return 6;
    char *av[] = {"timetest", "child-itimer-after-exec", 0};
    execve("/bin/timetest", av, 0);
    return 7;
  }
  if (argc > 1 && !strcmp(argv[1], "child-itimer-after-exec")) { struct itimerval g; return getitimer(ITIMER_PROF, &g) == 0 && g.it_value.tv_sec >= 99 ? 0 : 8; }
  if (argc > 1 && !strcmp(argv[1], "child-timers-after-exec")) { struct itimerspec v; return timer_gettime(0, &v) == -1 && errno == EINVAL ? 0 : 4; }
  int only_kernel = argc > 1 && !strcmp(argv[1], "kernel");
  clock_checks();
  sleep_checks();
  timer_checks();
  if (!only_kernel) tz_checks();
  printf("timetest: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
