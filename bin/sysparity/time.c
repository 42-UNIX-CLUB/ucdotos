// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: time (clocks, sleeps, setting the clock, POSIX timers, interval timers).
 * Durations are recorded only as relations ("at least what was asked", "well under it plus
 * 500 ms"): the machine is loaded and the two clocks differ in resolution. */
#include "sp.h"
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
#ifndef CLOCK_PROCESS_CPUTIME_ID
#define CLOCK_PROCESS_CPUTIME_ID 2
#endif
#ifndef CLOCK_THREAD_CPUTIME_ID
#define CLOCK_THREAD_CPUTIME_ID 3
#endif
#ifndef CLOCK_MONOTONIC_RAW
#define CLOCK_MONOTONIC_RAW 4
#endif
#ifndef CLOCK_REALTIME_COARSE
#define CLOCK_REALTIME_COARSE 5
#endif
#ifndef CLOCK_MONOTONIC_COARSE
#define CLOCK_MONOTONIC_COARSE 6
#endif
#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME 7
#endif
#ifndef CLOCK_REALTIME_ALARM
#define CLOCK_REALTIME_ALARM 8
#endif
#ifndef CLOCK_BOOTTIME_ALARM
#define CLOCK_BOOTTIME_ALARM 9
#endif
#ifndef CLOCK_TAI
#define CLOCK_TAI 11
#endif
#ifndef TIMER_ABSTIME
#define TIMER_ABSTIME 1
#endif
#ifndef SIGEV_SIGNAL
#define SIGEV_SIGNAL 0
#define SIGEV_NONE 1
#endif
#ifndef ITIMER_REAL
#define ITIMER_REAL 0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF 2
#endif
#ifndef SIGVTALRM
#define SIGVTALRM 26
#endif
#ifndef SIGPROF
#define SIGPROF 27
#endif
#define ADJ_OFFSET_ 0x0001
#define ADJ_FREQUENCY_ 0x0002

#define MS 1000000LL
#define SEC 1000000000LL

/* struct itimerspec with the libc's struct timespec (the kernel's layout on both systems) */
struct sp_its { struct timespec interval, value; };

static const int all_clocks[] = {
  CLOCK_REALTIME, CLOCK_MONOTONIC, CLOCK_PROCESS_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID,
  CLOCK_MONOTONIC_RAW, CLOCK_REALTIME_COARSE, CLOCK_MONOTONIC_COARSE, CLOCK_BOOTTIME,
  CLOCK_REALTIME_ALARM, CLOCK_BOOTTIME_ALARM, CLOCK_TAI,
};
#define NCLOCKS (int)(sizeof all_clocks / sizeof all_clocks[0])

static void ts_set(struct timespec *t, long long ns) {
  memset(t, 0, sizeof *t);
  t->tv_sec = (time_t)(ns / SEC);
  t->tv_nsec = (long)(ns % SEC);
}
static long long ts_ns(const struct timespec *t) { return (long long)t->tv_sec * SEC + t->tv_nsec; }
static long long now(int clk) {
  struct timespec t;
  memset(&t, 0, sizeof t);
  if (sc(SYS_clock_gettime, clk, &t) < 0) return -1;
  return ts_ns(&t);
}
static void its_set(struct sp_its *v, long long value, long long interval) {
  ts_set(&v->value, value);
  ts_set(&v->interval, interval);
}
static void tv_set(struct timeval *t, long long us) {
  memset(t, 0, sizeof *t);
  t->tv_sec = (time_t)(us / 1000000);
  t->tv_usec = (suseconds_t)(us % 1000000);
}
static long long tv_us(const struct timeval *t) { return (long long)t->tv_sec * 1000000 + t->tv_usec; }
static void itv_set(struct itimerval *v, long long value_us, long long interval_us) {
  tv_set(&v->it_value, value_us);
  tv_set(&v->it_interval, interval_us);
}

/* struct sigevent: sigev_value (a pointer-sized union), then sigev_signo and sigev_notify;
 * 64 bytes in all on both systems */
static void sev_set(unsigned char *ev, int notify, int signo) {
  memset(ev, 0, 64);
  memcpy(ev + (SP_LP64 ? 8 : 4), &signo, 4);
  memcpy(ev + (SP_LP64 ? 12 : 8), &notify, 4);
}

/* signal counting */
static volatile int hits;
static volatile int last_sig;
static void on_sig(int s) { hits++; last_sig = s; }
static void catch_sig(int s) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_sig;
  sigemptyset(&sa.sa_mask);
  sigaction(s, &sa, 0);
  hits = 0;
}
/* sleep in 1 ms steps until hits >= want or max_ms passed */
static void wait_hits(int want, int max_ms) {
  long long end = now(CLOCK_MONOTONIC) + max_ms * MS;
  struct timespec t;
  while (hits < want && now(CLOCK_MONOTONIC) < end) { ts_set(&t, MS); sc(SYS_nanosleep, &t, 0); }
}
static void sleep_ms(int ms) {
  long long end = now(CLOCK_MONOTONIC) + ms * MS;
  struct timespec t;
  long long left;
  while ((left = end - now(CLOCK_MONOTONIC)) > 0) { ts_set(&t, left); sc(SYS_nanosleep, &t, 0); }
}

/* child helper: sleep ARG ms, then send SIGUSR1 to the parent */
static int child_sig(const char *arg) {
  struct timespec t;
  ts_set(&t, atol(arg) * MS);
  sc(SYS_nanosleep, &t, 0);
  sc(SYS_kill, sc(SYS_getppid), SIGUSR1);
  return 0;
}

