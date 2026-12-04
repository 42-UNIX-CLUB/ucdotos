// SPDX-License-Identifier: GPL-2.0-or-later
/* Signals. Nothing can interrupt running WebAssembly, so a signal reaches a program only
 * when it enters the kernel:
 *  - Default actions (terminate, stop, continue, ignore) happen in the kernel, at once,
 *    when the signal is sent, unless the signal is blocked.
 *  - A signal with a handler is made pending and the target is "kicked": its system call
 *    counter is moved so that its next call takes the out-of-line slice check, which
 *    sees the kick (sig_kicked). The hot path of syscall_pid is unchanged.
 *  - Delivery: the kicked call (or a blocking call, from block()) returns -ERESTARTSYS
 *    with "do not wait". The libc's wrapper then asks for the signal with SYS_sigtake,
 *    calls the handler on the program's own stack, restores the mask and makes the call
 *    again. A call that was blocked when the signal came then fails with EINTR, unless
 *    every handler that ran had SA_RESTART (and the call is not a sleep). */
#include "kernel.h"

#define BIT(s) (1ull << ((s) - 1))
#define UNBLOCKABLE (BIT(SIGKILL) | BIT(SIGSTOP))
#define STOPSIGS (BIT(SIGSTOP) | BIT(SIGTSTP) | BIT(SIGTTIN) | BIT(SIGTTOU))
/* default action "ignore": SIGCHLD, SIGCONT, SIGURG (23), SIGWINCH */
#define DFL_IGNORE (BIT(SIGCHLD) | BIT(SIGCONT) | BIT(23) | BIT(SIGWINCH))

static u64 handled(struct proc *p) { /* signals that have a handler */
  u64 m = 0;
  for (int s = 1; s < 65; s++) if (p->sa[s].handler > 1) m |= BIT(s);
  return m;
}
/* signals a handler should run for now; one rt_sigtimedwait is waiting for is not one of them */
static u64 deliverable(struct proc *p) {
  u64 d = p->sig_pending & ~p->sig_blocked & ~p->sigwait_set;
  return d ? d & handled(p) : 0; /* most calls that block have nothing pending: skip the scan */
}

/* ---- pending signals and their siginfo ----
 * A standard signal (1 to 31) is not queued: while one is pending, another of the same
 * number is dropped and the first one's siginfo is kept, in sig_info[]. A real-time signal
 * (32 to 64) is queued: each send takes one small block of the kernel heap, charged to the
 * real uid of the receiver, as Linux's RLIMIT_SIGPENDING: one user may have at most
 * SIGQ_USER of them pending, in all its processes, and cannot use up anyone else's.
 * Delivery order: the lowest signal number first; entries of one number in the order sent. */
struct sigq { struct sigq *next; u32 uid; u8 sig; struct ksig info; };
static struct { u32 uid, n; } uq[NPROC]; /* queued entries per uid; at most NPROC uids can hold any */

static u32 *uq_count(u32 uid, int add) {
  int free_slot = -1;
  for (int i = 0; i < NPROC; i++) {
    if (uq[i].n && uq[i].uid == uid) return &uq[i].n;
    if (!uq[i].n && free_slot < 0) free_slot = i;
  }
  if (!add || free_slot < 0) return NULL;
  uq[free_slot].uid = uid;
  return &uq[free_slot].n;
}
static void sigq_free(struct sigq *q) {
  u32 *n = uq_count(q->uid, 0);
  if (n && *n) (*n)--;
  kfree(q);
}
static int sigq_has(struct proc *p, int sig) {
  for (struct sigq *q = p->sigq_head; q; q = q->next) if (q->sig == sig) return 1;
  return 0;
}
/* make sig pending with this siginfo; -EAGAIN when a real-time signal finds no room */
static int enqueue(struct proc *p, int sig, const struct ksig *info) {
  if (sig < SIGRT_FIRST) {
    if (!(p->sig_pending & BIT(sig))) p->sig_info[sig - 1] = *info;
    p->sig_pending |= BIT(sig);
    return 0;
  }
  u32 uid = fscred[p->pid].uid, *n = uq_count(uid, 1);
  struct sigq *q = n && *n < SIGQ_USER ? kmalloc(sizeof *q) : NULL;
  if (!q) {
    /* As Linux: kill() of a real-time signal still makes it pending, without its own
     * siginfo (the receiver sees SI_USER from pid 0); sigqueue and the kernel get EAGAIN. */
    if (info->code != SI_USER) return -EAGAIN;
    p->sig_pending |= BIT(sig);
    return 0;
  }
  (*n)++;
  q->next = NULL; q->uid = uid; q->sig = (u8)sig; q->info = *info;
  if (p->sigq_tail) p->sigq_tail->next = q; else p->sigq_head = q;
  p->sigq_tail = q;
  p->sig_pending |= BIT(sig);
  return 0;
}
/* Called with each signal of code SI_TIMER as it is taken (by a handler's delivery,
 * sigtimedwait or signalfd): POSIX timers set si_overrun and re-arm there (kernel/time.c). */
