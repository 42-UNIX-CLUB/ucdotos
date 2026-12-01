// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: signals (actions, the mask, pending and queued signals, waiting for
 * them, sending them, the alternate stack, and what the sa_flags change).
 *
 * Handlers are installed with the C library's sigaction (a raw rt_sigaction on x86_64
 * needs a restorer); the raw call is tested for its errors and for SIG_IGN. Real-time
 * signals are used by raw number from 35 up: glibc keeps 32 to 34 for itself.
 * On UC.OS a signal sent to ourselves runs its handler at the next system call, on Linux
 * before the call that sent it returns; the cases make one cheap call (deliver_point)
 * after sending, so both have run the handler by then. */
#include "sp.h"
#ifndef __wasm__
#include <stddef.h>
/* the siginfo offsets this file uses, checked against glibc's siginfo_t */
_Static_assert(offsetof(siginfo_t, si_code) == 8, "si_code");
_Static_assert(offsetof(siginfo_t, si_pid) == (SP_LP64 ? 16 : 12), "si_pid");
_Static_assert(offsetof(siginfo_t, si_uid) == (SP_LP64 ? 20 : 16), "si_uid");
_Static_assert(offsetof(siginfo_t, si_value) == (SP_LP64 ? 24 : 20), "si_value");
_Static_assert(offsetof(siginfo_t, si_status) == (SP_LP64 ? 24 : 20), "si_status");
#endif
/* A handler with SA_ONSTACK: on UC.OS the C library switches the stack itself, so it must
 * hear about the alternate stack through its own sigaltstack(). Main's C library has no
 * sigaltstack (and no SS_ONSTACK): there the raw call is all there is. */
#if !defined(__wasm__) || defined(SS_ONSTACK)
#define SP_LIBC_ALTSTACK 1
#else
#define SP_LIBC_ALTSTACK 0
#endif
#ifndef SI_USER
#define SI_USER 0
#endif
#ifndef SI_QUEUE
#define SI_QUEUE (-1)
#endif
#ifndef SI_TKILL
#define SI_TKILL (-6)
#endif
#ifndef CLD_EXITED
#define CLD_EXITED 1
#endif
#ifndef SS_ONSTACK
#define SS_ONSTACK 1
#endif
#ifndef SS_DISABLE
#define SS_DISABLE 2
#endif
#ifndef SS_AUTODISARM
#define SS_AUTODISARM (1u << 31)
#endif
#ifndef P_PID
#define P_PID 1
#endif
#ifndef WEXITED
#define WEXITED 4
#endif
#ifndef WNOWAIT
#define WNOWAIT 0x01000000
#endif
#define RT1 35 /* real-time signals by raw number, clear of glibc's 32 to 34 */
#define RT2 36
#define BIT(s) (1ULL << ((s) - 1))
/* Linux's stack_t (the same layout on 32 and 64 bits: pointer, int, size_t) */
struct sp_stack { void *sp; int flags; size_t size; };
/* siginfo fields: si_signo at 0, si_code at 8, then pid, uid, value (or status) in the union */
#define SI_SIGNO(si) (((int *)(si))[0])
#define SI_CODE(si) (((int *)(si))[2])
#define SI_PID(si) SI_INT(si, 0)
#define SI_UID(si) SI_INT(si, 1)
#define SI_VALUE(si) SI_INT(si, 2) /* sival_int; si_status for SIGCHLD */

/* ---- helpers ---- */
static unsigned long long getmask(void) { unsigned long long m = 0; sc(SYS_rt_sigprocmask, SIG_BLOCK, 0, &m, 8); return m; }
static void setmask(unsigned long long m) { sc(SYS_rt_sigprocmask, SIG_SETMASK, &m, 0, 8); }
static void block(unsigned long long m) { sc(SYS_rt_sigprocmask, SIG_BLOCK, &m, 0, 8); }
static unsigned long long pending(void) { unsigned long long m = 0; sc(SYS_rt_sigpending, &m, 8); return m; }
static void deliver_point(void) { sc(SYS_getppid); }
static long self_kill(int sig) { long r = sc(SYS_kill, sc(SYS_getpid), sig); deliver_point(); return r; }
/* End of a case that blocked signals: ignoring a signal throws away a pending one, so a
 * signal the case could not collect (its call missing) does not kill the program when the
 * driver unblocks everything. SIGCHLD is left alone (its default is already to ignore). */
static void drain(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = SIG_IGN;
  for (int i = 1; i < 65; i++) if (i != SIGKILL && i != SIGSTOP && i != SIGCHLD) sigaction(i, &sa, 0);
}
static void fill_mask(sigset_t *s, unsigned long long m) {
  sigemptyset(s);
  for (int i = 1; i < 65; i++) if (m & BIT(i)) sigaddset(s, i);
}
static int install(int sig, void (*h)(int), int flags, unsigned long long m) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = h;
  sa.sa_flags = flags;
  fill_mask(&sa.sa_mask, m);
  return sigaction(sig, &sa, 0) < 0 ? -errno : 0;
}
static int install_info(int sig, void (*h)(int, siginfo_t *, void *), int flags) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_sigaction = h;
  sa.sa_flags = SA_SIGINFO | flags;
  sigemptyset(&sa.sa_mask);
  return sigaction(sig, &sa, 0) < 0 ? -errno : 0;
}
/* rt_sigqueueinfo with a siginfo we build: our own pid and uid, the given code and value */
static void make_info(unsigned char *si, int sig, int code, int val) {
  memset(si, 0, 128);
  SI_SIGNO(si) = sig;
  SI_CODE(si) = code;
  SI_PID(si) = (int)sc(SYS_getpid);
  SI_UID(si) = (int)sc(SYS_getuid);
  SI_VALUE(si) = val;
}
static long queue(long pid, int sig, int code, int val) {
  unsigned char si[128];
  make_info(si, sig, code, val);
  return sc(SYS_rt_sigqueueinfo, pid, sig, si);
}
static long twait(unsigned long long set, void *si, long ns) {
  struct timespec ts = {ns / 1000000000L, ns % 1000000000L};
  return sc(SYS_rt_sigtimedwait, &set, si, &ts, 8);
}
static void ms_sleep(long ms) { struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&ts, 0); }
static void timer_ms(long ms) {
  struct itimerval it;
  memset(&it, 0, sizeof it);
  it.it_value.tv_sec = ms / 1000;
  it.it_value.tv_usec = (ms % 1000) * 1000;
  setitimer(ITIMER_REAL, &it, 0);
}
/* reap a child that a signal should end; if it is still there after ms (the signal was
 * never sent), kill it, so the case cannot hang. Returns the wait status. */
