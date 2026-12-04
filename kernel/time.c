// SPDX-License-Identifier: GPL-2.0-or-later
/* Clocks, sleeps and POSIX timers (docs/syscalls/time.md).
 *
 * Two host clocks stand behind every clock id: host_now() (performance.now, monotonic,
 * milliseconds since the page started) and host_epoch() (Date.now, milliseconds since 1970,
 * in whole milliseconds). The CPU clocks come from the time the host has counted while a
 * process ran (proc_account) plus the current stretch for the caller.
 *
 * POSIX timers sit on the kernel's one timer list (kernel/timer.c), so a timer fires on
 * time even when its process is parked in a call with no timeout. A SIGEV_NONE timer is
 * never put on the list: its remaining time is worked out when someone asks.
 *
 * Setting the clock (clock_settime, settimeofday, adjtimex with modes) answers EPERM, as
 * Linux does for a process without CAP_SYS_TIME: what setting the clock should mean in a
 * browser is an open question for the owners (docs/syscalls/time.md, section 5). */
#include "kernel.h"
#include "net.h" /* struct ktimer, timer_set, timer_cancel */

#define SIGBIT(s) (1ull << ((s) - 1))
#define MAX_TIMERS 256 /* per process; Linux bounds them by RLIMIT_SIGPENDING */

/* ---- reading the clocks ---- */

/* The smallest step of host_now(), measured once, the first time someone asks: 0.1 ms in
 * Chrome, about 1 ms in Firefox, well under a microsecond under Node (where the figure is
 * mostly the cost of the call). Bounded, so a clock that never moves cannot hang us. */
static s64 mono_res_ns(void) {
  static s64 res;
  if (res) return res;
  double best = 1e9;
  for (int k = 0; k < 3; k++) {
    double a = host_now(), b = a;
    for (int i = 0; i < 20000 && b == a; i++) b = host_now();
    if (b > a && b - a < best) best = b - a;
  }
  res = best >= 1e9 ? 1000000 : (s64)(best * 1e6);
  if (res < 1) res = 1;
  return res;
}

static double cpu_ms_of(struct proc *p) {
  double ms = p->cpu_ms;
  if (p->resumed_at > 0) ms += host_now() - p->resumed_at; /* running now (0 while parked: proc_account) */
  return ms;
}

/* The process a CPU clock id names, or NULL. Linux's encoding: pid = ~(id >> 3), the low two
 * bits say PROF, VIRT or SCHED (3 is invalid), bit 2 makes it a thread clock. With one thread
 * per process, a thread id is a pid. */
static struct proc *cpu_clock_proc(int clk) {
  if ((clk & 3) == 3) return NULL;
  int pid = ~(clk >> 3);
  if (pid == 0) return cur;
  if (pid < 0 || pid >= NPROC || procs[pid].state == P_FREE) return NULL;
  return &procs[pid];
}

enum { K_REAL, K_MONO, K_CPU, K_BAD };
static int clock_kind(int clk) {
  switch (clk) {
  case CLOCK_REALTIME: case CLOCK_REALTIME_COARSE: case CLOCK_REALTIME_ALARM: case CLOCK_TAI: return K_REAL;
  case CLOCK_MONOTONIC: case CLOCK_MONOTONIC_RAW: case CLOCK_MONOTONIC_COARSE:
  case CLOCK_BOOTTIME: case CLOCK_BOOTTIME_ALARM: return K_MONO;
  case CLOCK_PROCESS_CPUTIME_ID: case CLOCK_THREAD_CPUTIME_ID: return K_CPU;
  }
  return clk < 0 && cpu_clock_proc(clk) ? K_CPU : K_BAD;
}
/* The clock in milliseconds; 0 or -EINVAL. CLOCK_TAI equals CLOCK_REALTIME, as on a Linux
 * machine where nothing has set the TAI offset (adjtimex reports tai 0). The coarse clocks
 * read the precise one: allowed, a coarse clock only promises no better resolution. */