/* ---- clock_gettime ---- */
static void cg_all_ids(void) {
  char k[32];
  for (int i = 0; i < NCLOCKS; i++) {
    struct timespec t;
    memset(&t, 0, sizeof t);
    t.tv_nsec = -1;
    long r = sc(SYS_clock_gettime, all_clocks[i], &t);
    snprintf(k, sizeof k, "id%d", all_clocks[i]);
    T_ret(k, r);
    snprintf(k, sizeof k, "id%d_valid", all_clocks[i]);
    T_bool(k, r == 0 && t.tv_sec >= 0 && t.tv_nsec >= 0 && t.tv_nsec < SEC);
  }
}
static void cg_monotonic(void) {
  long long prev = now(CLOCK_MONOTONIC), back = 0;
  T_bool("ret", prev >= 0);
  for (int i = 0; i < 2000; i++) {
    long long n = now(CLOCK_MONOTONIC);
    if (n < prev) back++;
    prev = n;
  }
  T_val("went_back", back);
  long long m = now(CLOCK_MONOTONIC), b = now(CLOCK_BOOTTIME);
  T_bool("boottime_ge_monotonic", b >= m);
  long long r1 = now(CLOCK_MONOTONIC_RAW), r2 = now(CLOCK_MONOTONIC_RAW);
  T_bool("raw_forward", r2 >= r1);
}
static void cg_realtime(void) {
  long long r = now(CLOCK_REALTIME);
  T_bool("ret", r >= 0);
  T_bool("after_2025", r / SEC > 1735689600LL);
  long long tai = now(CLOCK_TAI);
  T_bool("tai_ge_realtime", tai >= r);
  T_bool("tai_close", tai - r < 60 * SEC);
  long long c = now(CLOCK_REALTIME_COARSE);
  T_bool("coarse_close", c - r < SEC && r - c < SEC);
}
static void cg_cputime(void) {
  long long c0 = now(CLOCK_PROCESS_CPUTIME_ID), t0 = now(CLOCK_THREAD_CPUTIME_ID);
  T_bool("ret", c0 >= 0);
  long long end = now(CLOCK_MONOTONIC) + 30 * MS;
  while (now(CLOCK_MONOTONIC) < end) sp_sink += sc(SYS_getpid);
  long long c1 = now(CLOCK_PROCESS_CPUTIME_ID), t1 = now(CLOCK_THREAD_CPUTIME_ID);
  T_bool("process_grew", c1 > c0);
  T_bool("thread_grew", t1 > t0);
}
static void cg_errors(void) {
  struct timespec t;
  T_ret("bad_id", sc(SYS_clock_gettime, 99, &t));
  T_ret("id_10", sc(SYS_clock_gettime, 10, &t));
  T_ret("minus_one", sc(SYS_clock_gettime, -1, &t));
  T_ret("bad_pointer", sc(SYS_clock_gettime, CLOCK_MONOTONIC, SP_BADPTR));
}

/* ---- clock_getres ---- */
static void gr_all_ids(void) {
  char k[32];
  for (int i = 0; i < NCLOCKS; i++) {
    struct timespec t;
    memset(&t, 0, sizeof t);
    long r = sc(SYS_clock_getres, all_clocks[i], &t);
    snprintf(k, sizeof k, "id%d", all_clocks[i]);
    T_ret(k, r);
    snprintf(k, sizeof k, "id%d_sane", all_clocks[i]);
    T_bool(k, r == 0 && ts_ns(&t) > 0 && ts_ns(&t) <= 10 * MS);
  }
}
static void gr_errors(void) {
  struct timespec t;
  T_ret("null_ok", sc(SYS_clock_getres, CLOCK_MONOTONIC, 0));
  T_ret("bad_id", sc(SYS_clock_getres, 99, &t));
  T_ret("bad_id_null", sc(SYS_clock_getres, 99, 0));
  T_ret("bad_pointer", sc(SYS_clock_getres, CLOCK_MONOTONIC, SP_BADPTR));
}