static int reap_within(long pid, int ms) {
  int st = 0;
  for (int i = 0; i < ms / 10; i++) {
    if (sc(SYS_wait4, pid, &st, WNOHANG, 0) == pid) return st;
    ms_sleep(10);
  }
  sc(SYS_kill, pid, SIGKILL);
  sp_reap(pid, &st);
  return st;
}
/* a pid that existed and is gone: a child that exited and was reaped */
static long gone_pid(void) {
  long pid = sp_child("exit", "0");
  if (pid > 0) sp_reap(pid, 0);
  return pid;
}

/* handler state */
static volatile int hits, depth, maxdepth, last_sig;
static volatile int h_code, h_value, h_pid_self, h_uid_self, h_signo, h_uc_set, h_blocked, h_other_blocked;
static volatile int h_pw = -1;
static void reset_h(void) { hits = depth = maxdepth = last_sig = 0; h_code = h_value = h_pid_self = h_uid_self = h_signo = h_uc_set = h_blocked = h_other_blocked = -99; }
static void h_count(int s) { hits++; last_sig = s; }
static void h_mask(int s) {
  unsigned long long m = getmask();
  h_blocked = (m & BIT(s)) != 0;
  h_other_blocked = (m & BIT(SIGUSR2)) != 0;
  hits++;
}
static void h_info(int s, siginfo_t *si, void *uc) {
  hits++;
  h_signo = SI_SIGNO(si);
  h_code = SI_CODE(si);
  h_value = SI_VALUE(si);
  h_pid_self = SI_PID(si) == (int)sc(SYS_getpid);
  h_uid_self = SI_UID(si) == (int)sc(SYS_getuid);
  h_uc_set = uc != 0;
}
static void h_nest(int s) { /* raises itself once from inside: shows whether the signal is blocked in its handler */
  hits++;
  depth++;
  if (depth > maxdepth) maxdepth = depth;
  if (hits == 1) self_kill(s);
  depth--;
}
static void h_write(int s) { hits++; if (h_pw >= 0) sc(SYS_write, h_pw, "x", 1); }

/* ---- rt_sigaction ---- */
static void rt_sigaction_errors(void) {
  unsigned char act[64], old[64];
  memset(act, 0, sizeof act);
  T_ret("signal_0", sc(SYS_rt_sigaction, 0, act, old, 8));
  T_ret("signal_65", sc(SYS_rt_sigaction, 65, act, old, 8));
  T_ret("set_sigkill", sc(SYS_rt_sigaction, SIGKILL, act, 0, 8));
  T_ret("set_sigstop", sc(SYS_rt_sigaction, SIGSTOP, act, 0, 8));
  T_ret("query_sigkill", sc(SYS_rt_sigaction, SIGKILL, 0, old, 8));
  T_ret("sigsetsize_4", sc(SYS_rt_sigaction, SIGUSR1, 0, old, 4));
  T_ret("sigsetsize_16", sc(SYS_rt_sigaction, SIGUSR1, 0, old, 16));
  T_ret("bad_old_pointer", sc(SYS_rt_sigaction, SIGUSR1, 0, SP_BADPTR, 8));
}
static void rt_sigaction_raw_ignore(void) {
  unsigned char act[64], old[64];
  memset(act, 0, sizeof act);
  memset(old, 0xff, sizeof old);
  T_ret("query", sc(SYS_rt_sigaction, SIGUSR1, 0, old, 8));
  T_bool("default", *(unsigned long *)old == 0);
  *(unsigned long *)act = 1; /* SIG_IGN: no restorer needed, no handler runs */
  T_ret("set_ignore", sc(SYS_rt_sigaction, SIGUSR1, act, old, 8));
  T_bool("old_default", *(unsigned long *)old == 0);
  memset(old, 0, sizeof old);
  sc(SYS_rt_sigaction, SIGUSR1, 0, old, 8);
  T_bool("now_ignored", *(unsigned long *)old == 1);
  T_ret("ignored_kill", self_kill(SIGUSR1)); /* still alive afterwards */
  T_ret("pending_after", (long)(pending() & BIT(SIGUSR1)));
}
static void rt_sigaction_libc(void) {
  reset_h();
  T_ret("install", install(SIGUSR1, h_count, SA_RESTART, BIT(SIGUSR2)));
  struct sigaction o;
  memset(&o, 0, sizeof o);
  T_ret("query", sigaction(SIGUSR1, 0, &o) < 0 ? -errno : 0);
  T_bool("same_handler", o.sa_handler == h_count);
  T_bool("restart_flag", (o.sa_flags & SA_RESTART) != 0);
  T_bool("siginfo_flag", (o.sa_flags & SA_SIGINFO) != 0);
  T_bool("mask_kept", sigismember(&o.sa_mask, SIGUSR2) == 1);
  unsigned char raw[64];
  memset(raw, 0, sizeof raw);
  sc(SYS_rt_sigaction, SIGUSR1, 0, raw, 8);
  T_bool("raw_handler_set", *(unsigned long *)raw > 1);
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("signal", last_sig);
  T_ret("set_kill_ignored", install(SIGKILL, SIG_IGN, 0, 0));
}
static void rt_sigaction_ignore_discards(void) {
  /* setting SIG_IGN throws away a pending signal of that number */
  block(BIT(SIGUSR1));
  T_ret("kill", sc(SYS_kill, sc(SYS_getpid), SIGUSR1));
  T_bool("pending", (pending() & BIT(SIGUSR1)) != 0);
  T_ret("ignore", install(SIGUSR1, SIG_IGN, 0, 0));
  T_bool("still_pending", (pending() & BIT(SIGUSR1)) != 0);
  drain();
}
static void rt_sigaction_sa_mask(void) {
  reset_h();
  T_ret("install", install(SIGUSR1, h_mask, 0, BIT(SIGUSR2)));
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("self_blocked_inside", h_blocked);
  T_val("sa_mask_blocked_inside", h_other_blocked);
  T_bool("mask_after", (getmask() & (BIT(SIGUSR1) | BIT(SIGUSR2))) != 0);
}