static int clock_ms(int clk, double *ms) {
  switch (clock_kind(clk)) {
  case K_REAL: *ms = host_epoch(); return 0;
  case K_MONO: *ms = host_now(); return 0;
  case K_CPU: *ms = cpu_ms_of(clk < 0 ? cpu_clock_proc(clk) : cur); return 0;
  }
  return -EINVAL;
}

static void ms_to_ts(double ms, struct timespec *ts) {
  if (ms < 0) ms = 0;
  ts->tv_sec = (s64)(ms / 1000.0);
  s64 ns = (s64)((ms - (double)ts->tv_sec * 1000.0) * 1e6);
  ts->tv_nsec = (long)(ns < 0 ? 0 : ns > 999999999 ? 999999999 : ns);
}
static int ts_valid(const struct timespec *ts) { return ts->tv_sec >= 0 && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000; }
static double ts_to_ms(const struct timespec *ts) { return (double)ts->tv_sec * 1000.0 + (double)ts->tv_nsec / 1e6; }

static long sys_clock_gettime(int clk, u32 uts) {
  double ms;
  if (clock_ms(clk, &ms)) return -EINVAL;
  struct timespec ts;
  ms_to_ts(ms, &ts);
  return copy_to_user(uts, &ts, sizeof ts);
}
static long sys_clock_getres(int clk, u32 uts) {
  int k = clock_kind(clk);
  if (k == K_BAD) return -EINVAL;
  if (!uts) return 0;
  struct timespec ts = {0, 0};
  s64 ns = k == K_REAL ? 1000000 : mono_res_ns(); /* Date.now counts whole milliseconds */
  ts.tv_sec = ns / 1000000000; ts.tv_nsec = (long)(ns % 1000000000);
  return copy_to_user(uts, &ts, sizeof ts);
}
static long sys_gettimeofday(u32 utv, u32 utz) {
  if (utv) {
    struct timespec ts;
    ms_to_ts(host_epoch(), &ts);
    struct { s64 sec; long usec; } tv = {ts.tv_sec, ts.tv_nsec / 1000};
    if (copy_to_user(utv, &tv, sizeof tv)) return -EFAULT;
  }
  if (utz) { int tz[2] = {0, 0}; if (copy_to_user(utz, tz, sizeof tz)) return -EFAULT; } /* the kernel's zone is UTC */
  return 0;
}

/* ---- setting the clock: refused until the owners decide what it means here ---- */

static long sys_clock_settime(int clk, u32 uts) {
  if (clk != CLOCK_REALTIME) return -EINVAL; /* only CLOCK_REALTIME can be set; CPU clocks too give EINVAL (measured on Linux 7.2) */
  struct timespec ts;
  if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
  if (!ts_valid(&ts)) return -EINVAL;
  return -EPERM;
}
static long sys_settimeofday(u32 utv, u32 utz) {
  if (utv) {
    struct { s64 sec; long usec; } tv;
    if (copy_from_user(&tv, utv, sizeof tv)) return -EFAULT;
    if (tv.sec < 0 || tv.usec < 0 || tv.usec >= 1000000) return -EINVAL;
  }
  if (utz) { int tz[2]; if (copy_from_user(tz, utz, sizeof tz)) return -EFAULT; }
  return -EPERM;
}
/* adjtimex: reading works; any change is refused like clock_settime. The host's clock is
 * kept by the computer's own time service, so the kernel reports it as synchronised. */
#define ADJ_OFFSET_SINGLESHOT 0x0001
#define ADJ_OFFSET_READONLY 0x2000
#define ADJ_ADJTIME 0x8000
static long sys_clock_adjtime(int clk, u32 utx) {
  if (clk != CLOCK_REALTIME) return clock_kind(clk) == K_BAD ? -EINVAL : -EOPNOTSUPP;
  struct k_timex tx;
  if (copy_from_user(&tx, utx, sizeof tx)) return -EFAULT;
  if (tx.modes & ADJ_ADJTIME) {
    if (!(tx.modes & ADJ_OFFSET_SINGLESHOT)) return -EINVAL;
    if (!(tx.modes & ADJ_OFFSET_READONLY)) return -EPERM;
  } else if (tx.modes) return -EPERM;
  u32 modes = tx.modes;
  memset(&tx, 0, sizeof tx);
  tx.modes = modes;
  tx.maxerror = tx.esterror = 1000; /* microseconds: the realtime clock counts whole milliseconds */
  tx.constant = 2;
  tx.precision = 1;
  tx.tolerance = 500 << 16;         /* MAXFREQ_SCALED: 500 ppm */
  tx.tick = 10000;                  /* 1,000,000 / USER_HZ (100) */
  struct timespec ts;
  ms_to_ts(host_epoch(), &ts);
  tx.time_sec = ts.tv_sec; tx.time_usec = ts.tv_nsec / 1000;
  if (copy_to_user(utx, &tx, sizeof tx)) return -EFAULT;
  return 0; /* TIME_OK */
}