void (*sig_on_dequeue)(struct proc *p, int sig, struct ksig *info);
static void dequeue_raw(struct proc *p, int sig, struct ksig *out);
static void dequeue(struct proc *p, int sig, struct ksig *out) {
  dequeue_raw(p, sig, out);
  if (sig_on_dequeue && out->code == SI_TIMER) sig_on_dequeue(p, sig, out);
}
/* take one pending sig and its siginfo */
static void dequeue_raw(struct proc *p, int sig, struct ksig *out) {
  if (sig < SIGRT_FIRST) { *out = p->sig_info[sig - 1]; p->sig_pending &= ~BIT(sig); return; }
  for (struct sigq *prev = NULL, *q = p->sigq_head; q; prev = q, q = q->next) {
    if (q->sig != sig) continue;
    *out = q->info;
    if (prev) prev->next = q->next; else p->sigq_head = q->next;
    if (p->sigq_tail == q) p->sigq_tail = prev;
    sigq_free(q);
    if (!sigq_has(p, sig)) p->sig_pending &= ~BIT(sig);
    return;
  }
  memset(out, 0, sizeof *out); /* pending without an entry (the user's quota was full) */
  p->sig_pending &= ~BIT(sig);
}
/* drop every pending instance of the signals in m */
static void discard(struct proc *p, u64 m) {
  m &= p->sig_pending;
  p->sig_pending &= ~m;
  if (!(m >> (SIGRT_FIRST - 1))) return; /* no real-time signal among them */
  struct sigq *prev = NULL, *q = p->sigq_head;
  while (q) {
    struct sigq *next = q->next;
    if (m & BIT(q->sig)) {
      if (prev) prev->next = next; else p->sigq_head = next;
      if (p->sigq_tail == q) p->sigq_tail = prev;
      sigq_free(q);
    } else prev = q;
    q = next;
  }
}
static void after_unblock(struct proc *p);
/* Hooks of other areas, called at the delivery steps below. Pointers, set by each area at
 * kernel start, so that this file builds and runs whether or not those areas are merged. */
void (*sig_hook_interrupted)(struct proc *p); /* kernel/time.c: a handler is about to cut a sleep */
void (*sig_hook_eintr[2])(struct proc *p);    /* kernel/time.c (rem), kernel/ipc.c: the call ends with EINTR */
/* for signalfd (kernel/lnxfd.c) and others that take signals without a handler */
int sig_dequeue(struct proc *p, u64 mask, struct k_siginfo *out) {
  u64 ready = p->sig_pending & mask;
  if (!ready) return 0;
  int sig = __builtin_ctzll(ready) + 1; /* lowest first: standard signals before real-time ones */
  struct ksig k;
  dequeue(p, sig, &k);
  memset(out, 0, sizeof *out);
  out->signo = sig; out->code = k.code; out->w[0] = k.w[0]; out->w[1] = k.w[1]; out->w[2] = k.w[2];
  return sig;
}
u64 sig_pending_set(struct proc *p) { return p->sig_pending; } /* a queued real-time signal keeps its bit while any is queued */

/* A call that waits with a temporary signal mask, as sigsuspend, ppoll and pselect6 do. On
 * its first entry: the mask is swapped (a retry keeps it). On a normal return: the old mask
 * comes back. When a handler ends the call with EINTR, deliver()'s SIGTAKE_EINTR puts the
 * old mask back after the handlers, as Linux does. */
