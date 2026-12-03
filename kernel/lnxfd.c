// SPDX-License-Identifier: GPL-2.0-or-later
/* Linux-only descriptors and calls: eventfd, timerfd, signalfd, pidfd, memfd_create with
 * file seals, and rseq. Each descriptor signals readiness through wait queues, so ppoll and
 * epoll (kernel/epoll.c) see them like pipes. docs/syscalls/linux-only.md */
#include "net.h" /* struct ktimer: timerfd uses the kernel's timer list (kernel/timer.c) */

struct inode *vfs_inode_new(u32 mode); /* kernel/vfs.c */
long sys_epoll_create1(int flags);
long sys_epoll_ctl(int epfd, int op, int fd, u32 uevent);
long sys_epoll_pwait(int epfd, u32 uev, int maxev, int timeout, u32 usigmask, u32 sigsetsize);
long sys_epoll_pwait2(int epfd, u32 uev, int maxev, u32 uts, u32 usigmask, u32 sigsetsize);
long sys_inotify_init1(int flags);
long sys_inotify_add_watch(int fd, u32 upath, u32 mask);
long sys_inotify_rm_watch(int fd, int wd);
int inotify_name(struct file *f, char *buf, u32 cap);
long xattr_syscall(long nr, long a, long b, long c, long d, long e);
long sys_name_to_handle_at(int dirfd, u32 upath, u32 uhandle, u32 umount_id, int flags);
long sys_open_by_handle_at(int mountfd, u32 uhandle, int flags);
int ep_is(struct file *f);

static long fd_install(struct file *f, int cloexec) {
  if (!f) return -ENOMEM;
  int fd = fd_alloc(cur, f, 0);
  if (fd < 0) { file_put(f); return fd; }
  cur->cloexec[fd] = (u8)!!cloexec;
  return fd;
}

/* ---- eventfd: a 64-bit counter ---- */
struct efd { u64 count; int sem; waitq rq, wq; };
static long efd_read(struct file *f, u32 ubuf, u32 len) {
  struct efd *e = f->priv;
  if (len < 8) return -EINVAL;
  if (!e->count) {
    if (f->flags & O_NONBLOCK) return -EAGAIN;
    wq_add(&e->rq);
    return block(-1);
  }
  u64 v = e->sem ? 1 : e->count;
  if (copy_to_user(ubuf, &v, 8)) return -EFAULT;
  e->count -= v;
  wq_wake(&e->wq);
  return 8;
}
static long efd_write(struct file *f, u32 ubuf, u32 len) {
  struct efd *e = f->priv;
  u64 v;
  if (len < 8) return -EINVAL;
  if (copy_from_user(&v, ubuf, 8)) return -EFAULT;
  if (v == ~0ull) return -EINVAL;
  if (~0ull - 1 - e->count < v) { /* would pass the largest value: wait for a reader */
    if (f->flags & O_NONBLOCK) return -EAGAIN;
    wq_add(&e->wq);
    return block(-1);
  }
  e->count += v;
  if (v) wq_wake(&e->rq);
  return 8;
}
static int efd_poll(struct file *f, int add) {
  struct efd *e = f->priv;
  int m = (e->count ? POLLIN : 0) | (e->count < ~0ull - 1 ? POLLOUT : 0);
  if (POLL_WAIT(add, !(m & POLLIN))) wq_add(&e->rq);
  if (POLL_WAIT(add, !(m & POLLOUT))) wq_add(&e->wq);
  return m;
}
static void efd_close(struct file *f) { kfree(f->priv); }
static const struct fops efd_fops = {efd_read, efd_write, efd_poll, efd_close, NULL};
static long sys_eventfd2(u32 initval, int flags) {
  if (flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK)) return -EINVAL;
  struct efd *e = kzalloc(sizeof *e);
  if (!e) return -ENOMEM;
  e->count = initval; e->sem = flags & EFD_SEMAPHORE;
  struct file *f = file_new(&efd_fops, NULL, O_RDWR | (flags & O_NONBLOCK), e);
  if (!f) kfree(e);
  return fd_install(f, flags & EFD_CLOEXEC);
}

