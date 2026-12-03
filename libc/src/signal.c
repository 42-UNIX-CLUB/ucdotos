// SPDX-License-Identifier: GPL-2.0-or-later
/* Signals. The kernel keeps dispositions, the mask and pending signals. A handler runs at
 * a system call boundary: the kernel answers -ERESTARTSYS without waiting, the wrapper's
 * slow path (libc/src/syswait.c) calls __sig_hook, which is deliver() below once the
 * program has installed a handler. A loop that makes no system call never sees a signal. */
#include <signal.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>
#include <stdio.h>

extern int (*__sig_hook)(void);

/* The alternate signal stack, as the last successful sigaltstack() set it. The kernel keeps
 * it too (for fork and exec), but only the program knows its own stack pointer, so the
 * switch happens here: a handler with SA_ONSTACK gets its C stack (wasm's __stack_pointer)
 * on that memory. The engine's own call stack cannot move; it does not live in memory. */
static unsigned alt_sp, alt_size;
static int alt_flags, on_alt;

struct handler_call { struct sigtake *t; siginfo_t *si; ucontext_t *uc; };
static void call_handler(struct handler_call *c) {
  long sig = c->t->signo;
  if (c->t->flags & SA_SIGINFO) ((void (*)(int, siginfo_t *, void *))(unsigned long)c->t->handler)(sig, c->si, c->uc);
  else ((void (*)(int))(unsigned long)c->t->handler)(sig);
}
/* Call the handler with __stack_pointer at top. Its own frame (c and the rest) stays on the
 * old stack: the compiler addresses it through the frame pointer it saved on entry. */
static __attribute__((noinline)) void call_on_stack(unsigned top, struct handler_call *c) {
  unsigned old;
  __asm__ volatile("global.get __stack_pointer\n\tlocal.set %0" : "=r"(old));
  __asm__ volatile("local.get %0\n\tglobal.set __stack_pointer" : : "r"(top));
  call_handler(c);
  __asm__ volatile("local.get %0\n\tglobal.set __stack_pointer" : : "r"(old));
}

/* Take every signal the kernel has for us and run its handler. Returns 1 when the call that
 * brought us here must fail with EINTR: it was a blocking call a signal cut short, and a
 * handler without SA_RESTART ran (or the call is never restarted, as a sleep).
 * After a handler, the next sigtake also puts back the mask that handler found (or the one
 * it left in its ucontext's uc_sigmask, as Linux's sigreturn does): the next signal is then
 * chosen with that mask, at no extra call. Deliveries nest (the time slice can end inside a
 * handler); each keeps what it was told in its own locals. */