long sig_mask_begin(u64 set) {
  struct proc *p = cur;
  if (p->in_sigsuspend) return 0;
  p->sig_saved_mask = p->sig_blocked;
  p->sig_blocked = set & ~UNBLOCKABLE;
  p->in_sigsuspend = 1;
  after_unblock(p);
  return p->state == P_RUN ? 0 : -ERESTARTSYS;
}
void sig_mask_end(void) {
  struct proc *p = cur;
  if (!p->in_sigsuspend) return;
  p->sig_blocked = p->sig_saved_mask;
  p->in_sigsuspend = 0;
  if (deliverable(p)) sig_kick(p); /* one the old mask lets through runs at the next call */
}
void sig_left_write(u32 uts, double deadline) {
  if (!uts) return;
  double left = deadline > 0 ? deadline - host_now() : 0;
  if (left < 0) left = 0;
  struct timespec ts;
  ts.tv_sec = (s64)(left / 1000.0);
  ts.tv_nsec = (long)((left - (double)ts.tv_sec * 1000.0) * 1e6);
  copy_to_user(uts, &ts, sizeof ts);
}

void sig_flush(struct proc *p) { discard(p, ~0ull); p->sigwait_set = 0; }

void sig_kick(struct proc *p) {
  if (p->sig_kick) return;
  p->sig_kick = 1;
  u32 add = 255 - (u32)(p->nsys & 255); /* the next ++nsys has low byte 0: the slow check runs */
  p->nsys += add;
  p->kick_skew += add;
}

static void notify_parent(struct proc *c, int code, int status) {
  struct proc *par = c->ppid > 0 ? &procs[c->ppid] : NULL;
  if (!par || par->state != P_RUN) return;
  wq_wake(&par->child_wq);
  if (!(par->sa[SIGCHLD].flags & SA_NOCLDSTOP)) sig_send(par, SIGCHLD, code, c->pid, status);
}
static void stop(struct proc *p, int sig) {
  if (p->stopped) return;
  p->stopped = 1; p->stop_sig = sig; p->wait_report = 1;
  sig_kick(p);              /* it parks at its next system call */
  host_wake(p->pid);        /* a parked one retries its call and parks again, stopped */
  notify_parent(p, 5 /* CLD_STOPPED */, sig);
}
static void cont(struct proc *p) {
  p->sig_pending &= ~STOPSIGS;
  if (!p->stopped) return;
  p->stopped = 0; p->wait_report = 2;
  host_wake(p->pid);
  notify_parent(p, 6 /* CLD_CONTINUED */, SIGCONT);
}
/* the default action of an unblocked signal with no handler */
static void apply_default(struct proc *p, int sig) {
  p->sig_pending &= ~BIT(sig);
  if (BIT(sig) & DFL_IGNORE) return;
  if (BIT(sig) & STOPSIGS) { stop(p, sig); return; }
  proc_exit(p, 256 + sig);
  host_wake(p->pid); /* let its suspended stack unwind */
}

/* Send sig with this siginfo. As Linux: a blocked signal is kept pending even when its
 * action is to ignore it (sigwait, sigtimedwait and signalfd rely on that); an unblocked
 * ignored one is dropped; an unblocked one with the default action acts at once. */
int sig_send_info(struct proc *p, int sig, const struct ksig *info) {
  if (sig <= 0 || sig > 64 || p->state != P_RUN) return 0;
  if (sig == SIGKILL) { proc_exit(p, 256 + SIGKILL); host_wake(p->pid); return 0; }
  if (sig == SIGCONT) cont(p);
  if (BIT(sig) & STOPSIGS) discard(p, BIT(SIGCONT));
  u32 h = p->sa[sig].handler;
  int blocked = (p->sig_blocked & BIT(sig)) && !(BIT(sig) & UNBLOCKABLE);
  if (!blocked) {
    if (h == 1 && sig != SIGSTOP) return 0;                 /* ignored */
    if (h == 0 && (BIT(sig) & DFL_IGNORE)) return 0;        /* ignored by default */
    if (h == 0 || sig == SIGSTOP) { apply_default(p, sig); return 0; }
  }
  int r = enqueue(p, sig, info);
  if (r) return r;
  if (p->sigwait_set & BIT(sig)) { host_wake(p->pid); return 0; } /* rt_sigtimedwait takes it */
  if (blocked) return 0;
  if (p->sleeping && !p->stopped) { /* it is parked in a blocking call: that call is interrupted */
    p->blk_signal = 1 | (p->blk_norestart << 1);
    host_wake(p->pid);
  }
  sig_kick(p);
  return 0;
}
/* code, from_pid and status go to siginfo: code is Linux's si_code (0 kill, 0x80 kernel, CLD_* for
 * SIGCHLD); si_uid is the real uid of from_pid (the sender, or the child for SIGCHLD) */
void sig_send(struct proc *p, int sig, int code, int from_pid, int status) {
  struct ksig k;
  k.code = code;
  k.w[0] = (u32)from_pid;
  k.w[1] = from_pid > 0 && from_pid < NPROC ? fscred[from_pid].uid : 0;
  k.w[2] = (u32)status;
  sig_send_info(p, sig, &k);
}