/* ---- clock_nanosleep ---- */
static void cn_relative(void) {
  struct timespec t;
  ts_set(&t, 5 * MS);
  long long a = now(CLOCK_MONOTONIC);
  T_ret("ret", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, &t, 0));
  long long d = now(CLOCK_MONOTONIC) - a;
  T_bool("at_least", d >= 5 * MS);
  T_bool("not_much_more", d < 505 * MS);
  a = now(CLOCK_MONOTONIC);
  T_ret("realtime", sc(SYS_clock_nanosleep, CLOCK_REALTIME, 0, &t, 0));
  d = now(CLOCK_MONOTONIC) - a;
  T_bool("realtime_at_least", d >= 5 * MS);
  T_bool("realtime_not_much_more", d < 505 * MS);
  ts_set(&t, 0);
  T_ret("zero", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, &t, 0));
}
static void cn_abstime(void) {
  struct timespec t;
  ts_set(&t, 0);
  long long a = now(CLOCK_MONOTONIC);
  T_ret("past_mono", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, TIMER_ABSTIME, &t, 0));
  T_ret("past_real", sc(SYS_clock_nanosleep, CLOCK_REALTIME, TIMER_ABSTIME, &t, 0));
  T_bool("past_at_once", now(CLOCK_MONOTONIC) - a < 100 * MS);
  a = now(CLOCK_MONOTONIC);
  ts_set(&t, a + 5 * MS);
  T_ret("future_mono", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, TIMER_ABSTIME, &t, 0));
  long long b = now(CLOCK_MONOTONIC);
  T_bool("reached", b >= a + 5 * MS);
  T_bool("not_much_more", b - a < 505 * MS);
  long long r = now(CLOCK_REALTIME);
  ts_set(&t, r + 5 * MS);
  T_ret("future_real", sc(SYS_clock_nanosleep, CLOCK_REALTIME, TIMER_ABSTIME, &t, 0));
  T_bool("real_reached", now(CLOCK_REALTIME) >= r + 5 * MS);
  ts_set(&t, 0);
  T_ret("past_boottime", sc(SYS_clock_nanosleep, CLOCK_BOOTTIME, TIMER_ABSTIME, &t, 0));
  T_ret("past_tai", sc(SYS_clock_nanosleep, CLOCK_TAI, TIMER_ABSTIME, &t, 0));
}
static void cn_errors(void) {
  struct timespec t;
  ts_set(&t, MS);
  T_ret("bad_clock", sc(SYS_clock_nanosleep, 99, 0, &t, 0));
  T_ret("raw", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC_RAW, 0, &t, 0));
  T_ret("mono_coarse", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC_COARSE, 0, &t, 0));
  T_ret("real_coarse", sc(SYS_clock_nanosleep, CLOCK_REALTIME_COARSE, 0, &t, 0));
  T_ret("thread_cpu", sc(SYS_clock_nanosleep, CLOCK_THREAD_CPUTIME_ID, 0, &t, 0));
  ts_set(&t, 0);
  T_ret("process_cpu_abs_past", sc(SYS_clock_nanosleep, CLOCK_PROCESS_CPUTIME_ID, TIMER_ABSTIME, &t, 0));
  memset(&t, 0, sizeof t);
  t.tv_nsec = -1;
  T_ret("nsec_negative", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, &t, 0));
  t.tv_nsec = 1000000000L;
  T_ret("nsec_1e9", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, &t, 0));
  t.tv_nsec = 0;
  t.tv_sec = -1;
  T_ret("sec_negative", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, &t, 0));
  T_ret("bad_pointer", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, SP_BADPTR, 0));
}
static void cn_eintr(void) {
  catch_sig(SIGUSR1);
  long pid = sp_child("time_sig", "50");
  T_ok("spawn", pid);
  struct timespec t, rem;
  ts_set(&t, 3 * SEC);
  ts_set(&rem, 0);
  T_ret("ret", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, &t, &rem));
  T_val("handled", hits);
  T_bool("rem_positive", ts_ns(&rem) > 0);
  T_bool("rem_below_request", ts_ns(&rem) < 3 * SEC);
  T_bool("rem_nsec_valid", rem.tv_nsec >= 0 && rem.tv_nsec < SEC);
  sp_reap(pid, 0);
}
static void cn_eintr_abs(void) {
  catch_sig(SIGUSR1);
  long pid = sp_child("time_sig", "50");
  T_ok("spawn", pid);
  struct timespec t, rem;
  ts_set(&t, now(CLOCK_MONOTONIC) + 3 * SEC);
  ts_set(&rem, 77);
  T_ret("ret", sc(SYS_clock_nanosleep, CLOCK_MONOTONIC, TIMER_ABSTIME, &t, &rem));
  T_val("handled", hits);
  T_bool("rem_untouched", ts_ns(&rem) == 77);
  sp_reap(pid, 0);
}

/* ---- nanosleep ---- */
static void ns_basic(void) {
  struct timespec t;
  ts_set(&t, 5 * MS);
  long long a = now(CLOCK_MONOTONIC);
  T_ret("ret", sc(SYS_nanosleep, &t, 0));
  long long d = now(CLOCK_MONOTONIC) - a;
  T_bool("at_least", d >= 5 * MS);
  T_bool("not_much_more", d < 505 * MS);
  ts_set(&t, 0);
  T_ret("zero", sc(SYS_nanosleep, &t, 0));
}
static void ns_errors(void) {
  struct timespec t;
  memset(&t, 0, sizeof t);
  t.tv_nsec = 1000000000L;
  T_ret("nsec_1e9", sc(SYS_nanosleep, &t, 0));
  t.tv_nsec = -1;
  T_ret("nsec_negative", sc(SYS_nanosleep, &t, 0));
  t.tv_nsec = 0;
  t.tv_sec = -1;
  T_ret("sec_negative", sc(SYS_nanosleep, &t, 0));
  T_ret("bad_pointer", sc(SYS_nanosleep, SP_BADPTR, 0));
}
static void ns_eintr(void) {
  catch_sig(SIGUSR1);
  long pid = sp_child("time_sig", "50");
  T_ok("spawn", pid);
  struct timespec t, rem;
  ts_set(&t, 3 * SEC);
  ts_set(&rem, 0);
  T_ret("ret", sc(SYS_nanosleep, &t, &rem));
  T_val("handled", hits);
  T_bool("rem_positive", ts_ns(&rem) > 0);
  T_bool("rem_below_request", ts_ns(&rem) < 3 * SEC);
  sp_reap(pid, 0);
}
static void ns_eintr_restart(void) {
  /* a handler with SA_RESTART still ends nanosleep with EINTR on Linux */
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_sig;
  sa.sa_flags = SA_RESTART;
  sigaction(SIGUSR1, &sa, 0);
  hits = 0;
  long pid = sp_child("time_sig", "50");
  T_ok("spawn", pid);
  struct timespec t;
  ts_set(&t, 3 * SEC);
  T_ret("ret", sc(SYS_nanosleep, &t, 0));
  T_val("handled", hits);
  sp_reap(pid, 0);
}