/* ---- timerfd. The kernel timer fires only to make the descriptor readable: expirations
 * after the first are counted from the clock when the program reads or polls, so a 1 ms
 * interval timer nobody reads costs one timer callback, not one per millisecond. ---- */
struct tfd {
  int clock, armed;
  double due, interval;   /* host monotonic milliseconds; interval 0 = one shot */
  u64 ticks;              /* expirations not yet read */
  struct ktimer t;
  waitq rq;
};
static void tfd_count(struct tfd *t, double now) {
  if (!t->armed || now < t->due) return;
  if (t->interval > 0) {
    u64 k = 1 + (u64)((now - t->due) / t->interval);
    t->ticks += k;
    t->due += (double)k * t->interval;
  } else { t->ticks++; t->armed = 0; }
}
static void tfd_fire(void *arg) {
  struct tfd *t = arg;
  tfd_count(t, host_now());
  if (t->ticks) wq_wake(&t->rq);
}
static void tfd_arm(struct tfd *t) { /* the timer runs only while there is nothing to read */
  if (t->armed && !t->ticks) { double ms = t->due - host_now(); timer_set(&t->t, ms, tfd_fire, t); }
  else timer_cancel(&t->t);
}
static long tfd_read(struct file *f, u32 ubuf, u32 len) {
  struct tfd *t = f->priv;
  if (len < 8) return -EINVAL;
  tfd_count(t, host_now());
  if (!t->ticks) {
    if (f->flags & O_NONBLOCK) return -EAGAIN;
    tfd_arm(t);
    wq_add(&t->rq);
    /* wait with the time left, not forever: a sleeper with a deadline is woken at every
     * yield of a busy process, while the kernel timer may wait for a turn of the event loop */
    if (!t->armed) return block(-1);
    double left = t->due - host_now();
    return block(left > 0 ? left : 0);
  }
  if (copy_to_user(ubuf, &t->ticks, 8)) return -EFAULT;
  t->ticks = 0;
  tfd_arm(t);
  return 8;
}
static int tfd_poll(struct file *f, int add) {
  struct tfd *t = f->priv;
  tfd_count(t, host_now());
  int m = t->ticks ? POLLIN : 0;
  if (POLL_WAIT(add, !m)) { wq_add(&t->rq); tfd_arm(t); }
  return m;
}
static void tfd_close(struct file *f) { struct tfd *t = f->priv; timer_cancel(&t->t); kfree(t); }
static long tfd_ioctl(struct file *f, u32 cmd, u32 arg) {
  struct tfd *t = f->priv;
  if (cmd != TFD_IOC_SET_TICKS) return -ENOTTY;
  u64 v;
  if (copy_from_user(&v, arg, 8)) return -EFAULT;
  if (!v) return -EINVAL;
  t->ticks = v;
  tfd_arm(t);
  wq_wake(&t->rq);
  return 0;
}
static const struct fops tfd_fops = {tfd_read, NULL, tfd_poll, tfd_close, tfd_ioctl};
static struct tfd *tfd_of(int fd) { struct file *f = fd_get(fd); return f && f->ops == &tfd_fops ? f->priv : NULL; }
static long sys_timerfd_create(int clock, int flags) {
  if (flags & ~(TFD_CLOEXEC | TFD_NONBLOCK)) return -EINVAL;
  /* REALTIME, MONOTONIC, BOOTTIME, REALTIME_ALARM, BOOTTIME_ALARM; the browser never
   * suspends the machine without the page, so BOOTTIME runs with MONOTONIC */
  if (clock != 0 && clock != 1 && clock != 7 && clock != 8 && clock != 9) return -EINVAL;
  if ((clock == 8 || clock == 9) && fscred[cur->pid].euid != 0 && vfs_enforce >= 2) return -EPERM; /* CAP_WAKE_ALARM */
  struct tfd *t = kzalloc(sizeof *t);
  if (!t) return -ENOMEM;
  t->clock = clock;
  struct file *f = file_new(&tfd_fops, NULL, O_RDWR | (flags & O_NONBLOCK), t);
  if (!f) kfree(t);
  return fd_install(f, flags & TFD_CLOEXEC);
}
static double ts_ms(const struct timespec *ts) { return (double)ts->tv_sec * 1000.0 + (double)ts->tv_nsec / 1e6; }
static void ms_ts(double ms, struct timespec *ts) {
  if (ms < 0) ms = 0;
  ts->tv_sec = (s64)(ms / 1000.0);
  ts->tv_nsec = (long)((ms - (double)ts->tv_sec * 1000.0) * 1e6);
  if (ts->tv_nsec >= 1000000000) { ts->tv_sec++; ts->tv_nsec -= 1000000000; }
  if (ts->tv_nsec < 0) ts->tv_nsec = 0;
}
static void tfd_get(struct tfd *t, struct itimerspec *v) {
  double now = host_now();
  tfd_count(t, now);
  memset(v, 0, sizeof *v);
  if (t->armed) ms_ts(t->due - now, &v->it_value);
  if (t->armed && t->due - now <= 0) v->it_value.tv_nsec = 1; /* due now: still reported as running */
  ms_ts(t->interval, &v->it_interval);
}
static int ts_bad(const struct timespec *ts) { return ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000; }
static long sys_timerfd_settime(int fd, int flags, u32 unew, u32 uold) {
  struct file *f = fd_get(fd);
  if (!f) return -EBADF;
  struct tfd *t = tfd_of(fd);
  if (!t || (flags & ~(TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET))) return -EINVAL;
  struct itimerspec nv, ov;
  if (copy_from_user(&nv, unew, sizeof nv)) return -EFAULT;
  if (ts_bad(&nv.it_value) || ts_bad(&nv.it_interval)) return -EINVAL;
  tfd_get(t, &ov);
  if (uold && copy_to_user(uold, &ov, sizeof ov)) return -EFAULT;
  double now = host_now();
  t->ticks = 0;
  t->interval = ts_ms(&nv.it_interval);
  t->armed = nv.it_value.tv_sec || nv.it_value.tv_nsec;
  if (t->armed) {
    double v = ts_ms(&nv.it_value);
    if (flags & TFD_TIMER_ABSTIME) {
      if (t->clock == 0 || t->clock == 8) v -= host_epoch(); /* a wall-clock time: how far from now */
      else v -= now;
    }
    t->due = now + v;
    tfd_count(t, now); /* an absolute time in the past expires at once */
  }
  tfd_arm(t);
  if (t->ticks) wq_wake(&t->rq);
  return 0;
}
static long sys_timerfd_gettime(int fd, u32 ucur) {
  if (!fd_get(fd)) return -EBADF;
  struct tfd *t = tfd_of(fd);
  if (!t) return -EINVAL;
  struct itimerspec v;
  tfd_get(t, &v);
  return copy_to_user(ucur, &v, sizeof v);
}