/* At a system call entry, when the process was kicked. Returns 1 when the call must not
 * run now and syscall_pid returns cur->kick_ret instead. */
int sig_kicked(long nr) {
  struct proc *p = cur;
  p->sig_kick = 0;
  p->nsys -= p->kick_skew;
  p->kick_skew = 0;
  /* the libc's own delivery call is never intercepted: the kick waits for the next call */
  if (nr == SYS_sigtake) { sig_kick(p); return 0; }
  if (p->stopped) {
    sig_kick(p); /* check again when it is woken */
    p->nsys--;
    block_raw(-1);
    p->kick_ret = -ERESTARTSYS;
    return 1;
  }
  if (deliverable(p)) {
    p->sigwait_set = 0; /* an rt_sigtimedwait being retried is interrupted: it ends with EINTR */
    p->nsys--; /* the call is made again after the handlers */
    if (p->blk_signal) { p->in_delivery = p->blk_signal; p->blk_signal = 0; }
    p->block_ms = -2; /* the host returns at once: no waiting */
    p->kick_ret = -ERESTARTSYS;
    return 1;
  }
  return 0;
}

/* From block(), block_nr(): the calling process is about to wait. A signal with a handler
 * that can be delivered interrupts the wait instead. */
long sig_interrupt(int norestart) {
  struct proc *p = cur;
  if (p->alarm_at) alarm_check(host_now());
  if (p->state != P_RUN) return -ERESTARTSYS; /* the alarm killed it */
  p->blk_norestart = (u8)norestart;
  if (!deliverable(p)) return 0;
  p->sigwait_set = 0;
  p->in_delivery = 1 | (norestart << 1);
  p->blk_signal = 0;
  p->block_ms = -2;
  p->sleeping = 0;
  return -ERESTARTSYS;
}

/* SYS_sigtake(struct sigtake *, u64 *restore, flags): the libc's side of delivery
 * (libc/src/signal.c, deliver()).
 *  - restore, if not 0, is the mask the handler that just returned had found: it is put
 *    back first, as Linux's sigreturn does, so the next signal is chosen with that mask,
 *    in the same call.
 *  - SIGTAKE_FIRST (the first call of one delivery): t.interrupted reports whether the call
 *    that brought the libc here was a blocking call cut short by a signal (bit 0), one that
 *    is never restarted (bit 1), and the kernel forgets it. The libc keeps it for that
 *    delivery only, so a delivery nested inside a handler (the time slice ended in it)
 *    cannot take the outer call's EINTR.
 *    When a handler is about to run, t.deadline also takes the call's deadline
 *    (sleep_until), so a timed call inside the handler cannot use it or clear it.
 *  - SIGTAKE_EINTR (the last call, when the libc decided the call fails with EINTR): end
 *    that call: no deadline is left, sigsuspend's mask is put back. t.deadline carries the
 *    call's deadline again, for a call that reports the time it had left.
 *  - SIGTAKE_RESUME (the last call, when the call restarts and had a deadline): it gets
 *    t.deadline back.
 * Returns the next signal to run a handler for, or 0 when there is none. */