/* ---- clock_settime, settimeofday ---- */
static void cs_unprivileged(void) {
  struct timespec t;
  ts_set(&t, now(CLOCK_REALTIME));
  T_ret("realtime", sc(SYS_clock_settime, CLOCK_REALTIME, &t));
  T_ret("monotonic", sc(SYS_clock_settime, CLOCK_MONOTONIC, &t));
  T_ret("boottime", sc(SYS_clock_settime, CLOCK_BOOTTIME, &t));
  T_ret("tai", sc(SYS_clock_settime, CLOCK_TAI, &t));
  T_ret("process_cpu", sc(SYS_clock_settime, CLOCK_PROCESS_CPUTIME_ID, &t));
  T_ret("bad_id", sc(SYS_clock_settime, 99, &t));
  t.tv_nsec = 1000000000L;
  T_ret("realtime_bad_nsec", sc(SYS_clock_settime, CLOCK_REALTIME, &t));
  T_ret("bad_pointer", sc(SYS_clock_settime, CLOCK_REALTIME, SP_BADPTR));
}
static void st_unprivileged(void) {
  struct timeval tv;
  tv_set(&tv, now(CLOCK_REALTIME) / 1000);
  T_ret("set", sc(SYS_settimeofday, &tv, 0));
  int tz[2] = {0, 0};
  T_ret("tz_only", sc(SYS_settimeofday, 0, tz));
  T_ret("both_null", sc(SYS_settimeofday, 0, 0));
  tv.tv_usec = 1000000;
  T_ret("bad_usec", sc(SYS_settimeofday, &tv, 0));
  tv.tv_usec = -1;
  T_ret("negative_usec", sc(SYS_settimeofday, &tv, 0));
  T_ret("bad_pointer", sc(SYS_settimeofday, SP_BADPTR, 0));
}

/* ---- gettimeofday ---- */
static void gt_basic(void) {
  struct timeval tv;
  memset(&tv, 0, sizeof tv);
  tv.tv_usec = -1;
  long long r = now(CLOCK_REALTIME) / 1000;
  T_ret("ret", sc(SYS_gettimeofday, &tv, 0));
  T_bool("usec_valid", tv.tv_usec >= 0 && tv.tv_usec < 1000000);
  long long d = tv_us(&tv) - r;
  T_bool("near_realtime", d > -1000000 && d < 1000000);
  int tz[2] = {-1, -1};
  T_ret("with_tz", sc(SYS_gettimeofday, &tv, tz));
  T_ret("null_tv", sc(SYS_gettimeofday, 0, 0));
  T_ret("bad_pointer", sc(SYS_gettimeofday, SP_BADPTR, 0));
}

/* ---- adjtimex, clock_adjtime: struct timex is 208 bytes on both; a zeroed 256 is enough ---- */
static void tx_modes(long long *tx, unsigned modes) { memcpy(tx, &modes, sizeof modes); } /* modes is the first field */
static void ax_read(void) {
  long long tx[32];
  memset(tx, 0, sizeof tx);
  long r = sc(SYS_adjtimex, tx);
  T_ok("ret", r);
  T_bool("state_known", r >= 0 && r <= 5);
}
static void ax_set(void) {
  long long tx[32];
  memset(tx, 0, sizeof tx);
  tx_modes(tx, ADJ_OFFSET_);
  T_ret("offset", sc(SYS_adjtimex, tx));
  memset(tx, 0, sizeof tx);
  tx_modes(tx, ADJ_FREQUENCY_);
  T_ret("frequency", sc(SYS_adjtimex, tx));
  T_ret("bad_pointer", sc(SYS_adjtimex, SP_BADPTR));
}
static void ca_basic(void) {
  long long tx[32];
  memset(tx, 0, sizeof tx);
  long r = sc(SYS_clock_adjtime, CLOCK_REALTIME, tx);
  T_ok("read", r);
  T_bool("state_known", r >= 0 && r <= 5);
  memset(tx, 0, sizeof tx);
  T_ret("monotonic", sc(SYS_clock_adjtime, CLOCK_MONOTONIC, tx));
  T_ret("bad_id", sc(SYS_clock_adjtime, 99, tx));
  memset(tx, 0, sizeof tx);
  tx_modes(tx, ADJ_FREQUENCY_);
  T_ret("set", sc(SYS_clock_adjtime, CLOCK_REALTIME, tx));
}