/* ---- sleeping ---- */

/* One sleep per process, kept here and not in cur->sleep_until: that field is shared by every
 * timed call, so a sleep inside a signal handler would take over the deadline of the call the
 * handler interrupted (found by the IPC session: a 10 ms nanosleep in a handler slept 268 ms).
 * A sleep is known by the address of its request, so the retry after a wake-up continues
 * it and a sleep made by a handler starts its own. */
struct tsleep {
  u32 key;        /* the request's address | 1; 0 = no sleep in progress */
  int cpu_pid;    /* a sleep on a CPU clock: the process it counts; 0 = a wall clock */
  double until;   /* host_now milliseconds, or CPU milliseconds of cpu_pid */
  u32 rem;        /* where a relative sleep reports the time it had left; 0 = nowhere */
  double left;    /* the time left when a signal interrupted it, before the handlers; -1 = not yet */
};
static struct tsleep sl[NPROC];
static double cpu_now(int pid);
static double sleep_left(struct tsleep *z) { return (z->cpu_pid ? z->until - cpu_now(z->cpu_pid) : z->until - host_now()); }

/* A signal handler ends a sleep with EINTR even with SA_RESTART (block_nr), as on Linux. On a
 * CPU clock: another process's CPU time cannot grow faster than the wall clock, so waiting
 * the CPU time still missing, then looking again, wakes on time; our own process uses no CPU
 * while it sleeps, so with one thread its sleep lasts until a signal, as on Linux. */
static long do_sleep(int clk, int flags, u32 ureq, u32 urem) {
  struct tsleep *z = &sl[cur->pid];
  if (z->key != (ureq | 1)) {
    struct proc *m = NULL;
    if (clock_kind(clk) == K_CPU) { m = clk < 0 ? cpu_clock_proc(clk) : cur; if (!m || m->state == P_FREE) return -EINVAL; }
    struct timespec ts;
    if (copy_from_user(&ts, ureq, sizeof ts)) return -EFAULT;
    if (!ts_valid(&ts)) return -EINVAL;
    double ms = ts_to_ms(&ts), now;
    if (m) now = cpu_now(m->pid);
    else clock_ms(clk, &now); /* an absolute realtime deadline becomes a monotonic one now: the
                                * realtime clock cannot be set here, so it cannot move under the sleeper */
    double left = flags & TIMER_ABSTIME ? ms - now : ms;
    if (left <= 0) { z->key = 0; return 0; }
    z->key = ureq | 1;
    z->cpu_pid = m ? m->pid : 0;
    z->until = (m ? now : host_now()) + left;
    z->rem = flags & TIMER_ABSTIME ? 0 : urem;
    z->left = -1;
  }
  /* The time left is read once: a second read can fall past the deadline and come out
   * negative, and a negative timeout makes the host wait for ever (a kfuzz stall, 2026-12-03). */
  double remain = z->cpu_pid && procs[z->cpu_pid].state == P_FREE ? 0 : sleep_left(z);
  if (remain <= 0) { z->key = 0; return 0; }
  return block_nr(z->cpu_pid == cur->pid ? -1 : remain);
}
static long sys_clock_nanosleep(int clk, int flags, u32 ureq, u32 urem) {
  switch (clock_kind(clk)) {
  case K_BAD: return -EINVAL;
  case K_CPU: /* a thread clock: Linux answers EOPNOTSUPP (glibc turns it into EINVAL) */
    if (clk == CLOCK_THREAD_CPUTIME_ID || (clk < 0 && (clk & 4))) return -EOPNOTSUPP;
    return do_sleep(clk, flags, ureq, urem);
  }
  if (clk == CLOCK_MONOTONIC_RAW || clk == CLOCK_MONOTONIC_COARSE || clk == CLOCK_REALTIME_COARSE) return -EOPNOTSUPP; /* as Linux */
  if (clk == CLOCK_REALTIME_ALARM || clk == CLOCK_BOOTTIME_ALARM) { if (fscred[cur->pid].euid != 0 && vfs_enforce >= 2) return -EPERM; }
  return do_sleep(clk, flags, ureq, urem);
}
/* From the signal code, when a signal interrupts a call, before the handlers run: a sleep
 * notes the time it has left, as Linux reports it from the moment of the interruption. */