static long sys_sigtake(u32 uout, u32 umask, u32 flags) {
  struct proc *p = cur;
  if (flags & SIGTAKE_RESUME) { /* handlers ran and the call restarts: its deadline comes back */
    struct sigtake r;
    if (copy_from_user(&r, uout, sizeof r)) return -EFAULT;
    p->sleep_until = r.deadline;
    p->left_uaddr = r.left_uaddr;
    return 0;
  }
  if (flags & SIGTAKE_EINTR) {
    struct sigtake r;
    if (copy_from_user(&r, uout, sizeof r)) return -EFAULT;
    if (r.left_uaddr && r.deadline > 0) sig_left_write(r.left_uaddr, r.deadline); /* ppoll's timeout, nanosleep's rem */
    p->sleep_until = 0; p->left_uaddr = 0;
    for (int i = 0; i < 2; i++) if (sig_hook_eintr[i]) sig_hook_eintr[i](p);
    if (p->in_sigsuspend) { p->sig_blocked = p->sig_saved_mask; p->in_sigsuspend = 0; after_unblock(p); }
    return p->state == P_RUN ? 0 : -ERESTARTSYS;
  }
  if (umask) {
    u64 m;
    if (copy_from_user(&m, umask, 8)) return -EFAULT;
    p->sig_blocked = m & ~UNBLOCKABLE;
    after_unblock(p); /* default actions of signals unblocked now */
    if (p->state != P_RUN) return -ERESTARTSYS;
  }
  struct sigtake t;
  memset(&t, 0, sizeof t);
  if (!user_ok(uout, sizeof t)) return -EFAULT; /* check first: nothing below can be undone */
  if (flags & SIGTAKE_FIRST) {
    /* woken from a blocking call by the signal, the libc takes it before retrying that call */
    t.interrupted = p->blk_signal ? p->blk_signal : p->in_delivery;
    if (p->in_sigsuspend) t.interrupted = 3; /* any handler ends a sigsuspend */
    p->blk_signal = 0; p->in_delivery = 0;
  }
  u64 d = deliverable(p);
  if (!d) return (flags & SIGTAKE_FIRST) && copy_to_user(uout, &t, sizeof t) ? -EFAULT : 0;
  if (flags & SIGTAKE_FIRST) {
    /* One deadline per process (sleep_until) would be taken over by a timed call inside
     * the handler. The libc holds it while handlers run and gives it back (SIGTAKE_RESUME). */
    t.deadline = p->sleep_until; t.left_uaddr = p->left_uaddr;
    p->sleep_until = 0; p->left_uaddr = 0;
    if (sig_hook_interrupted) sig_hook_interrupted(p);
  }
  int sig = __builtin_ctzll(d) + 1;
  struct k_sigaction *a = &p->sa[sig];
  t.handler = a->handler; t.flags = a->flags; t.oldmask = p->sig_blocked;
  t.signo = sig;
  struct ksig k;
  dequeue(p, sig, &k);
  t.code = k.code; t.pid = (s32)k.w[0]; t.uid = k.w[1]; t.status = (s32)k.w[2];
  if (copy_to_user(uout, &t, sizeof t)) return -EFAULT;
  p->sig_blocked |= a->mask & ~UNBLOCKABLE;
  if (!(a->flags & SA_NODEFER)) p->sig_blocked |= BIT(sig);
  if (a->flags & SA_RESETHAND) { a->handler = 0; a->flags &= ~SA_SIGINFO; }
  return sig;
}

/* May the caller signal q? Linux's rule: root may signal anyone; otherwise the caller's real
 * or effective uid must be the target's real or saved uid; SIGCONT within one session is
 * always allowed. Only with permission enforcement on (vfs_enforce 2). */
static int may_signal(struct proc *q, int sig) {
  if (vfs_enforce < 2) return 1;
  struct fscred *me = &fscred[cur->pid], *t = &fscred[q->pid];
  if (me->euid == 0) return 1;
  if (me->euid == t->uid || me->euid == t->suid || me->uid == t->uid || me->uid == t->suid) return 1;
  return sig == SIGCONT && q->sid == cur->sid;
}
/* kill(2): pid > 0 one process, 0 the caller's group, -1 everyone but init and the caller,
 * < -1 the group -pid. */
long sys_kill2(int pid, int sig) {
  if (sig < 0 || sig > 64) return -EINVAL;
  int me = cur->pid, found = 0, allowed = 0;
  if (pid > 0) {
    if (pid >= NPROC || procs[pid].state != P_RUN) return -ESRCH;
    if (!may_signal(&procs[pid], sig)) return -EPERM;
    if (sig) sig_send(&procs[pid], sig, 0, me, 0);
    return cur->state == P_RUN ? 0 : -ERESTARTSYS; /* it killed itself */
  }
  int grp = pid == 0 ? cur->pgid : -pid;
  for (int i = 1; i < NPROC; i++) {
    struct proc *q = &procs[i];
    if (q->state != P_RUN) continue;
    if (pid == -1 ? (i == 1 || i == me) : q->pgid != grp) continue;
    found = 1;
    if (!may_signal(q, sig)) continue;
    allowed = 1;
    if (sig && i != me) sig_send(q, sig, 0, me, 0);
  }
  if (sig && pid != -1 && cur->state == P_RUN && cur->pgid == grp) sig_send(cur, sig, 0, me, 0); /* the caller last */
  if (!found) return -ESRCH;
  if (!allowed && !(pid != -1 && cur->pgid == grp)) return -EPERM;
  return cur->state == P_RUN ? 0 : -ERESTARTSYS;
}

long sig_pipe(void) {
  sig_send(cur, SIGPIPE, 0x80, cur->pid, 0);
  return cur->state == P_RUN ? -EPIPE : -ERESTARTSYS;
}