static int deliver(void) {
  struct sigtake t;
  unsigned long long restore = 0;
  int ran = 0, norestart = 0, interrupted = 0;
  double deadline = 0;
  unsigned left_uaddr = 0;
  long sig, flags = SIGTAKE_FIRST;
  while ((sig = __syscall3(SYS_sigtake, &t, ran ? &restore : 0, flags)) > 0 || (sig == 0 && flags)) {
    if (flags) { interrupted = (int)t.interrupted; deadline = sig > 0 ? t.deadline : 0; left_uaddr = sig > 0 ? t.left_uaddr : 0; flags = 0; }
    if (sig == 0) break;
    siginfo_t si;
    ucontext_t uc;
    struct handler_call c = {&t, &si, &uc};
    if (t.flags & SA_SIGINFO) {
      memset(&si, 0, sizeof si);
      si.si_signo = sig; si.si_code = t.code;
      si._sifields._pad[0] = t.pid; si._sifields._pad[1] = (int)t.uid; si._sifields._pad[2] = t.status;
      memset(&uc, 0, sizeof uc);
      uc.uc_sigmask = t.oldmask;
      uc.uc_stack.ss_sp = (void *)(unsigned long)alt_sp; uc.uc_stack.ss_size = alt_size;
      uc.uc_stack.ss_flags = alt_size ? (on_alt ? SS_ONSTACK : 0) : SS_DISABLE;
    }
    if ((t.flags & SA_ONSTACK) && alt_size && !on_alt) {
      int disarm = alt_flags & SS_AUTODISARM;
      unsigned sp = alt_sp, size = alt_size;
      on_alt = 1;
      if (disarm) alt_size = 0; /* SS_AUTODISARM: off until this handler returns */
      call_on_stack((sp + size) & ~15u, &c);
      if (disarm) alt_size = size;
      on_alt = 0;
    } else call_handler(&c);
    if (!(t.flags & SA_RESTART)) norestart = 1;
    restore = (t.flags & SA_SIGINFO) ? uc.uc_sigmask : t.oldmask;
    ran = 1;
  }
  if (ran && sig < 0) __syscall4(SYS_rt_sigprocmask, SIG_SETMASK, &restore, 0, 8); /* the kernel could not take it */
  int eintr = ran && (interrupted & 1) && ((interrupted & 2) || norestart);
  t.deadline = deadline; t.left_uaddr = left_uaddr;
  if (eintr) __syscall3(SYS_sigtake, &t, 0, SIGTAKE_EINTR);
  else if (deadline != 0 || left_uaddr) __syscall3(SYS_sigtake, &t, 0, SIGTAKE_RESUME);
  return eintr;
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *old) {
  struct k_sigaction k, ko;
  if (act) {
    memset(&k, 0, sizeof k);
    k.handler = (u32)(unsigned long)act->sa_handler;
    k.flags = act->sa_flags;
    k.mask = act->sa_mask;
    if (k.handler > 1) __sig_hook = deliver;
  }
  long r = __syscall4(SYS_rt_sigaction, sig, act ? &k : 0, old ? &ko : 0, 8);
  if (r < 0) return __sysret(r);
  if (old) {
    memset(old, 0, sizeof *old);
    old->sa_handler = (sighandler_t)(unsigned long)ko.handler;
    old->sa_flags = ko.flags;
    old->sa_mask = ko.mask;
  }
  return 0;
}
/* BSD semantics, as glibc: the handler stays installed and interrupted calls restart */
sighandler_t signal(int sig, sighandler_t h) {
  struct sigaction sa, old;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = h;
  sa.sa_flags = SA_RESTART;
  if (sigaction(sig, &sa, &old) < 0) return SIG_ERR;
  return old.sa_handler;
}
int kill(pid_t pid, int sig) {
  long r = __syscall2(SYS_kill, pid, sig);
  if (__sig_hook) deliver(); /* a signal sent to ourselves runs before kill returns */
  return __sysret(r);
}
int killpg(pid_t pg, int sig) {
  if (pg <= 1) { errno = EINVAL; return -1; }
  return kill(-pg, sig);
}
int raise(int sig) { return kill(getpid(), sig); }
int sigemptyset(sigset_t *s) { *s = 0; return 0; }
int sigfillset(sigset_t *s) { *s = ~0ull; return 0; }
static int bad_sig(int n) { if (n <= 0 || n >= NSIG) { errno = EINVAL; return 1; } return 0; }
int sigaddset(sigset_t *s, int n) { if (bad_sig(n)) return -1; *s |= 1ull << (n - 1); return 0; }
int sigdelset(sigset_t *s, int n) { if (bad_sig(n)) return -1; *s &= ~(1ull << (n - 1)); return 0; }
int sigismember(const sigset_t *s, int n) { if (bad_sig(n)) return -1; return (*s >> (n - 1)) & 1; }
int sigprocmask(int how, const sigset_t *set, sigset_t *old) {
  long r = __syscall4(SYS_rt_sigprocmask, how, set, old, 8);
  if (r < 0) return __sysret(r);
  if (__sig_hook) deliver(); /* a signal just unblocked runs before this returns */
  return 0;
}
int sigpending(sigset_t *s) { return __sysret(__syscall2(SYS_rt_sigpending, s, 8)); }
int sigsuspend(const sigset_t *s) { return __sysret(__syscall2(SYS_rt_sigsuspend, s, 8)); }
int pause(void) {
  sigset_t cur;
  if (__syscall4(SYS_rt_sigprocmask, SIG_BLOCK, 0, &cur, 8) < 0) return -1;
  return sigsuspend(&cur);
}
int siginterrupt(int sig, int flag) {
  struct sigaction sa;
  if (sigaction(sig, 0, &sa) < 0) return -1;
  if (flag) sa.sa_flags &= ~SA_RESTART; else sa.sa_flags |= SA_RESTART;
  return sigaction(sig, &sa, 0);
}

/* ITIMER_REAL only */
int getitimer(int which, struct itimerval *v) {
  struct k_itimerval k;
  long r = __syscall2(SYS_getitimer, which, &k);
  if (r < 0) return __sysret(r);
  v->it_interval.tv_sec = k.interval_sec; v->it_interval.tv_usec = k.interval_usec;
  v->it_value.tv_sec = k.value_sec; v->it_value.tv_usec = k.value_usec;
  return 0;
}
int setitimer(int which, const struct itimerval *v, struct itimerval *old) {
  struct k_itimerval k, ko;
  k.interval_sec = v->it_interval.tv_sec; k.interval_usec = v->it_interval.tv_usec;
  k.value_sec = v->it_value.tv_sec; k.value_usec = v->it_value.tv_usec;
  long r = __syscall3(SYS_setitimer, which, &k, old ? &ko : 0);
  if (r < 0) return __sysret(r);
  if (old) {
    old->it_interval.tv_sec = ko.interval_sec; old->it_interval.tv_usec = ko.interval_usec;
    old->it_value.tv_sec = ko.value_sec; old->it_value.tv_usec = ko.value_usec;
  }
  return 0;
}
unsigned alarm(unsigned s) {
  struct itimerval v = {{0, 0}, {(long)s, 0}}, old;
  if (setitimer(ITIMER_REAL, &v, &old) < 0) return 0;
  return old.it_value.tv_sec + (old.it_value.tv_usec >= 500000 || (!old.it_value.tv_sec && old.it_value.tv_usec));
}