/* ---- timer_create ---- */
static void tc_none(void) {
  unsigned char ev[64];
  int id = -1;
  sev_set(ev, SIGEV_NONE, 0);
  long r = sc(SYS_timer_create, CLOCK_MONOTONIC, ev, &id);
  T_ret("ret", r);
  T_bool("id_set", id >= 0);
  int id2 = -1;
  T_ret("second", sc(SYS_timer_create, CLOCK_REALTIME, ev, &id2));
  T_bool("distinct", id2 != id);
  T_ret("delete", sc(SYS_timer_delete, id));
  T_ret("delete2", sc(SYS_timer_delete, id2));
}
static void tc_signal(void) {
  unsigned char ev[64];
  int id = -1;
  sev_set(ev, SIGEV_SIGNAL, SIGUSR1);
  T_ret("ret", sc(SYS_timer_create, CLOCK_MONOTONIC, ev, &id));
  T_ret("delete", sc(SYS_timer_delete, id));
  id = -1;
  T_ret("null_sevp", sc(SYS_timer_create, CLOCK_REALTIME, 0, &id));
  T_ret("delete_null", sc(SYS_timer_delete, id));
  id = -1;
  sev_set(ev, SIGEV_NONE, 0);
  T_ret("process_cpu", sc(SYS_timer_create, CLOCK_PROCESS_CPUTIME_ID, ev, &id));
  if (id >= 0) sc(SYS_timer_delete, id);
  id = -1;
  T_ret("boottime", sc(SYS_timer_create, CLOCK_BOOTTIME, ev, &id));
  if (id >= 0) sc(SYS_timer_delete, id);
}
static void tc_errors(void) {
  unsigned char ev[64];
  int id = -1;
  sev_set(ev, SIGEV_NONE, 0);
  T_ret("bad_clock", sc(SYS_timer_create, 99, ev, &id));
  long r = sc(SYS_timer_create, CLOCK_MONOTONIC_RAW, ev, &id);
  T_ret("raw", r);
  if (r == 0) sc(SYS_timer_delete, id);
  sev_set(ev, 99, SIGUSR1);
  T_ret("bad_notify", sc(SYS_timer_create, CLOCK_MONOTONIC, ev, &id));
  sev_set(ev, SIGEV_SIGNAL, 0);
  T_ret("signo_0", sc(SYS_timer_create, CLOCK_MONOTONIC, ev, &id));
  sev_set(ev, SIGEV_SIGNAL, 65);
  T_ret("signo_65", sc(SYS_timer_create, CLOCK_MONOTONIC, ev, &id));
  T_ret("bad_sevp", sc(SYS_timer_create, CLOCK_MONOTONIC, SP_BADPTR, &id));
}

/* ---- timer_settime ---- */
static int mk_timer(int notify, int signo) {
  unsigned char ev[64];
  int id = -1;
  sev_set(ev, notify, signo);
  if (sc(SYS_timer_create, CLOCK_MONOTONIC, ev, &id) < 0) return -1;
  return id;
}
static void ts_relative(void) {
  int id = mk_timer(SIGEV_NONE, 0);
  struct sp_its v, g;
  its_set(&v, SEC, 0);
  T_ret("ret", sc(SYS_timer_settime, id, 0, &v, 0));
  memset(&g, 0, sizeof g);
  T_ret("get", sc(SYS_timer_gettime, id, &g));
  T_bool("left_le_set", ts_ns(&g.value) <= SEC);
  T_bool("left_gt_half", ts_ns(&g.value) > SEC / 2);
  T_bool("no_interval", ts_ns(&g.interval) == 0);
  sc(SYS_timer_delete, id);
}
static void ts_abstime(void) {
  int id = mk_timer(SIGEV_NONE, 0);
  struct sp_its v, g;
  its_set(&v, now(CLOCK_MONOTONIC) + SEC, 0);
  T_ret("ret", sc(SYS_timer_settime, id, TIMER_ABSTIME, &v, 0));
  memset(&g, 0, sizeof g);
  sc(SYS_timer_gettime, id, &g);
  T_bool("left_le_set", ts_ns(&g.value) <= SEC);
  T_bool("left_gt_half", ts_ns(&g.value) > SEC / 2);
  its_set(&v, 1, 0); /* 1 ns after the clock's zero: long past */
  T_ret("past", sc(SYS_timer_settime, id, TIMER_ABSTIME, &v, 0));
  memset(&g, 0xff, sizeof g);
  sc(SYS_timer_gettime, id, &g);
  T_bool("past_expired", ts_ns(&g.value) == 0);
  sc(SYS_timer_delete, id);
}
static void ts_old_value(void) {
  /* a signal timer: Linux keeps reporting the old expiry of a disarmed SIGEV_NONE timer */
  catch_sig(SIGUSR1);
  int id = mk_timer(SIGEV_SIGNAL, SIGUSR1);
  struct sp_its v, old;
  its_set(&v, 2 * SEC, 0);
  sc(SYS_timer_settime, id, 0, &v, 0);
  its_set(&v, SEC, 0);
  memset(&old, 0, sizeof old);
  T_ret("ret", sc(SYS_timer_settime, id, 0, &v, &old));
  T_bool("old_le_2s", ts_ns(&old.value) <= 2 * SEC);
  T_bool("old_gt_1s", ts_ns(&old.value) > SEC);
  memset(&v, 0, sizeof v);
  memset(&old, 0, sizeof old);
  T_ret("disarm", sc(SYS_timer_settime, id, 0, &v, &old));
  T_bool("old_le_1s", ts_ns(&old.value) <= SEC && ts_ns(&old.value) > 0);
  struct sp_its g;
  memset(&g, 0xff, sizeof g);
  sc(SYS_timer_gettime, id, &g);
  T_bool("disarmed", ts_ns(&g.value) == 0 && ts_ns(&g.interval) == 0);
  sc(SYS_timer_delete, id);
}
static void ts_interval(void) {
  catch_sig(SIGUSR1);
  int id = mk_timer(SIGEV_SIGNAL, SIGUSR1);
  struct sp_its v, g;
  its_set(&v, 5 * MS, 5 * MS);
  T_ret("ret", sc(SYS_timer_settime, id, 0, &v, 0));
  wait_hits(3, 1000);
  T_bool("fired_3", hits >= 3);
  T_val("signal", last_sig);
  memset(&g, 0, sizeof g);
  sc(SYS_timer_gettime, id, &g);
  T_bool("interval_kept", ts_ns(&g.interval) == 5 * MS);
  T_bool("value_le_interval", ts_ns(&g.value) <= 5 * MS);
  sc(SYS_timer_delete, id);
}
static void ts_oneshot(void) {
  catch_sig(SIGUSR1);
  int id = mk_timer(SIGEV_SIGNAL, SIGUSR1);
  struct sp_its v;
  its_set(&v, 5 * MS, 0);
  long long a = now(CLOCK_MONOTONIC);
  T_ret("ret", sc(SYS_timer_settime, id, 0, &v, 0));
  wait_hits(1, 1000);
  T_bool("not_early", now(CLOCK_MONOTONIC) - a >= 5 * MS);
  sleep_ms(30);
  T_val("fired", hits);
  sc(SYS_timer_delete, id);
}
static void ts_errors(void) {
  int id = mk_timer(SIGEV_NONE, 0);
  struct sp_its v;
  its_set(&v, SEC, 0);
  T_ret("bad_id", sc(SYS_timer_settime, 12345, 0, &v, 0));
  v.value.tv_nsec = 1000000000L;
  T_ret("nsec_1e9", sc(SYS_timer_settime, id, 0, &v, 0));
  its_set(&v, SEC, 0);
  v.interval.tv_nsec = 1000000000L;
  T_ret("interval_nsec_1e9", sc(SYS_timer_settime, id, 0, &v, 0));
  its_set(&v, 0, 0);
  v.value.tv_sec = -1;
  T_ret("negative", sc(SYS_timer_settime, id, 0, &v, 0));
  T_ret("bad_pointer", sc(SYS_timer_settime, id, 0, SP_BADPTR, 0));
  T_ret("null_value", sc(SYS_timer_settime, id, 0, 0, 0));
  sc(SYS_timer_delete, id);
}