/* A child became a zombie: SIGCHLD to its parent (called by proc_exit). */
void sig_child_exited(struct proc *c) {
  struct proc *par = c->ppid > 0 ? &procs[c->ppid] : NULL;
  if (!par || par->state != P_RUN) return;
  int code = c->exit_code >= 256 ? 2 /* CLD_KILLED */ : 1 /* CLD_EXITED */;
  int st = c->exit_code >= 256 ? c->exit_code - 256 : c->exit_code & 0xff;
  sig_send(par, SIGCHLD, code, c->pid, st);
}

/* execve: handlers go back to the default; ignored signals stay ignored; mask and pending stay */
void sig_exec_reset(struct proc *p) {
  for (int s = 1; s < 65; s++)
    if (p->sa[s].handler > 1) { p->sa[s].handler = 0; p->sa[s].flags = 0; p->sa[s].mask = 0; }
  p->in_delivery = p->blk_signal = 0;
  p->sigwait_set = 0; p->left_uaddr = 0;
  p->ss_sp = p->ss_size = 0; p->ss_flags = 0; /* the new program has no alternate stack */
}
/* fork: everything is copied except pending signals and timers */
void sig_fork_copy(struct proc *c, struct proc *p) {
  memcpy(c->sa, p->sa, sizeof c->sa);
  c->sig_blocked = p->sig_blocked;
  c->ss_sp = p->ss_sp; c->ss_size = p->ss_size; c->ss_flags = p->ss_flags; /* the memory is copied too */
}

/* ITIMER_REAL. Checked when the process blocks (its wait is cut short to the deadline) and
 * at the time-slice check of its system calls. A pure compute loop never sees it. */
void alarm_check(double now) {
  struct proc *p = cur;
  if (!p->alarm_at || now < p->alarm_at) return;
  if (p->alarm_ival > 0) { while (p->alarm_at <= now) p->alarm_at += p->alarm_ival; }
  else p->alarm_at = 0;
  sig_send(p, SIGALRM, 0x80, 0, 0);
}
static void ms_to_tv(double ms, s64 *sec, long *usec) {
  if (ms < 0) ms = 0;
  *sec = (s64)(ms / 1000.0);
  *usec = (long)((ms - (double)*sec * 1000.0) * 1000.0);
}
static long sys_getitimer(int which, u32 uval) {
  if (which != 0) return -EINVAL; /* only ITIMER_REAL */
  struct k_itimerval v;
  memset(&v, 0, sizeof v);
  if (cur->alarm_at) ms_to_tv(cur->alarm_at - host_now(), &v.value_sec, &v.value_usec);
  ms_to_tv(cur->alarm_ival, &v.interval_sec, &v.interval_usec);
  return copy_to_user(uval, &v, sizeof v);
}
static long sys_setitimer(int which, u32 unew, u32 uold) {
  if (which != 0) return -EINVAL;
  struct k_itimerval v;
  if (copy_from_user(&v, unew, sizeof v)) return -EFAULT;
  if (v.value_sec < 0 || v.value_usec < 0 || v.value_usec >= 1000000 || v.interval_sec < 0 || v.interval_usec < 0 || v.interval_usec >= 1000000) return -EINVAL;
  if (uold) { long e = sys_getitimer(0, uold); if (e) return e; }
  double val = (double)v.value_sec * 1000.0 + v.value_usec / 1000.0;
  cur->alarm_ival = (double)v.interval_sec * 1000.0 + v.interval_usec / 1000.0;
  cur->alarm_at = val > 0 ? host_now() + val : 0;
  if (!cur->alarm_at) cur->alarm_ival = 0;
  return 0;
}

static long sys_rt_sigaction(int sig, u32 uact, u32 uold, u32 size) {
  if (size != 8) return -EINVAL;
  if (sig <= 0 || sig > 64) return -EINVAL;
  if (uact && (BIT(sig) & UNBLOCKABLE)) return -EINVAL;
  struct k_sigaction a;
  if (uact && copy_from_user(&a, uact, sizeof a)) return -EFAULT;
  if (uold && copy_to_user(uold, &cur->sa[sig], sizeof a)) return -EFAULT;
  if (!uact) return 0;
  a.mask &= ~UNBLOCKABLE;
  cur->sa[sig] = a;
  /* now ignored: a pending one is dropped */
  if (a.handler == 1 || (a.handler == 0 && (BIT(sig) & DFL_IGNORE))) discard(cur, BIT(sig));
  return 0;
}
/* After the mask changed: unblocked signals take their default action now; handlers are
 * run by the libc right after this call (it checks), or at the next call boundary. */