/* ---- rt_sigprocmask ---- */
static void rt_sigprocmask_basic(void) {
  setmask(0);
  unsigned long long s = BIT(SIGUSR1) | BIT(RT1), old = ~0ULL;
  T_ret("block", sc(SYS_rt_sigprocmask, SIG_BLOCK, &s, &old, 8));
  T_val("old", (long long)old);
  T_val("now", (long long)getmask());
  s = BIT(SIGUSR2);
  T_ret("block_more", sc(SYS_rt_sigprocmask, SIG_BLOCK, &s, 0, 8));
  s = BIT(SIGUSR1);
  T_ret("unblock", sc(SYS_rt_sigprocmask, SIG_UNBLOCK, &s, &old, 8));
  T_val("old2", (long long)old);
  T_val("now2", (long long)getmask());
  s = BIT(SIGHUP);
  T_ret("setmask", sc(SYS_rt_sigprocmask, SIG_SETMASK, &s, 0, 8));
  T_val("now3", (long long)getmask());
  drain();
}
static void rt_sigprocmask_unblockable(void) {
  unsigned long long all = ~0ULL, now = 0;
  T_ret("set_all", sc(SYS_rt_sigprocmask, SIG_SETMASK, &all, 0, 8));
  sc(SYS_rt_sigprocmask, SIG_BLOCK, 0, &now, 8);
  T_bool("sigkill_blocked", (now & BIT(SIGKILL)) != 0);
  T_bool("sigstop_blocked", (now & BIT(SIGSTOP)) != 0);
  T_val("mask", (long long)now);
  drain();
}
static void rt_sigprocmask_errors(void) {
  unsigned long long s = BIT(SIGUSR1), old;
  T_ret("bad_how", sc(SYS_rt_sigprocmask, 3, &s, 0, 8));
  T_ret("bad_how_null_set", sc(SYS_rt_sigprocmask, 3, 0, &old, 8));
  T_ret("sigsetsize_4", sc(SYS_rt_sigprocmask, SIG_BLOCK, &s, 0, 4));
  T_ret("sigsetsize_16", sc(SYS_rt_sigprocmask, SIG_BLOCK, &s, 0, 16));
  T_ret("bad_set_pointer", sc(SYS_rt_sigprocmask, SIG_BLOCK, SP_BADPTR, 0, 8));
  T_ret("bad_old_pointer", sc(SYS_rt_sigprocmask, SIG_BLOCK, 0, SP_BADPTR, 8));
  T_bool("mask_unchanged", (getmask() & BIT(SIGUSR1)) == 0);
  drain();
}
static void rt_sigprocmask_unblock_delivers(void) {
  reset_h();
  install(SIGUSR1, h_count, 0, 0);
  block(BIT(SIGUSR1));
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  deliver_point();
  T_val("hits_blocked", hits);
  unsigned long long s = BIT(SIGUSR1);
  T_ret("unblock", sc(SYS_rt_sigprocmask, SIG_UNBLOCK, &s, 0, 8));
  deliver_point();
  T_val("hits_after", hits);
  drain();
}

/* ---- rt_sigpending ---- */
static void rt_sigpending_basic(void) {
  unsigned long long p = ~0ULL;
  T_ret("empty", sc(SYS_rt_sigpending, &p, 8));
  T_val("set_empty", (long long)p);
  block(BIT(SIGUSR1) | BIT(RT1));
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  sc(SYS_kill, sc(SYS_getpid), RT1);
  p = 0;
  T_ret("after_kill", sc(SYS_rt_sigpending, &p, 8));
  T_val("set", (long long)p);
  T_ret("ignore_usr1", install(SIGUSR1, SIG_IGN, 0, 0));
  T_ret("ignore_rt1", install(RT1, SIG_IGN, 0, 0));
  T_val("set_after_ignore", (long long)pending());
  drain();
}
static void rt_sigpending_errors(void) {
  unsigned long long p[2] = {0, 0};
  T_ret("sigsetsize_16", sc(SYS_rt_sigpending, p, 16));
  T_ret("sigsetsize_4", sc(SYS_rt_sigpending, p, 4));
  T_ret("bad_pointer", sc(SYS_rt_sigpending, SP_BADPTR, 8));
}
static void rt_sigpending_unblocked_handler(void) {
  /* a signal with a handler is not pending once delivered */
  reset_h();
  install(SIGUSR1, h_count, 0, 0);
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("set", (long long)pending());
}