/* ---- timer_gettime ---- */
static void tg_remaining(void) {
  int id = mk_timer(SIGEV_NONE, 0);
  struct sp_its v, g;
  its_set(&v, 500 * MS, 0);
  sc(SYS_timer_settime, id, 0, &v, 0);
  sleep_ms(10);
  memset(&g, 0xff, sizeof g);
  T_ret("ret", sc(SYS_timer_gettime, id, &g));
  T_bool("below_set", ts_ns(&g.value) < 500 * MS);
  T_bool("positive", ts_ns(&g.value) > 0);
  T_bool("nsec_valid", g.value.tv_nsec >= 0 && g.value.tv_nsec < SEC);
  T_bool("no_interval", ts_ns(&g.interval) == 0);
  sc(SYS_timer_delete, id);
}
static void tg_unarmed(void) {
  int id = mk_timer(SIGEV_NONE, 0);
  struct sp_its g;
  memset(&g, 0xff, sizeof g);
  T_ret("ret", sc(SYS_timer_gettime, id, &g));
  T_bool("zero", ts_ns(&g.value) == 0 && ts_ns(&g.interval) == 0);
  T_ret("bad_pointer", sc(SYS_timer_gettime, id, SP_BADPTR));
  T_ret("bad_id", sc(SYS_timer_gettime, 12345, &g));
  sc(SYS_timer_delete, id);
}

/* ---- timer_getoverrun ---- */
static volatile int ovr_id = -1;
static volatile long ovr_seen = -100;
static void on_ovr(int s) { (void)s; hits++; if (ovr_seen == -100) ovr_seen = sc(SYS_timer_getoverrun, ovr_id); }
static void to_blocked(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_ovr;
  sigaction(SIGUSR1, &sa, 0);
  hits = 0;
  ovr_seen = -100;
  sigset_t m, old;
  sigemptyset(&m);
  sigaddset(&m, SIGUSR1);
  sigprocmask(SIG_BLOCK, &m, &old);
  int id = mk_timer(SIGEV_SIGNAL, SIGUSR1);
  ovr_id = id;
  T_ret("before", sc(SYS_timer_getoverrun, id));
  struct sp_its v;
  its_set(&v, MS, MS);
  sc(SYS_timer_settime, id, 0, &v, 0);
  sleep_ms(30);
  sigprocmask(SIG_SETMASK, &old, 0); /* the handler reads the overrun of the signal it got */
  wait_hits(1, 500);
  T_bool("handled", hits >= 1);
  T_bool("overrun_ge_10", ovr_seen >= 10);
  memset(&v, 0, sizeof v);
  sc(SYS_timer_settime, id, 0, &v, 0);
  sc(SYS_timer_delete, id);
}
static void to_errors(void) {
  int id = mk_timer(SIGEV_NONE, 0);
  T_ret("fresh", sc(SYS_timer_getoverrun, id));
  T_ret("bad_id", sc(SYS_timer_getoverrun, 12345));
  sc(SYS_timer_delete, id);
  T_ret("deleted", sc(SYS_timer_getoverrun, id));
}

/* ---- timer_delete ---- */
static void td_basic(void) {
  int id = mk_timer(SIGEV_NONE, 0);
  T_ret("ret", sc(SYS_timer_delete, id));
  T_ret("again", sc(SYS_timer_delete, id));
  struct sp_its v;
  its_set(&v, SEC, 0);
  T_ret("settime_after", sc(SYS_timer_settime, id, 0, &v, 0));
  T_ret("gettime_after", sc(SYS_timer_gettime, id, &v));
  T_ret("bad_id", sc(SYS_timer_delete, 12345));
  T_ret("negative_id", sc(SYS_timer_delete, -1));
}
static void td_armed(void) {
  catch_sig(SIGUSR1);
  int id = mk_timer(SIGEV_SIGNAL, SIGUSR1);
  struct sp_its v;
  its_set(&v, 10 * MS, 10 * MS);
  sc(SYS_timer_settime, id, 0, &v, 0);
  T_ret("ret", sc(SYS_timer_delete, id));
  sleep_ms(40);
  T_val("fired_after_delete", hits);
}