/* ---- signalfd: read the caller's pending signals that are in the mask ---- */
#define SIGBIT(s) (1ull << ((s) - 1))
waitq sig_wq[NPROC]; /* one queue per process: a signal wakes only the readers it concerns */
struct sfd { u64 mask; };
/* The two things signalfd needs from the signal code. MERGE: the signals branch has
 * sig_pending_set(p) and sig_dequeue(p, mask, &k_siginfo) (w[0] pid, w[1] uid, w[2] status
 * or value); when both branches meet, these bodies become those calls, and the siginfo
 * arrays read here are gone. */
static u64 sfd_pending(void) { return cur->sig_pending; }
static int sfd_take(u64 mask, struct signalfd_siginfo *si) { /* the lowest pending signal in mask, or 0 */
  u64 ready = cur->sig_pending & mask;
  if (!ready) return 0;
  int sig = __builtin_ctzll(ready) + 1, from = cur->sig_pid[sig];
  memset(si, 0, sizeof *si);
  si->ssi_signo = (u32)sig;
  si->ssi_code = cur->sig_code[sig];
  si->ssi_pid = (u32)from;
  si->ssi_uid = from > 0 && from < NPROC ? fscred[from].uid : 0;
  si->ssi_status = cur->sig_status[sig];
  cur->sig_pending &= ~SIGBIT(sig);
  return sig;
}
static long sfd_read(struct file *f, u32 ubuf, u32 len) {
  struct sfd *s = f->priv;
  if (len < sizeof(struct signalfd_siginfo)) return -EINVAL;
  u32 n = 0, max = len / sizeof(struct signalfd_siginfo);
  while (n < max) {
    struct signalfd_siginfo si;
    /* a copy can only fail on the first record: the whole buffer is checked first */
    if (!user_ok(ubuf, max * sizeof si)) return -EFAULT;
    if (!sfd_take(s->mask, &si)) break;
    copy_to_user(ubuf + n * sizeof si, &si, sizeof si);
    n++;
  }
  if (n) return (long)(n * sizeof(struct signalfd_siginfo));
  if (f->flags & O_NONBLOCK) return -EAGAIN;
  wq_add(&sig_wq[cur->pid]);
  return block(-1);
}
static int sfd_poll(struct file *f, int add) {
  struct sfd *s = f->priv;
  int m = (sfd_pending() & s->mask) ? POLLIN : 0;
  if (POLL_WAIT(add, !m)) wq_add(&sig_wq[cur->pid]); /* the caller's signals: signalfd reads its reader's */
  return m;
}
static void sfd_close(struct file *f) { kfree(f->priv); }
static const struct fops sfd_fops = {sfd_read, NULL, sfd_poll, sfd_close, NULL};
static long sys_signalfd4(int fd, u32 umask, u32 size, int flags) {
  if (size != 8 || (flags & ~(SFD_CLOEXEC | SFD_NONBLOCK))) return -EINVAL;
  u64 mask;
  if (copy_from_user(&mask, umask, 8)) return -EFAULT;
  mask &= ~(SIGBIT(SIGKILL) | SIGBIT(SIGSTOP)); /* silently ignored, as Linux */
  if (fd != -1) {
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    if (f->ops != &sfd_fops) return -EINVAL;
    ((struct sfd *)f->priv)->mask = mask;
    wq_wake(&sig_wq[cur->pid]); /* a new mask can make it readable */
    return fd;
  }
  struct sfd *s = kzalloc(sizeof *s);
  if (!s) return -ENOMEM;
  s->mask = mask;
  struct file *f = file_new(&sfd_fops, NULL, O_RDWR | (flags & O_NONBLOCK), s);
  if (!f) kfree(s);
  return fd_install(f, flags & SFD_CLOEXEC);
}