void time_sleep_interrupted(struct proc *p) {
  struct tsleep *z = &sl[p->pid];
  if (z->key && z->rem && z->left < 0) z->left = sleep_left(z);
}
/* From the signal code, when the interrupted call is about to fail with EINTR: a sleep ends
 * and reports what was left. */
void time_sleep_eintr(struct proc *p) {
  struct tsleep *z = &sl[p->pid];
  if (!z->key) return;
  z->key = 0;
  if (!z->rem) return;
  struct timespec ts;
  ms_to_ts(z->left >= 0 ? z->left : sleep_left(z), &ts);
  copy_to_user(z->rem, &ts, sizeof ts); /* a bad pointer here is the program's loss, as on Linux */
}

/* ---- POSIX timers ---- */

struct ptimer {
  struct ktimer kt;    /* on the kernel's timer list while armed (not for SIGEV_NONE) */
  struct ptimer *next; /* the process's timers */
  int id, pid, clock, notify, signo;
  u32 value;           /* sigev_value, for when signals carry one */
  double due;          /* host_now milliseconds of the next expiry; 0 = disarmed */
  double interval;     /* milliseconds; 0 = one shot */
  int overrun;         /* expirations while its signal was still pending */
  int overrun_last;    /* overrun of the signal last delivered (timer_getoverrun) */
  int queued;          /* its signal was sent and may still be pending */
  int dropped;         /* its last signal was dropped (ignored, or a stop) */
  double backoff;      /* ms: the next check is at least this far away while busy */
  int cpu_pid;         /* a CPU-time timer: the process whose CPU time it counts; 0 = not one */
};
static struct ptimer *ptimers[NPROC];

static struct ptimer *ptimer_find(int id) {
  for (struct ptimer *t = ptimers[cur->pid]; t; t = t->next) if (t->id == id) return t;
  return NULL;
}
/* Move a periodic timer's deadline past now; returns the expiries skipped. */
static s64 ptimer_forward(struct ptimer *t, double now) {
  if (t->interval <= 0) { t->due = 0; return 0; }
  double late = now - t->due;
  s64 n = late > 0 ? (s64)(late / t->interval) : 0;
  t->due += (double)(n + 1) * t->interval;
  if (t->due <= now) t->due = now + t->interval; /* rounding at huge counts */
  return n;
}
static void ptimer_add_overrun(struct ptimer *t, s64 n) {
  s64 v = (s64)t->overrun + n;
  t->overrun = v > 0x7fffffff ? 0x7fffffff : (int)v; /* DELAYTIMER_MAX */
}
/* The signal sent last has been delivered (or dropped): its overrun count is final. Linux
 * counts the expiries up to the moment of delivery; the kernel learns of the delivery late
 * (here), so it counts up to now, which is the delivery when the handler asks. */
static void ptimer_sync(struct ptimer *t) {
  if (t->queued && !(procs[t->pid].sig_pending & SIGBIT(t->signo))) {
    double now = host_now();
    if (t->interval > 0 && t->due && t->due <= now) ptimer_add_overrun(t, ptimer_forward(t, now) + 1);
    t->overrun_last = t->overrun; t->overrun = 0; t->queued = 0;
  }
}
/* One expiry, and the ones missed since (missed). Signals carry no queue yet, so while the
 * timer's signal is pending another expiry only counts as an overrun, as Linux does with
 * its one queued signal per timer. Must be the last thing done with t: the signal can kill
 * the process, and its exit frees its timers. */