/* ---- rt_sigsuspend ---- */
static void rt_sigsuspend_pending(void) {
  reset_h();
  install(SIGUSR1, h_count, 0, 0);
  install(SIGALRM, h_count, 0, 0);
  block(BIT(SIGUSR1));
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  timer_ms(500); /* a safety net only: the pending signal ends the wait at once */
  unsigned long long m = 0;
  T_ret("suspend", sc(SYS_rt_sigsuspend, &m, 8));
  T_val("hits", hits);
  T_val("signal", last_sig);
  T_bool("mask_restored", (getmask() & BIT(SIGUSR1)) != 0);
  drain();
}
static void rt_sigsuspend_timer(void) {
  reset_h();
  install(SIGALRM, h_count, 0, 0);
  block(BIT(SIGALRM) | BIT(SIGUSR2));
  timer_ms(20);
  unsigned long long m = BIT(SIGUSR2);
  T_ret("suspend", sc(SYS_rt_sigsuspend, &m, 8));
  T_val("hits", hits);
  T_val("signal", last_sig);
  T_val("mask_after", (long long)getmask());
  drain();
}
static void rt_sigsuspend_errors(void) {
  unsigned long long m = 0;
  T_ret("sigsetsize_4", sc(SYS_rt_sigsuspend, &m, 4));
  T_ret("bad_pointer", sc(SYS_rt_sigsuspend, SP_BADPTR, 8));
}

/* ---- kill ---- */
static void kill_self(void) {
  T_ret("signal_0", sc(SYS_kill, sc(SYS_getpid), 0));
  T_ret("group_0", sc(SYS_kill, 0, 0));
  /* not kill(-getpgid(0), 0): inside UC.OS this program is in group 1, and -1 means "every process" */
  block(BIT(SIGUSR1));
  T_ret("blocked", sc(SYS_kill, sc(SYS_getpid), SIGUSR1));
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(SIGUSR1), si, 0));
  T_val("code", SI_CODE(si));
  T_bool("pid_self", SI_PID(si) == sc(SYS_getpid));
  T_bool("uid_self", SI_UID(si) == sc(SYS_getuid));
  drain();
}
static void kill_errors(void) {
  long gone = gone_pid();
  T_ret("missing_pid", sc(SYS_kill, gone, 0));
  T_ret("missing_group", sc(SYS_kill, -gone, 0));
  T_ret("signal_65", sc(SYS_kill, sc(SYS_getpid), 65));
  T_ret("signal_neg", sc(SYS_kill, sc(SYS_getpid), -1));
  T_ret("init_not_ours", sc(SYS_kill, 1, 0));
  T_ret("init_term", sc(SYS_kill, 1, SIGTERM));
}
static void kill_child(void) {
  long pid = sp_child("pause", 0);
  T_ok("spawn", pid);
  ms_sleep(20);
  T_ret("probe", sc(SYS_kill, pid, 0));
  T_ret("term", sc(SYS_kill, pid, SIGTERM));
  int st = reap_within(pid, 2000);
  T_bool("signaled", WIFSIGNALED(st));
  T_val("termsig", WIFSIGNALED(st) ? WTERMSIG(st) : -1);
}
static void kill_group(void) {
  long pid = sp_child("setsid", "3000");
  T_ok("spawn", pid);
  int leads = 0;
  for (int i = 0; i < 100 && !(leads = sc(SYS_getpgid, pid) == pid); i++) ms_sleep(10);
  T_bool("child_leads", leads);
  T_ret("group_probe", sc(SYS_kill, -pid, 0));
  T_ret("group_term", sc(SYS_kill, -pid, SIGTERM));
  int st = 0;
  sp_reap(pid, &st);
  T_val("termsig", WIFSIGNALED(st) ? WTERMSIG(st) : -1);
}

/* ---- tgkill, tkill ---- */
static void tgkill_basic(void) {
  long pid = sc(SYS_getpid), tid = pid; /* one thread: its tid is the pid */
  T_ret("self_0", sc(SYS_tgkill, pid, tid, 0));
  block(BIT(SIGUSR1));
  T_ret("self_usr1", sc(SYS_tgkill, pid, tid, SIGUSR1));
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(SIGUSR1), si, 0));
  T_val("code", SI_CODE(si));
  T_bool("pid_self", SI_PID(si) == pid);
  T_bool("uid_self", SI_UID(si) == sc(SYS_getuid));
  drain();
}
static void tgkill_errors(void) {
  long pid = sc(SYS_getpid), tid = pid, gone = gone_pid();
  T_ret("tgid_0", sc(SYS_tgkill, 0, tid, 0));
  T_ret("tid_0", sc(SYS_tgkill, pid, 0, 0));
  T_ret("tid_neg", sc(SYS_tgkill, pid, -1, 0));
  T_ret("signal_65", sc(SYS_tgkill, pid, tid, 65));
  T_ret("missing_tid", sc(SYS_tgkill, pid, gone, 0));
  long child = sp_child("sleep", "300");
  T_ret("wrong_group", sc(SYS_tgkill, pid, child, 0));
  T_ret("child_own", sc(SYS_tgkill, child, child, 0));
  sc(SYS_kill, child, SIGKILL);
  sp_reap(child, 0);
}
static void tkill_basic(void) {
  long tid = sc(SYS_getpid); /* one thread: its tid is the pid */
  T_ret("self_0", sc(SYS_tkill, tid, 0));
  block(BIT(SIGUSR2));
  T_ret("self_usr2", sc(SYS_tkill, tid, SIGUSR2));
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(SIGUSR2), si, 0));
  T_val("code", SI_CODE(si));
  T_bool("pid_self", SI_PID(si) == sc(SYS_getpid));
  drain();
}
static void tkill_errors(void) {
  long gone = gone_pid();
  T_ret("tid_0", sc(SYS_tkill, 0, 0));
  T_ret("tid_neg", sc(SYS_tkill, -1, 0));
  T_ret("signal_65", sc(SYS_tkill, sc(SYS_getpid), 65));
  T_ret("missing", sc(SYS_tkill, gone, 0));
}