/* ---- pidfd: names one process, not a pid number. Pids are reused at once here, so a
 * pidfd remembers the slot's generation, which proc_free advances. ---- */
waitq pidfd_wq[NPROC]; /* one queue per process: an exit wakes only that process's pidfd readers */
static u32 pidgen[NPROC];
struct rseqreg { u32 addr, len, sig; };
static struct rseqreg rseqs[NPROC];
void lnx_proc_free(int pid) {
  if (pid <= 0 || pid >= NPROC) return;
  pidgen[pid]++; rseqs[pid].addr = 0;
  wq_wake(&pidfd_wq[pid]); /* reaped: its pidfds report POLLHUP */
}
void lnx_exec(int pid) { rseqs[pid].addr = 0; }
void lnx_fork(int child, int parent) { rseqs[child] = rseqs[parent]; }
struct pfd { int pid; u32 gen; };
static struct proc *pfd_proc(struct pfd *p) { /* the process, while it exists (zombies too) */
  struct proc *q = &procs[p->pid];
  return pidgen[p->pid] == p->gen && q->state != P_FREE ? q : NULL;
}
static long pfd_read(struct file *f, u32 ubuf, u32 len) { (void)f; (void)ubuf; (void)len; return -EINVAL; }
static int pfd_poll(struct file *f, int add) {
  struct proc *q = pfd_proc(f->priv);
  int m = !q ? (POLLIN | POLLHUP) : q->state != P_RUN ? POLLIN : 0; /* exited; POLLHUP once reaped */
  if (POLL_WAIT(add, !m)) wq_add(&pidfd_wq[((struct pfd *)f->priv)->pid]);
  return m;
}
static void pfd_close(struct file *f) { kfree(f->priv); }
static const struct fops pfd_fops = {pfd_read, NULL, pfd_poll, pfd_close, NULL};
static long sys_pidfd_open(int pid, int flags) {
  if (flags & ~(PIDFD_NONBLOCK | PIDFD_THREAD)) return -EINVAL;
  if (pid <= 0) return -EINVAL;
  if (pid >= NPROC || procs[pid].state == P_FREE) return -ESRCH;
  struct pfd *p = kzalloc(sizeof *p);
  if (!p) return -ENOMEM;
  p->pid = pid; p->gen = pidgen[pid];
  struct file *f = file_new(&pfd_fops, NULL, O_RDWR | (flags & O_NONBLOCK), p);
  if (!f) kfree(p);
  return fd_install(f, 1); /* pidfds are always close-on-exec */
}
static struct pfd *pfd_of(int fd, long *err) {
  struct file *f = fd_get(fd);
  *err = !f ? -EBADF : f->ops != &pfd_fops ? -EBADF : 0;
  return *err ? NULL : f->priv;
}
static long sys_pidfd_send_signal(int pidfd, int sig, u32 uinfo, u32 flags) {
  long err;
  struct pfd *p = pfd_of(pidfd, &err);
  if (!p) return err;
  if (flags) return -EINVAL;
  if (sig < 0 || sig > 64) return -EINVAL;
  struct proc *q = pfd_proc(p);
  if (!q || q->state != P_RUN) return -ESRCH;
  if (!uinfo) return sys_kill2(q->pid, sig);
  struct { s32 signo, errno_, code; } si;
  if (copy_from_user(&si, uinfo, sizeof si)) return -EFAULT;
  if (si.signo != sig) return -EINVAL;
  /* only the kernel and the process itself may claim kernel or tkill codes */
  if ((si.code >= 0 || si.code == -6 /* SI_TKILL */) && q != cur) return -EPERM;
  long e = sys_kill2(q->pid, 0);
  if (e) return e;
  if (sig) sig_send(q, sig, si.code, cur->pid, 0);
  return cur->state == P_RUN ? 0 : -ERESTARTSYS;
}
static long sys_pidfd_getfd(int pidfd, int targetfd, u32 flags) {
  long err;
  struct pfd *p = pfd_of(pidfd, &err);
  if (!p) return err;
  if (flags) return -EINVAL;
  struct proc *q = pfd_proc(p);
  if (!q || q->state != P_RUN) return -ESRCH;
  /* ptrace's PTRACE_MODE_ATTACH_REALCREDS, without capabilities: root, or every id the same */
  struct fscred *me = &fscred[cur->pid], *it = &fscred[q->pid];
  if (vfs_enforce >= 2 && me->euid != 0 &&
      (it->uid != me->uid || it->euid != me->uid || it->suid != me->uid || it->gid != me->gid || it->egid != me->gid || it->sgid != me->gid))
    return -EPERM;
  if (targetfd < 0 || targetfd >= NFD || !q->fd[targetfd]) return -EBADF;
  struct file *f = q->fd[targetfd];
  f->refs++;
  return fd_install(f, 1);
}