static void ptimer_deliver(struct ptimer *t, s64 missed) {
  ptimer_sync(t);
  if (t->queued) { ptimer_add_overrun(t, missed + 1); return; }
  ptimer_add_overrun(t, missed);
  t->queued = 1;
  int pid = t->pid;
  sig_send(&procs[pid], t->signo, SI_TIMER, 0, 0);
  if (procs[pid].state != P_RUN) return; /* the signal killed it: t is gone */
  t->dropped = !(procs[pid].sig_pending & SIGBIT(t->signo));
  if (t->dropped) t->queued = 0;
}
/* Linux does not re-arm a periodic timer while its signal is still queued, so a timer
 * nobody takes signals from costs nothing. Without a hook at delivery, the kernel looks
 * again later instead: while the last signal is still pending (or was dropped), each check
 * waits twice as long as the one before, from 1 ms to 64 ms. The schedule (t->due) does
 * not move, so the overrun count stays exact. */
#define BACKOFF_MAX 64.0
static void ptimer_fire(void *arg) {
  struct ptimer *t = arg;
  double now = host_now();
  if (t->due > now) { timer_set(&t->kt, t->due - now, ptimer_fire, t); return; } /* moved on by ptimer_sync */
  s64 missed = ptimer_forward(t, now);
  ptimer_sync(t);
  int busy = t->queued || t->dropped;
  t->backoff = !busy ? 0 : t->backoff ? (t->backoff * 2 < BACKOFF_MAX ? t->backoff * 2 : BACKOFF_MAX) : 1;
  if (t->due) {
    double at = t->due;
    if (t->backoff && at < now + t->backoff) at = now + t->backoff;
    timer_set(&t->kt, at - now, ptimer_fire, t);
  }
  ptimer_deliver(t, missed);
}

/* ---- CPU-time timers: POSIX timers on a CPU clock, ITIMER_VIRTUAL and ITIMER_PROF ----
 * Their deadlines are in CPU milliseconds of the process they measure. The host reports a
 * process's CPU time each time it parks (proc_account): at every blocking call and at the
 * end of every time slice, so they fire within a slice (8 ms) of their deadline. A process
 * that computes without system calls is never parked and never sees them, as with every
 * other signal. Delivery happens from a kernel timer on the next turn, not inside
 * proc_account: the host is in the middle of parking that process there. */
struct itimer_cpu { double due[2], ival[2]; }; /* [0] ITIMER_VIRTUAL, [1] ITIMER_PROF */
static struct itimer_cpu itimers[NPROC];
static int cpu_armed;          /* armed CPU-time timers anywhere: 0 keeps proc_account cheap */
static struct ktimer cpu_kick; /* runs cpu_deliver on the next turn */
#define SIGVTALRM 26
#define SIGPROF 27

static void cpu_recount(void) {
  int n = 0;
  for (int i = 0; i < NPROC; i++) {
    for (struct ptimer *t = ptimers[i]; t; t = t->next) n += t->cpu_pid && t->due && t->notify != SIGEV_NONE;
    n += (itimers[i].due[0] != 0) + (itimers[i].due[1] != 0);
  }
  cpu_armed = n;
}
static double cpu_now(int pid) { return procs[pid].state == P_FREE ? 0 : cpu_ms_of(&procs[pid]); }
/* Deliver every CPU-time timer that is due. A delivery can kill a process and free its
 * timers, so the scan starts again after each one; each fired timer moves past now or is
 * disarmed, so this ends. */