static void after_unblock(struct proc *p) {
  u64 ready = p->sig_pending & ~p->sig_blocked;
  for (int s = 1; ready && s < 65; s++) {
    if (!(ready & BIT(s))) continue;
    ready &= ~BIT(s);
    if (p->sigwait_set & BIT(s)) continue; /* rt_sigtimedwait takes it */
    if (p->sa[s].handler == 1) discard(p, BIT(s)); /* kept while blocked, dropped now */
    else if (p->sa[s].handler == 0) {
      if (BIT(s) & DFL_IGNORE) { discard(p, BIT(s)); continue; }
      discard(p, BIT(s)); /* every default action left (terminate, stop) acts once */
      apply_default(p, s);
      if (p->state != P_RUN) return;
    }
  }
  if (deliverable(p)) sig_kick(p);
}
static long sys_rt_sigprocmask(int how, u32 uset, u32 uold, u32 size) {
  if (size != 8) return -EINVAL;
  u64 set = 0, old = cur->sig_blocked;
  if (uset && copy_from_user(&set, uset, 8)) return -EFAULT;
  if (uset) {
    if (how == 0) cur->sig_blocked |= set;          /* SIG_BLOCK */
    else if (how == 1) cur->sig_blocked &= ~set;    /* SIG_UNBLOCK */
    else if (how == 2) cur->sig_blocked = set;      /* SIG_SETMASK */
    else return -EINVAL;
    cur->sig_blocked &= ~UNBLOCKABLE;
  }
  if (uold && copy_to_user(uold, &old, 8)) { cur->sig_blocked = old; return -EFAULT; }
  after_unblock(cur);
  return cur->state == P_RUN ? 0 : -ERESTARTSYS;
}
/* Waits with the given mask until a handler has run; always fails with EINTR (from the
 * kick at the retry), and the old mask comes back then. */
static long sys_rt_sigsuspend(u32 uset, u32 size) {
  if (size != 8) return -EINVAL;
  if (!cur->in_sigsuspend) {
    u64 set;
    if (copy_from_user(&set, uset, 8)) return -EFAULT;
    long r = sig_mask_begin(set);
    if (r) return r;
  }
  return block_nr(-1);
}

/* rt_sigtimedwait: take a pending signal of the set, or wait for one. The signals stay in
 * the mask while it waits; one of the set that arrives is handed to this call, not to a
 * handler. A handler of another signal ends the wait with EINTR (never restarted, as
 * Linux). Returns the signal number; EAGAIN when the timeout passes. */
static long sys_rt_sigtimedwait(u32 uset, u32 uinfo, u32 uts, u32 size) {
  struct proc *p = cur;
  if (size != 8) return -EINVAL;
  u64 set;
  if (copy_from_user(&set, uset, 8)) return -EFAULT;
  set &= ~UNBLOCKABLE;
  p->sigwait_set = 0;
  double now = host_now(), timeout = -1;
  if (uts) {
    struct timespec ts;
    if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) return -EINVAL;
    timeout = (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
  }
  u64 ready = p->sig_pending & set;
  if (ready) {
    p->sleep_until = 0;
    int sig = __builtin_ctzll(ready) + 1;
    if (uinfo && !user_ok(uinfo, sizeof(struct k_siginfo))) return -EFAULT;
    struct ksig k;
    dequeue(p, sig, &k);
    if (uinfo) {
      struct k_siginfo si;
      memset(&si, 0, sizeof si);
      si.signo = sig; si.code = k.code; si.w[0] = k.w[0]; si.w[1] = k.w[1]; si.w[2] = k.w[2];
      if (copy_to_user(uinfo, &si, sizeof si)) return -EFAULT;
    }
    return sig;
  }
  int expired = timeout == 0 || (p->sleep_until != 0 && now >= p->sleep_until);
  if (expired) { p->sleep_until = 0; return -EAGAIN; }
  if (timeout > 0 && p->sleep_until == 0) p->sleep_until = now + timeout;
  p->sigwait_set = set;
  return block_nr(timeout > 0 ? p->sleep_until - now : -1);
}

/* tgkill: to one thread; there is one thread per process, so tid must be tgid. As Linux,
 * the receiver sees si_code SI_TKILL. */