/* ---- rt_sigqueueinfo, rt_tgsigqueueinfo ---- */
static void rt_sigqueueinfo_self(void) {
  block(BIT(RT1));
  T_ret("queue", queue(sc(SYS_getpid), RT1, SI_QUEUE, 1234));
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(RT1), si, 0));
  T_val("signo", SI_SIGNO(si));
  T_val("code", SI_CODE(si));
  T_val("value", SI_VALUE(si));
  T_bool("pid_self", SI_PID(si) == sc(SYS_getpid));
  T_bool("uid_self", SI_UID(si) == sc(SYS_getuid));
  /* to ourselves even a code >= 0 is allowed */
  T_ret("self_user_code", queue(sc(SYS_getpid), RT1, SI_USER, 5));
  memset(si, 0, sizeof si);
  T_ret("wait2", twait(BIT(RT1), si, 0));
  T_val("code2", SI_CODE(si));
  drain();
}
static void rt_sigqueueinfo_other(void) {
  long pid = sp_child("pause", 0);
  T_ok("spawn", pid);
  ms_sleep(20);
  T_ret("user_code", queue(pid, SIGTERM, SI_USER, 0));
  T_ret("kernel_code", queue(pid, SIGTERM, 0x80, 0));
  T_ret("tkill_code", queue(pid, SIGTERM, SI_TKILL, 0));
  T_ret("queue_code", queue(pid, SIGTERM, SI_QUEUE, 7));
  int st = reap_within(pid, 2000);
  T_val("termsig", WIFSIGNALED(st) ? WTERMSIG(st) : -1);
}
static void rt_sigqueueinfo_errors(void) {
  unsigned char si[128];
  long gone = gone_pid();
  make_info(si, RT1, SI_QUEUE, 0);
  T_ret("missing", sc(SYS_rt_sigqueueinfo, gone, RT1, si));
  T_ret("signal_65", sc(SYS_rt_sigqueueinfo, sc(SYS_getpid), 65, si));
  T_ret("bad_pointer", sc(SYS_rt_sigqueueinfo, sc(SYS_getpid), RT1, SP_BADPTR));
  make_info(si, RT1, SI_QUEUE, 0);
  T_ret("init_not_ours", sc(SYS_rt_sigqueueinfo, 1, SIGTERM, si));
}
static void rt_tgsigqueueinfo_basic(void) {
  long pid = sc(SYS_getpid), tid = pid; /* one thread: its tid is the pid */
  block(BIT(RT2));
  unsigned char si[128];
  make_info(si, RT2, SI_QUEUE, 77);
  T_ret("queue", sc(SYS_rt_tgsigqueueinfo, pid, tid, RT2, si));
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(RT2), si, 0));
  T_val("signo", SI_SIGNO(si));
  T_val("code", SI_CODE(si));
  T_val("value", SI_VALUE(si));
  drain();
}
static void rt_tgsigqueueinfo_errors(void) {
  long pid = sc(SYS_getpid), tid = pid, gone = gone_pid();
  unsigned char si[128];
  make_info(si, RT2, SI_QUEUE, 0);
  T_ret("tgid_0", sc(SYS_rt_tgsigqueueinfo, 0, tid, RT2, si));
  T_ret("tid_0", sc(SYS_rt_tgsigqueueinfo, pid, 0, RT2, si));
  T_ret("missing_tid", sc(SYS_rt_tgsigqueueinfo, pid, gone, RT2, si));
  T_ret("signal_65", sc(SYS_rt_tgsigqueueinfo, pid, tid, 65, si));
  T_ret("bad_pointer", sc(SYS_rt_tgsigqueueinfo, pid, tid, RT2, SP_BADPTR));
  long child = sp_child("pause", 0);
  ms_sleep(20);
  make_info(si, SIGTERM, SI_USER, 0);
  T_ret("other_user_code", sc(SYS_rt_tgsigqueueinfo, child, child, SIGTERM, si));
  make_info(si, SIGTERM, SI_QUEUE, 0);
  T_ret("wrong_group", sc(SYS_rt_tgsigqueueinfo, pid, child, SIGTERM, si));
  sc(SYS_kill, child, SIGKILL);
  sp_reap(child, 0);
}

/* ---- rt_sigtimedwait ---- */
static void rt_sigtimedwait_pending(void) {
  block(BIT(SIGUSR1) | BIT(RT1));
  queue(sc(SYS_getpid), RT1, SI_QUEUE, 99);
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(SIGUSR1) | BIT(RT1), si, 100000000L));
  T_val("signo", SI_SIGNO(si));
  T_val("code", SI_CODE(si));
  T_val("value", SI_VALUE(si));
  T_bool("pid_self", SI_PID(si) == sc(SYS_getpid));
  T_bool("now_clear", (pending() & BIT(RT1)) == 0);
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  struct timespec zero = {0, 0};
  unsigned long long set = BIT(SIGUSR1);
  T_ret("null_info", sc(SYS_rt_sigtimedwait, &set, 0, &zero, 8));
  drain();
}
static void rt_sigtimedwait_timeout(void) {
  block(BIT(SIGUSR2));
  unsigned char si[128];
  double t0 = sp_now_ns(CLOCK_MONOTONIC);
  T_ret("short", twait(BIT(SIGUSR2), si, 20000000L));
  double dt = sp_now_ns(CLOCK_MONOTONIC) - t0;
  T_bool("waited_15ms", dt >= 15e6);
  T_bool("under_2s", dt < 2e9);
  T_ret("poll", twait(BIT(SIGUSR2), si, 0));
  T_ret("empty_set", twait(0, si, 10000000L));
  drain();
}
static void rt_sigtimedwait_errors(void) {
  unsigned long long set = BIT(SIGUSR2);
  unsigned char si[128];
  struct timespec bad = {0, 1000000000L}, neg = {-1, 0}, zero = {0, 0};
  T_ret("nsec_1e9", sc(SYS_rt_sigtimedwait, &set, si, &bad, 8));
  T_ret("negative", sc(SYS_rt_sigtimedwait, &set, si, &neg, 8));
  T_ret("sigsetsize_4", sc(SYS_rt_sigtimedwait, &set, si, &zero, 4));
  T_ret("bad_set", sc(SYS_rt_sigtimedwait, SP_BADPTR, si, &zero, 8));
  T_ret("bad_timeout", sc(SYS_rt_sigtimedwait, &set, si, SP_BADPTR, 8));
}
static void rt_sigtimedwait_unblocked(void) {
  /* a signal in the set that is not blocked still satisfies the wait when it is pending
   * only through the wait itself: here a timer while waiting, no handler runs */
  reset_h();
  install(SIGALRM, h_count, 0, 0);
  timer_ms(20);
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(SIGALRM), si, 1000000000L));
  T_val("code", SI_CODE(si));
  T_val("hits", hits);
}