/* ---- memfd_create and seals ---- */
struct memfd { struct memfd *next; struct inode *ino; u32 seals; char name[]; };
static struct memfd *memfds;
u32 lnx_ninodes, lnx_nsealed;
static struct memfd *memfd_of(struct inode *i) {
  for (struct memfd *m = memfds; m; m = m->next) if (m->ino == i) return m;
  return NULL;
}
void xattr_forget(struct inode *i);
void lnx_inode_free(struct inode *i) {
  for (struct memfd **pp = &memfds; *pp; pp = &(*pp)->next) {
    struct memfd *m = *pp;
    if (m->ino != i) continue;
    *pp = m->next;
    if (m->seals & ~F_SEAL_SEAL) lnx_nsealed--;
    lnx_ninodes--;
    kfree(m);
    break;
  }
  xattr_forget(i);
}
int lnx_seal_check(struct inode *i, u32 end, int write) {
  if (i->nlink) return 0; /* a memfd has no name (linkat through /proc cannot give one: vfs_link_at refuses nlink 0) */
  struct memfd *m = memfd_of(i);
  if (!m) return 0;
  if (write == 2) return (m->seals & F_SEAL_EXEC) ? -EPERM : 0; /* chmod of the execute bits */
  if (write && (m->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))) return -EPERM;
  if (end > i->size && (m->seals & F_SEAL_GROW)) return -EPERM;
  if (!write && end < i->size && (m->seals & F_SEAL_SHRINK)) return -EPERM;
  return 0;
}
long lnx_fcntl(struct file *f, int cmd, long arg) {
  struct memfd *m = f->ino ? memfd_of(f->ino) : NULL;
  if (!m) return -EINVAL;
  if (cmd == F_GET_SEALS) return m->seals;
  if ((f->flags & O_ACCMODE) == O_RDONLY) return -EPERM;
  u32 add = (u32)arg;
  if (add & ~(F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_FUTURE_WRITE | F_SEAL_EXEC)) return -EINVAL;
  if (m->seals & F_SEAL_SEAL) return -EPERM;
  /* F_SEAL_WRITE fails with EBUSY while shared writable mappings exist; there are no mappings yet */
  if (!(m->seals & ~F_SEAL_SEAL) && (add & ~F_SEAL_SEAL)) lnx_nsealed++;
  m->seals |= add;
  return 0;
}
static long sys_memfd_create(u32 uname, u32 flags) {
  if (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_HUGETLB | MFD_NOEXEC_SEAL | MFD_EXEC)) return -EINVAL;
  if ((flags & MFD_NOEXEC_SEAL) && (flags & MFD_EXEC)) return -EINVAL;
  if (flags & MFD_HUGETLB) return -EINVAL; /* no huge pages in a wasm memory */
  char name[250];
  long n = str_from_user(name, uname, sizeof name);
  if (n < 0) return n == -ENAMETOOLONG ? -EINVAL : n; /* at most 249 bytes, as Linux */
  struct memfd *m = kzalloc(sizeof *m + (u32)n + 1);
  if (!m) return -ENOMEM;
  memcpy(m->name, name, (u32)n + 1);
  struct inode *i = vfs_inode_new(S_IFREG | ((flags & MFD_NOEXEC_SEAL) ? 0666 : 0777));
  if (!i) { kfree(m); return -ENOMEM; }
  i->nlink = 0; /* in no directory: freed with its last open file */
  m->ino = i;
  m->seals = (flags & MFD_ALLOW_SEALING) || (flags & MFD_NOEXEC_SEAL) ? 0 : F_SEAL_SEAL;
  if (flags & MFD_NOEXEC_SEAL) m->seals |= F_SEAL_EXEC;
  if (m->seals & ~F_SEAL_SEAL) lnx_nsealed++;
  m->next = memfds; memfds = m;
  lnx_ninodes++;
  struct file *f = file_new(&reg_fops, i, O_RDWR | O_LARGEFILE, NULL);
  if (!f) { i->refs = 1; inode_put(i); return -ENOMEM; }
  return fd_install(f, flags & MFD_CLOEXEC);
}