static void cpu_deliver(void *arg) {
  (void)arg;
  for (int again = 1; again;) {
    again = 0;
    for (int i = 1; i < NPROC && !again; i++) {
      for (int w = 0; w < 2; w++) {
        struct itimer_cpu *it = &itimers[i];
        if (!it->due[w] || procs[i].state != P_RUN) continue;
        double now = cpu_now(i);
        if (now < it->due[w]) continue;
        if (it->ival[w] > 0) { s64 n = (s64)((now - it->due[w]) / it->ival[w]); it->due[w] += (double)(n + 1) * it->ival[w]; }
        else it->due[w] = 0;
        sig_send(&procs[i], w ? SIGPROF : SIGVTALRM, 0x80, 0, 0);
        again = 1;
        break;
      }
      for (struct ptimer *t = ptimers[i]; t && !again; t = t->next) {
        if (!t->cpu_pid || !t->due || t->notify == SIGEV_NONE) continue;
        if (procs[t->cpu_pid].state != P_RUN) { t->due = 0; continue; } /* the clock's process is gone */
        double now = cpu_now(t->cpu_pid);
        if (now < t->due) continue;
        s64 missed = ptimer_forward(t, now);
        ptimer_deliver(t, missed);
        again = 1;
      }
    }
  }
  cpu_recount();
}
/* From proc_account: pid's CPU time grew. */
void time_cpu_account(int pid) {
  if (!cpu_armed || cpu_kick.armed) return;
  double now = cpu_now(pid);
  int due = (itimers[pid].due[0] && now >= itimers[pid].due[0]) || (itimers[pid].due[1] && now >= itimers[pid].due[1]);
  for (int i = 1; i < NPROC && !due; i++)
    for (struct ptimer *t = ptimers[i]; t && !due; t = t->next)
      if (t->cpu_pid == pid && t->due && t->notify != SIGEV_NONE && now >= t->due) due = 1;
  if (due) timer_set(&cpu_kick, 0, cpu_deliver, NULL);
}
/* setitimer and getitimer for ITIMER_VIRTUAL (1) and ITIMER_PROF (2), from the signal
 * code. Both count the whole time the process runs: the kernel cannot tell time spent in
 * the program from time spent in its system calls (ITIMER_VIRTUAL should count only the
 * first). */
static void ms_to_tv(double ms, s64 *sec, long *usec) {
  if (ms < 0) ms = 0;
  *sec = (s64)(ms / 1000.0);
  *usec = (long)((ms - (double)*sec * 1000.0) * 1000.0);
}
long time_getitimer_cpu(int which, u32 uval) {
  struct itimer_cpu *it = &itimers[cur->pid];
  int w = which - 1;
  struct k_itimerval v;
  memset(&v, 0, sizeof v);
  if (it->due[w]) { double left = it->due[w] - cpu_now(cur->pid); ms_to_tv(left > 0 ? left : 0.001, &v.value_sec, &v.value_usec); }
  ms_to_tv(it->ival[w], &v.interval_sec, &v.interval_usec);
  return copy_to_user(uval, &v, sizeof v);
}
long time_setitimer_cpu(int which, u32 unew, u32 uold) {
  struct itimer_cpu *it = &itimers[cur->pid];
  int w = which - 1;
  struct k_itimerval v;
  if (copy_from_user(&v, unew, sizeof v)) return -EFAULT;
  if (v.value_sec < 0 || v.value_usec < 0 || v.value_usec >= 1000000 || v.interval_sec < 0 || v.interval_usec < 0 || v.interval_usec >= 1000000) return -EINVAL;
  if (uold) { long e = time_getitimer_cpu(which, uold); if (e) return e; }
  double val = (double)v.value_sec * 1000.0 + v.value_usec / 1000.0;
  it->ival[w] = val > 0 ? (double)v.interval_sec * 1000.0 + v.interval_usec / 1000.0 : 0;
  it->due[w] = val > 0 ? cpu_now(cur->pid) + val : 0;
  cpu_recount();
  return 0;
}