/* ---- sigaltstack ---- */
static char altbuf[65536] __attribute__((aligned(16)));
static void sigaltstack_basic(void) {
  struct sp_stack ss, old;
  memset(&old, 0x5a, sizeof old);
  T_ret("query", sc(SYS_sigaltstack, 0, &old));
  T_val("initial_flags", old.flags);
  T_bool("initial_size_0", old.size == 0);
  ss.sp = altbuf; ss.size = sizeof altbuf; ss.flags = 0;
  T_ret("set", sc(SYS_sigaltstack, &ss, &old));
  T_val("old_flags", old.flags);
  memset(&old, 0, sizeof old);
  sc(SYS_sigaltstack, 0, &old);
  T_val("flags", old.flags);
  T_bool("sp_same", old.sp == (void *)altbuf);
  T_val("size", (long long)old.size);
  ss.flags = SS_DISABLE; ss.size = 0;
  T_ret("disable", sc(SYS_sigaltstack, &ss, 0));
  memset(&old, 0x5a, sizeof old);
  sc(SYS_sigaltstack, 0, &old);
  T_val("disabled_flags", old.flags);
  T_bool("disabled_size_0", old.size == 0);
}
static void sigaltstack_flags(void) {
  struct sp_stack ss, old;
  ss.sp = altbuf; ss.size = sizeof altbuf;
  ss.flags = SS_ONSTACK;
  T_ret("onstack_flag", sc(SYS_sigaltstack, &ss, 0));
  memset(&old, 0, sizeof old);
  sc(SYS_sigaltstack, 0, &old);
  T_val("onstack_reads", old.flags);
  ss.flags = (int)SS_AUTODISARM;
  T_ret("autodisarm", sc(SYS_sigaltstack, &ss, 0));
  memset(&old, 0, sizeof old);
  sc(SYS_sigaltstack, 0, &old);
  T_bool("autodisarm_kept", (old.flags & (int)SS_AUTODISARM) != 0);
  ss.flags = SS_DISABLE;
  sc(SYS_sigaltstack, &ss, 0);
}
static void sigaltstack_errors(void) {
  struct sp_stack ss;
  ss.sp = altbuf; ss.size = 1024; ss.flags = 0;
  T_ret("too_small", sc(SYS_sigaltstack, &ss, 0));
  ss.size = sizeof altbuf; ss.flags = 4;
  T_ret("bad_flags", sc(SYS_sigaltstack, &ss, 0));
  ss.flags = 0x100;
  T_ret("bad_flags2", sc(SYS_sigaltstack, &ss, 0));
  T_ret("bad_pointer", sc(SYS_sigaltstack, SP_BADPTR, 0));
  T_ret("bad_old_pointer", sc(SYS_sigaltstack, 0, SP_BADPTR));
  struct sp_stack old;
  memset(&old, 0, sizeof old);
  sc(SYS_sigaltstack, 0, &old);
  T_val("flags_unchanged", old.flags);
}
static long alt_set(const struct sp_stack *ss, struct sp_stack *old) {
#if SP_LIBC_ALTSTACK
  return sigaltstack((const stack_t *)(const void *)ss, (stack_t *)(void *)old) < 0 ? -errno : 0;
#else
  return sc(SYS_sigaltstack, ss, old);
#endif
}
static volatile int alt_in_range, alt_flags_inside, alt_libc_flags_inside;
static void h_alt(int s) {
  volatile char here = 0;
  alt_in_range = (char *)&here >= altbuf && (char *)&here < altbuf + sizeof altbuf;
  struct sp_stack q;
  memset(&q, 0, sizeof q);
  sc(SYS_sigaltstack, 0, &q);
  alt_flags_inside = q.flags;
  memset(&q, 0, sizeof q);
  alt_set(0, &q);
  alt_libc_flags_inside = q.flags;
  hits++;
}
static void alt_setup(void) {
  struct sp_stack ss = {altbuf, 0, sizeof altbuf};
  alt_set(&ss, 0);
  reset_h();
  alt_in_range = alt_flags_inside = alt_libc_flags_inside = -1;
}
static void alt_done(void) { struct sp_stack ss = {0, SS_DISABLE, 0}; alt_set(&ss, 0); }
static void sigaltstack_runs_on(void) {
  alt_setup();
  T_ret("install", install(SIGUSR1, h_alt, SA_ONSTACK, 0));
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("on_alt_stack", alt_in_range);
  T_val("flags_inside", alt_libc_flags_inside);
  install(SIGUSR2, h_alt, 0, 0);
  self_kill(SIGUSR2);
  T_val("without_onstack", alt_in_range);
  alt_done();
}
static void sigaltstack_flags_inside(void) {
  alt_setup();
  install(SIGUSR1, h_alt, SA_ONSTACK, 0);
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("raw_flags_inside", alt_flags_inside); /* the kernel's own answer, without the C library */
  struct sp_stack q;
  memset(&q, 0, sizeof q);
  sc(SYS_sigaltstack, 0, &q);
  T_val("flags_after", q.flags);
  alt_done();
}