/* ---- rseq: one CPU, and a program is never preempted or signalled between two system
 * calls, so a critical section can never be interrupted: the kernel writes cpu 0 once at
 * registration and never has to abort one. ---- */
static long sys_rseq(u32 uaddr, u32 len, int flags, u32 sig) {
  struct rseqreg *r = &rseqs[cur->pid];
  if (flags & RSEQ_FLAG_UNREGISTER) {
    if (flags & ~RSEQ_FLAG_UNREGISTER) return -EINVAL;
    if (!r->addr || r->addr != uaddr || r->len != len) return -EINVAL;
    if (r->sig != sig) return -EPERM;
    s32 un[2] = {RSEQ_CPU_ID_UNINITIALIZED, RSEQ_CPU_ID_UNINITIALIZED};
    copy_to_user(uaddr, un, 8); /* cpu_id_start, cpu_id */
    r->addr = 0;
    return 0;
  }
  if (flags) return -EINVAL;
  if (r->addr) {
    if (r->addr != uaddr || r->len != len) return -EINVAL;
    if (r->sig != sig) return -EPERM;
    return -EBUSY;
  }
  if (len < RSEQ_ORIG_SIZE || (uaddr & (RSEQ_ORIG_SIZE - 1))) return -EINVAL; /* struct rseq is 32-byte aligned */
  if (!user_ok(uaddr, len)) return -EFAULT;
  u32 zero[2] = {0, 0};
  if (copy_to_user(uaddr, zero, 8)) return -EFAULT; /* cpu_id_start, cpu_id */
  copy_to_user(uaddr + 20, zero, 8);                /* node_id, mm_cid */
  r->addr = uaddr; r->len = len; r->sig = sig;
  return 0;
}