/* ---- setitimer, getitimer ---- */
static void si_real(void) {
  catch_sig(SIGALRM);
  struct itimerval v, g;
  itv_set(&v, 10000, 0);
  long long a = now(CLOCK_MONOTONIC);
  T_ret("ret", sc(SYS_setitimer, ITIMER_REAL, &v, 0));
  wait_hits(1, 1000);
  T_bool("not_early", now(CLOCK_MONOTONIC) - a >= 10 * MS);
  sleep_ms(30);
  T_val("fired", hits);
  memset(&g, 0xff, sizeof g);
  T_ret("get", sc(SYS_getitimer, ITIMER_REAL, &g));
  T_bool("expired", tv_us(&g.it_value) == 0 && tv_us(&g.it_interval) == 0);
}
static void si_periodic(void) {
  catch_sig(SIGALRM);
  struct itimerval v, g;
  itv_set(&v, 5000, 5000);
  T_ret("ret", sc(SYS_setitimer, ITIMER_REAL, &v, 0));
  wait_hits(3, 1000);
  T_bool("fired_3", hits >= 3);
  memset(&g, 0, sizeof g);
  sc(SYS_getitimer, ITIMER_REAL, &g);
  T_bool("interval_kept", tv_us(&g.it_interval) == 5000);
  itv_set(&v, 0, 0);
  T_ret("disarm", sc(SYS_setitimer, ITIMER_REAL, &v, 0));
}
static void si_old_value(void) {
  struct itimerval v, old;
  itv_set(&v, 2000000, 0);
  sc(SYS_setitimer, ITIMER_REAL, &v, 0);
  itv_set(&v, 1000000, 0);
  memset(&old, 0, sizeof old);
  T_ret("ret", sc(SYS_setitimer, ITIMER_REAL, &v, &old));
  T_bool("old_le_2s", tv_us(&old.it_value) <= 2000000);
  T_bool("old_gt_1s", tv_us(&old.it_value) > 1000000);
  itv_set(&v, 0, 0);
  memset(&old, 0, sizeof old);
  T_ret("disarm", sc(SYS_setitimer, ITIMER_REAL, &v, &old));
  T_bool("old_le_1s", tv_us(&old.it_value) <= 1000000 && tv_us(&old.it_value) > 0);
}
static void si_cpu(void) {
  struct itimerval v, g, z;
  itv_set(&z, 0, 0);
  itv_set(&v, 1000000, 0);
  T_ret("virtual", sc(SYS_setitimer, ITIMER_VIRTUAL, &v, 0));
  T_ret("prof", sc(SYS_setitimer, ITIMER_PROF, &v, 0));
  memset(&g, 0, sizeof g);
  T_ret("get_virtual", sc(SYS_getitimer, ITIMER_VIRTUAL, &g));
  /* Linux rounds a CPU timer up to its tick: allow 20 ms over */
  T_bool("virtual_left", tv_us(&g.it_value) > 0 && tv_us(&g.it_value) <= 1020000);
  memset(&g, 0, sizeof g);
  T_ret("get_prof", sc(SYS_getitimer, ITIMER_PROF, &g));
  T_bool("prof_left", tv_us(&g.it_value) > 0 && tv_us(&g.it_value) <= 1020000);
  sc(SYS_setitimer, ITIMER_VIRTUAL, &z, 0);
  sc(SYS_setitimer, ITIMER_PROF, &z, 0);
  memset(&g, 0xff, sizeof g);
  sc(SYS_getitimer, ITIMER_VIRTUAL, &g);
  T_bool("virtual_disarmed", tv_us(&g.it_value) == 0);
}
static void si_prof_fires(void) {
  catch_sig(SIGPROF);
  struct itimerval v, z;
  itv_set(&z, 0, 0);
  itv_set(&v, 10000, 0);
  T_ret("ret", sc(SYS_setitimer, ITIMER_PROF, &v, 0));
  long long end = now(CLOCK_MONOTONIC) + 2 * SEC;
  while (hits == 0 && now(CLOCK_MONOTONIC) < end) sp_sink += sc(SYS_getpid);
  T_val("fired", hits);
  T_val("signal", last_sig);
  sc(SYS_setitimer, ITIMER_PROF, &z, 0);
}
static void si_errors(void) {
  struct itimerval v;
  itv_set(&v, 1000000, 0);
  T_ret("bad_which", sc(SYS_setitimer, 5, &v, 0));
  v.it_value.tv_usec = 1000000;
  T_ret("usec_1e6", sc(SYS_setitimer, ITIMER_REAL, &v, 0));
  itv_set(&v, 0, 0);
  v.it_value.tv_usec = -1;
  T_ret("usec_negative", sc(SYS_setitimer, ITIMER_REAL, &v, 0));
  T_ret("bad_pointer", sc(SYS_setitimer, ITIMER_REAL, SP_BADPTR, 0));
}
static void gi_basic(void) {
  struct itimerval g;
  memset(&g, 0xff, sizeof g);
  T_ret("ret", sc(SYS_getitimer, ITIMER_REAL, &g));
  T_bool("unarmed", tv_us(&g.it_value) == 0 && tv_us(&g.it_interval) == 0);
  T_ret("virtual", sc(SYS_getitimer, ITIMER_VIRTUAL, &g));
  T_ret("prof", sc(SYS_getitimer, ITIMER_PROF, &g));
  T_ret("bad_which", sc(SYS_getitimer, 5, &g));
  T_ret("bad_pointer", sc(SYS_getitimer, ITIMER_REAL, SP_BADPTR));
}