static long sys_timer_create(int clk, u32 usev, u32 uid) {
  int cpu_pid = 0;
  switch (clock_kind(clk)) {
  case K_BAD: return -EINVAL;
  case K_CPU: {
    struct proc *m = clk < 0 ? cpu_clock_proc(clk) : cur;
    if (!m || m->state != P_RUN) return -EINVAL;
    if (clk < 0 && (clk & 4) && m != cur) return -EINVAL; /* a thread clock: only our own thread */
    cpu_pid = m->pid;
    break;
  }
  }
  if (clk == CLOCK_MONOTONIC_RAW || clk == CLOCK_MONOTONIC_COARSE || clk == CLOCK_REALTIME_COARSE) return -EOPNOTSUPP; /* as Linux */
  if ((clk == CLOCK_REALTIME_ALARM || clk == CLOCK_BOOTTIME_ALARM) && fscred[cur->pid].euid != 0 && vfs_enforce >= 2) return -EPERM;
  /* A process killed inside its own call runs on until it next blocks (see fd_alloc): its
   * timers were freed by its exit and must not come back. */
  if (cur->state != P_RUN) return -EAGAIN;
  struct k_sigevent ev;
  int n = 0, id = 0;
  for (struct ptimer *t = ptimers[cur->pid]; t; t = t->next) n++;
  if (n >= MAX_TIMERS) return -EAGAIN;
  for (int again = 1; again;) { /* the smallest free id */
    again = 0;
    for (struct ptimer *t = ptimers[cur->pid]; t; t = t->next) if (t->id == id) { id++; again = 1; }
  }
  if (usev) {
    if (copy_from_user(&ev, usev, sizeof ev)) return -EFAULT;
    switch (ev.notify) {
    case SIGEV_THREAD_ID: if (ev.tid != cur->pid) return -EINVAL; /* one thread: its id is the pid */
      /* fall through */
    case SIGEV_SIGNAL: case SIGEV_THREAD: if (ev.signo <= 0 || ev.signo > 64) return -EINVAL;
      /* fall through */
    case SIGEV_NONE: break;
    default: return -EINVAL;
    }
  } else { memset(&ev, 0, sizeof ev); ev.notify = SIGEV_SIGNAL; ev.signo = SIGALRM; ev.value = (u32)id; }
  if (copy_to_user(uid, &id, sizeof id)) return -EFAULT;
  struct ptimer *t = kzalloc(sizeof *t);
  if (!t) return -EAGAIN;
  t->id = id; t->pid = cur->pid; t->clock = clk; t->notify = ev.notify; t->signo = ev.signo; t->value = ev.value; t->cpu_pid = cpu_pid;
  t->next = ptimers[cur->pid];
  ptimers[cur->pid] = t;
  return 0;
}
/* Remaining time and interval of t, as of now. */
static void ptimer_get(struct ptimer *t, struct k_itimerspec *v) {
  double now = t->cpu_pid ? cpu_now(t->cpu_pid) : host_now(), left = 0;
  if (t->cpu_pid && procs[t->cpu_pid].state != P_RUN) t->due = 0;
  if (t->due) {
    if (t->notify == SIGEV_NONE && t->due <= now) { /* nothing fires it: catch up here */
      ptimer_forward(t, now);
    }
    if (t->due && t->due <= now && t->interval > 0) /* a delayed check: the next expiry on the schedule */
      left = t->due + (double)((s64)((now - t->due) / t->interval) + 1) * t->interval - now;
    else if (t->due) { left = t->due - now; if (left <= 0) left = 1e-6; } /* expired, not yet handled: 1 ns, as Linux */
  }
  ms_to_ts(left, &v->value);
  ms_to_ts(t->interval, &v->interval);
}
static long sys_timer_gettime(int id, u32 uval) {
  struct ptimer *t = ptimer_find(id);
  if (!t) return -EINVAL;
  struct k_itimerspec v;
  ptimer_get(t, &v);
  return copy_to_user(uval, &v, sizeof v);
}
static long sys_timer_settime(int id, int flags, u32 unew, u32 uold) {
  struct ptimer *t = ptimer_find(id);
  if (!t) return -EINVAL;
  struct k_itimerspec v, old;
  if (!unew) return -EINVAL; /* as Linux */
  if (copy_from_user(&v, unew, sizeof v)) return -EFAULT;
  if (!ts_valid(&v.value) || !ts_valid(&v.interval)) return -EINVAL;
  if (uold) { ptimer_get(t, &old); if (copy_to_user(uold, &old, sizeof old)) return -EFAULT; }
  timer_cancel(&t->kt);
  t->overrun = t->overrun_last = 0; t->queued = 0; t->dropped = 0; t->backoff = 0;
  double value = ts_to_ms(&v.value), now = t->cpu_pid ? cpu_now(t->cpu_pid) : host_now();
  if (v.value.tv_sec == 0 && v.value.tv_nsec == 0) { t->due = 0; t->interval = 0; if (t->cpu_pid) cpu_recount(); return 0; } /* disarm */
  t->interval = ts_to_ms(&v.interval);
  if (flags & TIMER_ABSTIME) { double c = now; if (!t->cpu_pid) clock_ms(t->clock, &c); value -= c; } /* the timer's own clock */
  t->due = now + (value > 0 || t->interval <= 0 ? (value > 0 ? value : 0) : value); /* a periodic deadline in the past: the expiries since count as overruns, as Linux */
  if (t->notify == SIGEV_NONE) return 0;
  if (t->cpu_pid) { /* checked when the host reports CPU time; already due: at once */
    cpu_recount();
    if (value <= 0) { cpu_deliver(NULL); return cur->state == P_RUN ? 0 : -ERESTARTSYS; }
    return 0;
  }
  if (value > 0) { timer_set(&t->kt, value, ptimer_fire, t); return 0; }
  ptimer_fire(t); /* already due: the signal is sent before the call returns, as on Linux */
  return cur->state == P_RUN ? 0 : -ERESTARTSYS;
}
static long sys_timer_getoverrun(int id) {
  struct ptimer *t = ptimer_find(id);
  if (!t) return -EINVAL;
  ptimer_sync(t);
  return t->overrun_last;
}
static long sys_timer_delete(int id) {
  for (struct ptimer **pp = &ptimers[cur->pid]; *pp; pp = &(*pp)->next) {
    struct ptimer *t = *pp;
    if (t->id != id) continue;
    *pp = t->next;
    timer_cancel(&t->kt);
    int was_cpu = t->cpu_pid;
    kfree(t);
    if (was_cpu) cpu_recount();
    return 0;
  }
  return -EINVAL;
}