/* /proc/N/fd/M of these descriptors reads as on Linux */
int lnx_fd_name(struct file *f, struct inode *i, char *buf, u32 cap) {
  if (i) {
    struct memfd *m = memfd_of(i);
    return m ? snprintf(buf, cap, "/memfd:%s (deleted)", m->name) : -1;
  }
  if (!f) return -1;
  const char *n = f->ops == &efd_fops ? "[eventfd]" : f->ops == &tfd_fops ? "[timerfd]" : f->ops == &sfd_fops ? "[signalfd]"
                : f->ops == &pfd_fops ? "[pidfd]" : ep_is(f) ? "[eventpoll]" : NULL;
  if (n) return snprintf(buf, cap, "anon_inode:%s", n);
  return inotify_name(f, buf, cap);
}

long lnx_syscall(long nr, long a, long b, long c, long d, long e, long f) {
  switch (nr) {
  case SYS_epoll_create1: return sys_epoll_create1(a);
  case SYS_epoll_ctl: return sys_epoll_ctl(a, b, c, d);
  case SYS_epoll_pwait: return sys_epoll_pwait(a, b, c, d, e, f);
  case SYS_epoll_pwait2: return sys_epoll_pwait2(a, b, c, d, e, f);
  case SYS_eventfd2: return sys_eventfd2(a, b);
  case SYS_timerfd_create: return sys_timerfd_create(a, b);
  case SYS_timerfd_settime: return sys_timerfd_settime(a, b, c, d);
  case SYS_timerfd_gettime: return sys_timerfd_gettime(a, b);
  case SYS_signalfd4: return sys_signalfd4(a, b, c, d);
  case SYS_pidfd_open: return sys_pidfd_open(a, b);
  case SYS_pidfd_send_signal: return sys_pidfd_send_signal(a, b, c, d);
  case SYS_pidfd_getfd: return sys_pidfd_getfd(a, b, c);
  case SYS_memfd_create: return sys_memfd_create(a, b);
  case SYS_rseq: return sys_rseq(a, b, c, d);
  case SYS_inotify_init1: return sys_inotify_init1(a);
  case SYS_inotify_add_watch: return sys_inotify_add_watch(a, b, c);
  case SYS_inotify_rm_watch: return sys_inotify_rm_watch(a, b);
  case SYS_name_to_handle_at: return sys_name_to_handle_at(a, b, c, d, e);
  case SYS_open_by_handle_at: return sys_open_by_handle_at(a, b, c);
  }
  return xattr_syscall(nr, a, b, c, d, e);
}