/* ---- waiting for signals, queued signals ---- */
int sigtimedwait(const sigset_t *set, siginfo_t *info, const struct timespec *ts) {
  return __sysret(__syscall4(SYS_rt_sigtimedwait, set, info, ts, 8));
}
int sigwaitinfo(const sigset_t *set, siginfo_t *info) { return sigtimedwait(set, info, 0); }
/* POSIX: returns an error number, never EINTR */
int sigwait(const sigset_t *set, int *sig) {
  long r;
  while ((r = __syscall4(SYS_rt_sigtimedwait, set, 0, 0, 8)) == -EINTR) {}
  if (r < 0) return (int)-r;
  *sig = (int)r;
  return 0;
}
int sigqueue(pid_t pid, int sig, union sigval v) {
  siginfo_t si;
  memset(&si, 0, sizeof si);
  si.si_signo = sig; si.si_code = SI_QUEUE;
  si.si_pid = getpid(); si.si_uid = getuid(); si.si_value = v;
  long r = __syscall3(SYS_rt_sigqueueinfo, pid, sig, &si);
  if (__sig_hook) deliver(); /* sent to ourselves: the handler runs before this returns */
  return __sysret(r);
}
int sigaltstack(const stack_t *ss, stack_t *old) {
  if (ss && on_alt) { errno = EPERM; return -1; }
  struct k_stack k, ko;
  if (ss) { k.sp = (unsigned)(unsigned long)ss->ss_sp; k.flags = ss->ss_flags; k.size = ss->ss_size; }
  long r = __syscall2(SYS_sigaltstack, ss ? &k : 0, old ? &ko : 0);
  if (r < 0) return __sysret(r);
  if (old) {
    old->ss_sp = (void *)(unsigned long)ko.sp; old->ss_size = ko.size;
    old->ss_flags = on_alt ? SS_ONSTACK : ko.flags;
  }
  if (ss) {
    int off = (ss->ss_flags & ~(int)SS_AUTODISARM) == SS_DISABLE;
    alt_sp = off ? 0 : k.sp; alt_size = off ? 0 : k.size; alt_flags = off ? 0 : ss->ss_flags;
  }
  return 0;
}

/* ---- the rest of POSIX's list ---- */
void psignal(int sig, const char *s) {
  if (s && *s) fprintf(stderr, "%s: %s\n", s, strsignal(sig));
  else fprintf(stderr, "%s\n", strsignal(sig));
}
/* as glibc: the signal, then how it came: who sent it, or the child's status */
void psiginfo(const siginfo_t *si, const char *s) {
  char how[96];
  int c = si->si_code;
  if (si->si_signo == SIGCHLD && c > 0) snprintf(how, sizeof how, " (%s, pid %d, status %d)", c == CLD_EXITED ? "exited" : c == CLD_KILLED ? "killed" : c == CLD_DUMPED ? "dumped" : c == CLD_STOPPED ? "stopped" : c == CLD_CONTINUED ? "continued" : "child", si->si_pid, si->si_status);
  else if (c <= 0) snprintf(how, sizeof how, " (%s from pid %d, uid %u)", c == SI_QUEUE ? "sigqueue" : c == SI_TKILL ? "tkill" : c == SI_TIMER ? "timer" : c == SI_MESGQ ? "message queue" : c == SI_ASYNCIO ? "asynchronous I/O" : c == SI_SIGIO ? "SIGIO" : "kill", si->si_pid, si->si_uid);
  else snprintf(how, sizeof how, " (sent by the kernel)");
  if (s && *s) fprintf(stderr, "%s: %s%s\n", s, strsignal(si->si_signo), how);
  else fprintf(stderr, "%s%s\n", strsignal(si->si_signo), how);
}
static int mask1(int how, int sig) {
  sigset_t s = 0;
  if (sigaddset(&s, sig) < 0) return -1;
  return sigprocmask(how, &s, 0);
}
int sighold(int sig) { return mask1(SIG_BLOCK, sig); }
int sigrelse(int sig) { return mask1(SIG_UNBLOCK, sig); }
int sigignore(int sig) { return signal(sig, SIG_IGN) == SIG_ERR ? -1 : 0; }
int sigpause(int sig) { /* XSI: wait with sig taken out of the mask */
  sigset_t s;
  if (sigprocmask(SIG_BLOCK, 0, &s) < 0 || sigdelset(&s, sig) < 0) return -1;
  return sigsuspend(&s);
}
int sigisemptyset(const sigset_t *s) { return *s == 0; }
int sigandset(sigset_t *d, const sigset_t *a, const sigset_t *b) { *d = *a & *b; return 0; }
int sigorset(sigset_t *d, const sigset_t *a, const sigset_t *b) { *d = *a | *b; return 0; }