const struct tcase cases_time[] = {
  {"clock_gettime", "all_ids", cg_all_ids},
  {"clock_gettime", "monotonic", cg_monotonic},
  {"clock_gettime", "realtime", cg_realtime},
  {"clock_gettime", "cputime", cg_cputime},
  {"clock_gettime", "errors", cg_errors},
  {"clock_getres", "all_ids", gr_all_ids},
  {"clock_getres", "errors", gr_errors},
  {"clock_nanosleep", "relative", cn_relative},
  {"clock_nanosleep", "abstime", cn_abstime},
  {"clock_nanosleep", "errors", cn_errors},
  {"clock_nanosleep", "eintr", cn_eintr},
  {"clock_nanosleep", "eintr_abs", cn_eintr_abs},
  {"nanosleep", "basic", ns_basic},
  {"nanosleep", "errors", ns_errors},
  {"nanosleep", "eintr", ns_eintr},
  {"nanosleep", "eintr_restart", ns_eintr_restart},
  {"clock_settime", "unprivileged", cs_unprivileged},
  {"settimeofday", "unprivileged", st_unprivileged},
  {"gettimeofday", "basic", gt_basic},
  {"adjtimex", "read", ax_read},
  {"adjtimex", "set", ax_set},
  {"clock_adjtime", "basic", ca_basic},
  {"timer_create", "none", tc_none},
  {"timer_create", "signal", tc_signal},
  {"timer_create", "errors", tc_errors},
  {"timer_settime", "relative", ts_relative},
  {"timer_settime", "abstime", ts_abstime},
  {"timer_settime", "old_value", ts_old_value},
  {"timer_settime", "interval", ts_interval},
  {"timer_settime", "oneshot", ts_oneshot},
  {"timer_settime", "errors", ts_errors},
  {"timer_gettime", "remaining", tg_remaining},
  {"timer_gettime", "unarmed", tg_unarmed},
  {"timer_getoverrun", "blocked", to_blocked},
  {"timer_getoverrun", "errors", to_errors},
  {"timer_delete", "basic", td_basic},
  {"timer_delete", "armed", td_armed},
  {"setitimer", "real", si_real},
  {"setitimer", "periodic", si_periodic},
  {"setitimer", "old_value", si_old_value},
  {"setitimer", "cpu", si_cpu},
  {"setitimer", "prof_fires", si_prof_fires},
  {"setitimer", "errors", si_errors},
  {"getitimer", "basic", gi_basic},
  {0, 0, 0},
};

/* ---- benchmarks ---- */
SP_BATCH static int b_mono(long n) { struct timespec t; for (long i = 0; i < n; i++) if (sc(SYS_clock_gettime, CLOCK_MONOTONIC, &t)) return -1; return 0; }
SP_BATCH static int b_real(long n) { struct timespec t; for (long i = 0; i < n; i++) if (sc(SYS_clock_gettime, CLOCK_REALTIME, &t)) return -1; return 0; }
SP_BATCH static int b_coarse(long n) { struct timespec t; for (long i = 0; i < n; i++) if (sc(SYS_clock_gettime, CLOCK_MONOTONIC_COARSE, &t)) return -1; return 0; }
SP_BATCH static int b_getres(long n) { struct timespec t; for (long i = 0; i < n; i++) if (sc(SYS_clock_getres, CLOCK_MONOTONIC, &t)) return -1; return 0; }
SP_BATCH static int b_gtod(long n) { struct timeval t; for (long i = 0; i < n; i++) if (sc(SYS_gettimeofday, &t, 0)) return -1; return 0; }
SP_BATCH static int b_getitimer(long n) { struct itimerval g; for (long i = 0; i < n; i++) if (sc(SYS_getitimer, ITIMER_REAL, &g)) return -1; return 0; }
static int bench_tid = -1;
static int b_timer_setup(void) {
  bench_tid = mk_timer(SIGEV_NONE, 0);
  if (bench_tid < 0) return -1;
  struct sp_its v;
  its_set(&v, 1000 * SEC, 0);
  return sc(SYS_timer_settime, bench_tid, 0, &v, 0) ? -1 : 0;
}
static void b_timer_done(void) { if (bench_tid >= 0) sc(SYS_timer_delete, bench_tid); bench_tid = -1; }
SP_BATCH static int b_timer_gettime(long n) { struct sp_its g; for (long i = 0; i < n; i++) if (sc(SYS_timer_gettime, bench_tid, &g)) return -1; return 0; }
const struct tbench bench_time[] = {
  {"clock_gettime", "clock_gettime MONOTONIC", 0, b_mono, 0},
  {"clock_gettime", "clock_gettime REALTIME", 0, b_real, 0},
  {"clock_gettime", "clock_gettime MONOTONIC_COARSE", 0, b_coarse, 0},
  {"clock_getres", "clock_getres MONOTONIC", 0, b_getres, 0},
  {"gettimeofday", "gettimeofday", 0, b_gtod, 0},
  {"getitimer", "getitimer REAL", 0, b_getitimer, 0},
  {"timer_gettime", "timer_gettime armed SIGEV_NONE", b_timer_setup, b_timer_gettime, b_timer_done},
  {0, 0, 0, 0, 0},
};
const struct tchild children_time[] = {
  {"time_sig", child_sig},
  {0, 0},
};