static long sys_tgkill(int tgid, int tid, int sig) {
  if (tgid <= 0 || tid <= 0 || sig < 0 || sig > 64) return -EINVAL;
  if (tgid != tid || tid >= NPROC || procs[tid].state != P_RUN) return -ESRCH;
  if (!may_signal(&procs[tid], sig)) return -EPERM;
  if (sig) sig_send(&procs[tid], sig, SI_TKILL, cur->pid, 0);
  return cur->state == P_RUN ? 0 : -ERESTARTSYS; /* it killed itself */
}

/* rt_sigqueueinfo, rt_tgsigqueueinfo: send a signal with the caller's siginfo. As Linux, a
 * process may claim a si_code of the kernel (>= 0) or SI_TKILL only towards itself. */
static long sigqueue_to(int pid, int sig, u32 uinfo) {
  if (sig < 0 || sig > 64) return -EINVAL;
  struct k_siginfo si;
  if (copy_from_user(&si, uinfo, 24)) return -EFAULT; /* signo, errno, code and the first three words */
  if ((si.code >= 0 || si.code == SI_TKILL) && pid != cur->pid) return -EPERM; /* checked first, as Linux */
  if (pid <= 0 || pid >= NPROC || procs[pid].state != P_RUN) return -ESRCH;
  if (!may_signal(&procs[pid], sig)) return -EPERM;
  if (!sig) return 0;
  struct ksig k;
  k.code = si.code; k.w[0] = si.w[0]; k.w[1] = si.w[1]; k.w[2] = si.w[2];
  long r = sig_send_info(&procs[pid], sig, &k);
  if (r) return r;
  return cur->state == P_RUN ? 0 : -ERESTARTSYS; /* it killed itself */
}

/* sigaltstack: the kernel keeps the stack; the libc switches to it (libc/src/signal.c), since
 * only the program knows where its stack pointer is. Being on the stack (SS_ONSTACK, EPERM)
 * is therefore answered by the libc. */
static long sys_sigaltstack(u32 uss, u32 uold) {
  struct proc *p = cur;
  struct k_stack ss, old;
  old.sp = p->ss_sp; old.size = p->ss_size;
  old.flags = p->ss_size ? (p->ss_flags & (s32)SS_AUTODISARM) : SS_DISABLE;
  if (uss) {
    if (copy_from_user(&ss, uss, sizeof ss)) return -EFAULT;
    u32 mode = (u32)ss.flags & ~SS_AUTODISARM;
    if (mode != 0 && mode != SS_DISABLE && mode != SS_ONSTACK) return -EINVAL;
    if (mode == SS_DISABLE) { ss.sp = ss.size = 0; ss.flags = 0; }
    else {
      if (ss.size < MINSIGSTKSZ) return -ENOMEM; /* as Linux, the address is not checked here */
    }
  }
  if (uold && copy_to_user(uold, &old, sizeof old)) return -EFAULT;
  if (uss) { p->ss_sp = ss.sp; p->ss_size = ss.size; p->ss_flags = ss.flags & (s32)SS_AUTODISARM; }
  return 0;
}

long sys_signal_call(long nr, long a, long b, long c, long d) {
  switch (nr) {
  case SYS_rt_sigtimedwait: return sys_rt_sigtimedwait(a, b, c, d);
  case SYS_rt_sigqueueinfo: return sigqueue_to(a, b, c);
  case SYS_rt_tgsigqueueinfo: return (a <= 0 || b <= 0) ? -EINVAL : a != b ? -ESRCH : sigqueue_to(b, c, d); /* one thread per process */
  case SYS_sigaltstack: return sys_sigaltstack(a, b);
  case SYS_rt_sigaction: return sys_rt_sigaction(a, b, c, d);
  case SYS_rt_sigprocmask: return sys_rt_sigprocmask(a, b, c, d);
  case SYS_rt_sigpending: { /* as Linux: any size up to 8; that many bytes are written */
    if ((u32)b > 8) return -EINVAL;
    u64 m = cur->sig_pending & cur->sig_blocked;
    return copy_to_user(a, &m, b);
  }
  case SYS_rt_sigsuspend: return sys_rt_sigsuspend(a, b);
  case SYS_tgkill: return sys_tgkill(a, b, c);
  case SYS_tkill: return a <= 0 ? -EINVAL : sys_tgkill(a, a, b); /* single-thread semantics: the threads area revises it with a thread model */
  case SYS_sigtake: return sys_sigtake(a, b, c);
  case SYS_setitimer: return sys_setitimer(a, b, c);
  case SYS_getitimer: return sys_getitimer(a, b);
  }
  return -ENOSYS;
}