/* ---- queueing and order (rt_sigtimedwait collects) ---- */
static void queue_rt_three(void) {
  block(BIT(RT1));
  long pid = sc(SYS_getpid);
  T_ret("q1", queue(pid, RT1, SI_QUEUE, 1));
  T_ret("q2", queue(pid, RT1, SI_QUEUE, 2));
  T_ret("q3", queue(pid, RT1, SI_QUEUE, 3));
  unsigned char si[128];
  char seq[64] = "";
  int n = 0;
  long r;
  while (n < 8 && (r = twait(BIT(RT1), si, 0)) == RT1) {
    n++;
    snprintf(seq + strlen(seq), sizeof seq - strlen(seq), "%s%d", n > 1 ? "," : "", SI_VALUE(si));
  }
  T_val("delivered", n);
  T_str("values", seq);
  T_ret("then", twait(BIT(RT1), si, 0));
  drain();
}
static void queue_rt_kill(void) {
  block(BIT(RT1));
  long pid = sc(SYS_getpid);
  sc(SYS_kill, pid, RT1);
  sc(SYS_kill, pid, RT1);
  unsigned char si[128];
  int n = 0;
  while (n < 8 && twait(BIT(RT1), si, 0) == RT1) n++;
  T_val("delivered", n);
  drain();
}
static void queue_standard_coalesce(void) {
  block(BIT(SIGUSR1));
  long pid = sc(SYS_getpid);
  T_ret("k1", sc(SYS_kill, pid, SIGUSR1));
  T_ret("k2", sc(SYS_kill, pid, SIGUSR1));
  T_ret("q3", queue(pid, SIGUSR1, SI_QUEUE, 3));
  unsigned char si[128];
  int n = 0;
  while (n < 8 && twait(BIT(SIGUSR1), si, 0) == SIGUSR1) n++;
  T_val("delivered", n);
  drain();
}
static void queue_order(void) {
  unsigned long long set = BIT(RT1) | BIT(RT2) | BIT(SIGUSR2);
  block(set);
  long pid = sc(SYS_getpid);
  queue(pid, RT2, SI_QUEUE, 0);
  queue(pid, RT1, SI_QUEUE, 0);
  sc(SYS_kill, pid, SIGUSR2);
  queue(pid, RT2, SI_QUEUE, 0);
  char seq[64] = "";
  long r;
  for (int i = 0; i < 6 && (r = twait(set, 0, 0)) > 0; i++)
    snprintf(seq + strlen(seq), sizeof seq - strlen(seq), "%s%ld", i ? "," : "", r);
  T_str("order", seq);
  drain();
}
/* ---- sa_flags ---- */
static void saf_siginfo(void) {
  reset_h();
  T_ret("install", install_info(RT1, h_info, 0));
  T_ret("queue", queue(sc(SYS_getpid), RT1, SI_QUEUE, 4321));
  deliver_point();
  T_val("hits", hits);
  T_val("signo", h_signo);
  T_val("code", h_code);
  T_val("value", h_value);
  T_val("pid_self", h_pid_self);
  T_val("uid_self", h_uid_self);
  reset_h();
  self_kill(RT1);
  T_val("kill_code", h_code);
  T_val("kill_pid_self", h_pid_self);
}
static void saf_ucontext(void) {
  reset_h();
  install_info(SIGUSR1, h_info, 0);
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("ucontext_non_null", h_uc_set);
}
static void saf_resethand(void) {
  reset_h();
  T_ret("install", install(SIGUSR1, h_mask, SA_RESETHAND, 0));
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("blocked_inside", h_blocked);
  struct sigaction o;
  memset(&o, 0, sizeof o);
  sigaction(SIGUSR1, 0, &o);
  T_bool("now_default", o.sa_handler == SIG_DFL);
  T_bool("resethand_flag_left", (o.sa_flags & SA_RESETHAND) != 0);
}
static void saf_nodefer(void) {
  reset_h();
  install(SIGUSR1, h_mask, SA_NODEFER, 0);
  self_kill(SIGUSR1);
  T_val("blocked_inside", h_blocked);
  reset_h();
  install(SIGUSR1, h_nest, SA_NODEFER, 0);
  T_ret("kill", self_kill(SIGUSR1));
  T_val("hits", hits);
  T_val("max_depth", maxdepth);
}
static void saf_defer(void) {
  reset_h();
  install(SIGUSR1, h_nest, 0, 0);
  T_ret("kill", self_kill(SIGUSR1));
  deliver_point();
  T_val("hits", hits);
  T_val("max_depth", maxdepth);
}
static void restart_read(int flags) {
  reset_h();
  int fds[2];
  long r = sc(SYS_pipe2, fds, 0);
  T_ret("pipe", r < 0 ? r : 0);
  if (r < 0) return;
  h_pw = fds[1];
  install(SIGALRM, h_write, flags, 0);
  timer_ms(20);
  char c = 0;
  T_ret("read", sc(SYS_read, fds[0], &c, 1));
  T_val("hits", hits);
  sc(SYS_fcntl, fds[0], F_SETFL, O_NONBLOCK);
  T_ret("read_again", sc(SYS_read, fds[0], &c, 1));
  h_pw = -1;
}
static void saf_eintr(void) { restart_read(0); }
static void saf_restart(void) { restart_read(SA_RESTART); }