/* execve: the POSIX timers go (POSIX), and so does a sleep's report address. Interval
 * timers (setitimer) survive execve. */
void time_proc_exec(struct proc *p) {
  struct ptimer *t = ptimers[p->pid];
  ptimers[p->pid] = NULL;
  while (t) { struct ptimer *n = t->next; timer_cancel(&t->kt); kfree(t); t = n; }
  memset(&sl[p->pid], 0, sizeof sl[p->pid]); /* a sleep in progress */
  cpu_recount();
}
/* exit: everything goes, the CPU interval timers too */
void time_proc_end(struct proc *p) {
  memset(&itimers[p->pid], 0, sizeof itimers[p->pid]);
  time_proc_exec(p);
}

long time_syscall(long nr, long a, long b, long c, long d) {
  switch (nr) {
  case SYS_clock_gettime: return sys_clock_gettime(a, b);
  case SYS_clock_getres: return sys_clock_getres(a, b);
  case SYS_clock_settime: return sys_clock_settime(a, b);
  case SYS_clock_nanosleep: return sys_clock_nanosleep(a, b, c, d);
  case SYS_nanosleep: return do_sleep(CLOCK_MONOTONIC, 0, a, b);
  case SYS_gettimeofday: return sys_gettimeofday(a, b);
  case SYS_settimeofday: return sys_settimeofday(a, b);
  case SYS_adjtimex: return sys_clock_adjtime(CLOCK_REALTIME, a);
  case SYS_clock_adjtime: return sys_clock_adjtime(a, b);
  case SYS_timer_create: return sys_timer_create(a, b, c);
  case SYS_timer_settime: return sys_timer_settime(a, b, c, d);
  case SYS_timer_gettime: return sys_timer_gettime(a, b);
  case SYS_timer_getoverrun: return sys_timer_getoverrun(a);
  case SYS_timer_delete: return sys_timer_delete(a);
  }
  return -ENOSYS;
}