/* ---- SIGCHLD while blocked (its default action is to ignore it) ---- */
static void sigchld_blocked(void) {
  block(BIT(SIGCHLD));
  long pid = sp_child("exit", "3");
  T_ok("spawn", pid);
  int seen = 0;
  for (int i = 0; i < 200 && !(seen = (pending() & BIT(SIGCHLD)) != 0); i++) ms_sleep(10);
  T_bool("pending", seen);
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("wait", twait(BIT(SIGCHLD), si, 0));
  T_val("code", SI_CODE(si));
  T_bool("pid_child", SI_PID(si) == pid);
  T_val("status", SI_VALUE(si));
  int st = 0;
  T_bool("child_exited", sc(SYS_wait4, pid, &st, WNOHANG, 0) == pid);
  T_val("exit_status", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
  drain();
  drain();
  drain();
}
static void sigchld_handler(void) {
  reset_h();
  install_info(SIGCHLD, h_info, 0);
  long pid = sp_child("exit", "4");
  T_ok("spawn", pid);
  int st = 0;
  sp_reap(pid, &st);
  deliver_point();
  T_val("hits", hits);
  T_val("code", h_code);
  T_val("status", h_value);
}

const struct tcase cases_signals[] = {
  {"rt_sigaction", "errors", rt_sigaction_errors},
  {"rt_sigaction", "raw_ignore", rt_sigaction_raw_ignore},
  {"rt_sigaction", "libc", rt_sigaction_libc},
  {"rt_sigaction", "ignore_discards", rt_sigaction_ignore_discards},
  {"rt_sigaction", "sa_mask", rt_sigaction_sa_mask},
  {"rt_sigprocmask", "basic", rt_sigprocmask_basic},
  {"rt_sigprocmask", "unblockable", rt_sigprocmask_unblockable},
  {"rt_sigprocmask", "errors", rt_sigprocmask_errors},
  {"rt_sigprocmask", "unblock_delivers", rt_sigprocmask_unblock_delivers},
  {"rt_sigpending", "basic", rt_sigpending_basic},
  {"rt_sigpending", "errors", rt_sigpending_errors},
  {"rt_sigpending", "delivered", rt_sigpending_unblocked_handler},
  {"rt_sigsuspend", "pending", rt_sigsuspend_pending},
  {"rt_sigsuspend", "timer", rt_sigsuspend_timer},
  {"rt_sigsuspend", "errors", rt_sigsuspend_errors},
  {"kill", "self", kill_self},
  {"kill", "errors", kill_errors},
  {"kill", "child", kill_child},
  {"kill", "group", kill_group},
  {"tgkill", "basic", tgkill_basic},
  {"tgkill", "errors", tgkill_errors},
  {"tkill", "basic", tkill_basic},
  {"tkill", "errors", tkill_errors},
  {"rt_sigqueueinfo", "self", rt_sigqueueinfo_self},
  {"rt_sigqueueinfo", "other", rt_sigqueueinfo_other},
  {"rt_sigqueueinfo", "errors", rt_sigqueueinfo_errors},
  {"rt_tgsigqueueinfo", "basic", rt_tgsigqueueinfo_basic},
  {"rt_tgsigqueueinfo", "errors", rt_tgsigqueueinfo_errors},
  {"rt_sigtimedwait", "pending", rt_sigtimedwait_pending},
  {"rt_sigtimedwait", "timeout", rt_sigtimedwait_timeout},
  {"rt_sigtimedwait", "errors", rt_sigtimedwait_errors},
  {"rt_sigtimedwait", "unblocked", rt_sigtimedwait_unblocked},
  {"sigaltstack", "basic", sigaltstack_basic},
  {"sigaltstack", "flags", sigaltstack_flags},
  {"sigaltstack", "errors", sigaltstack_errors},
  {"sigaltstack", "runs_on", sigaltstack_runs_on},
  {"sigaltstack_inside", "flags", sigaltstack_flags_inside},
  {"signal_queue", "rt_three", queue_rt_three},
  {"signal_queue", "rt_kill", queue_rt_kill},
  {"signal_queue", "standard_coalesce", queue_standard_coalesce},
  {"signal_queue", "order", queue_order},
  {"sa_flags", "siginfo", saf_siginfo},
  {"sa_flags", "resethand", saf_resethand},
  {"sa_flags", "nodefer", saf_nodefer},
  {"sa_flags", "defer", saf_defer},
  {"sa_flags", "eintr", saf_eintr},
  {"sa_flags", "restart", saf_restart},
  {"sa_siginfo_ucontext", "non_null", saf_ucontext},
  {"sigchld_blocked", "pending", sigchld_blocked},
  {"sigchld", "handler", sigchld_handler},
  {0, 0, 0},
};

/* ---- benchmarks ---- */
SP_BATCH static int b_block_empty(long n) {
  unsigned long long s = 0;
  for (long i = 0; i < n; i++) if (sc(SYS_rt_sigprocmask, SIG_BLOCK, &s, 0, 8)) return -1;
  return 0;
}
SP_BATCH static int b_pending(long n) {
  unsigned long long p;
  for (long i = 0; i < n; i++) if (sc(SYS_rt_sigpending, &p, 8)) return -1;
  return 0;
}
SP_BATCH static int b_kill0(long n) {
  long pid = sc(SYS_getpid);
  for (long i = 0; i < n; i++) if (sc(SYS_kill, pid, 0)) return -1;
  return 0;
}
static unsigned char b_si[128];
static int b_queue_setup(void) { block(BIT(RT1)); make_info(b_si, RT1, SI_QUEUE, 1); return 0; }
SP_BATCH static int b_queue_wait(long n) {
  long pid = sc(SYS_getpid);
  unsigned long long set = BIT(RT1);
  struct timespec zero = {0, 0};
  unsigned char si[128];
  for (long i = 0; i < n; i++) {
    if (sc(SYS_rt_sigqueueinfo, pid, RT1, b_si)) return -1;
    if (sc(SYS_rt_sigtimedwait, &set, si, &zero, 8) != RT1) return -1;
  }
  return 0;
}
static void b_queue_done(void) { setmask(0); }
SP_BATCH static int b_altstack(long n) {
  struct sp_stack q;
  for (long i = 0; i < n; i++) if (sc(SYS_sigaltstack, 0, &q)) return -1;
  return 0;
}
const struct tbench bench_signals[] = {
  {"rt_sigprocmask", "rt_sigprocmask BLOCK empty", 0, b_block_empty, 0},
  {"rt_sigpending", "rt_sigpending", 0, b_pending, 0},
  {"kill", "kill(self, 0)", 0, b_kill0, 0},
  {"rt_sigqueueinfo", "sigqueue self + sigtimedwait", b_queue_setup, b_queue_wait, b_queue_done},
  {"sigaltstack", "sigaltstack query", 0, b_altstack, 0},
  {0, 0, 0, 0, 0},
};
const struct tchild children_signals[] = {{0, 0}};
