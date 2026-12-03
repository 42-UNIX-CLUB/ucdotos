// SPDX-License-Identifier: GPL-2.0-or-later
#include "kernel.h"

struct proc procs[NPROC];
struct proc *cur;

/* ---- user memory access, through the process's multi-memory shim ---- */
int user_ok(u32 addr, u32 len) {
  u64 end = (u64)addr + len;
  return addr != 0 && end <= ((u64)cur->mem_pages() << 16);
}
int copy_from_user(void *kdst, u32 usrc, u32 len) {
  if (!len) return 0;
  return cur->copy_in((u32)(usize)kdst, usrc, len); /* the shim checks the range */
}
int copy_to_user(u32 udst, const void *ksrc, u32 len) {
  if (!len) return 0;
  return cur->copy_out(udst, (u32)(usize)ksrc, len); /* the shim checks the range */
}
int str_from_user(char *kdst, u32 usrc, u32 cap) {
  if (!usrc) return -EFAULT;
  u64 limit = (u64)cur->mem_pages() << 16;
  if (usrc >= limit) return -EFAULT;
  u32 n = cap;
  if (n > limit - usrc) n = limit - usrc;
  cur->copy_in((u32)(usize)kdst, usrc, n);
  for (u32 i = 0; i < n; i++) if (!kdst[i]) return i;
  return n < cap ? -EFAULT : -ENAMETOOLONG; /* ran off the end of memory, or too long */
}

/* ---- wait queues and blocking ---- */
void wq_add(waitq *q) { *q |= 1ull << cur->pid; }
void wq_wake(waitq *q) {
  u64 m = *q;
  *q = 0;
  for (int pid = 0; m; pid++, m >>= 1) if (m & 1) host_wake(pid);
}
long block_raw(double timeout_ms) {
  cur->nvcsw++; /* the time slice path (preempt) moves it to nivcsw */
  cur->block_ms = timeout_ms;
  cur->sleeping = 1;
  cur->slice_start = 0;
  return -ERESTARTSYS;
}
/* A wait is cut short by a timer (alarm) and interrupted by a signal with a handler. */
static long block_sig(double timeout_ms, int norestart) {
  long r = sig_interrupt(norestart);
  if (r) return r;
  if (cur->alarm_at) {
    double left = cur->alarm_at - host_now();
    if (left < 0) left = 0;
    if (timeout_ms < 0 || left < timeout_ms) timeout_ms = left;
  }
  return block_raw(timeout_ms);
}
long block(double timeout_ms) { return block_sig(timeout_ms, 0); }
long block_nr(double timeout_ms) { return block_sig(timeout_ms, 1); }

/* ---- files ---- */
struct file *file_new(const struct fops *ops, struct inode *ino, int flags, void *priv) {
  struct file *f = kzalloc(sizeof *f);
  if (!f) return NULL;
  f->refs = 1; f->ops = ops; f->ino = ino; f->flags = flags; f->priv = priv;
  if (ino) inode_get(ino);
  return f;
}
void file_put(struct file *f) {
  if (--f->refs) return;
  if (f->ops->close) f->ops->close(f);
  if (f->ino) inode_put(f->ino);
  kfree(f);
}
int fd_alloc(struct proc *p, struct file *f, int from) {
  /* A process killed in the middle of its own call (it typed Ctrl-C at its own terminal,
   * or hung it up) returns from that call as a zombie. It must not gain descriptors that
   * nothing would close. */
  if (p->state != P_RUN) return -EBADF;
  if (from < 0) return -EINVAL;
  for (int i = from; i < NFD; i++) if (!p->fd[i]) { p->fd[i] = f; p->cloexec[i] = 0; return i; }
  return -EMFILE;
}
struct file *fd_get(int fd) { return (fd >= 0 && fd < NFD) ? cur->fd[fd] : NULL; }

/* ---- lifecycle ---- */
/* Is this number still the id of a process group or session? Then it is not handed out
 * as a new pid, as on Linux: a new process must not land in a group it never joined. */
static int id_in_use(int id) {
  for (int i = 1; i < NPROC; i++)
    if (procs[i].state != P_FREE && (procs[i].pgid == id || procs[i].sid == id)) return 1;
  return 0;
}
int pid_alloc(void) { /* a free slot, 0 if the table is full */
  int pid = 0;
  for (int i = 1; i < NPROC; i++) if (procs[i].state == P_FREE) { if (!pid) pid = i; if (!id_in_use(i)) { pid = i; break; } }
  return pid;
}
int proc_spawn(struct proc *parent, const char *path, u8 *args, u32 args_len, const int *fdmap) {
  if (parent && parent->state != P_RUN) return -ESRCH;
  int lerr;
  struct inode *exe = vfs_lookup_err(parent ? parent->cwd : vfs_root, path, &lerr);
  if (!exe) return lerr;
  if ((exe->mode & S_IFMT) != S_IFREG) return -EACCES;
  { int e = vfs_may_exec(exe); if (e) return e; } /* file system: no execute bit, or contents still loading (kernel/vfs.c) */
  if (exe->size < 8 || memcmp(exe->data, "\0asm", 4)) return -ENOEXEC;
  int pid = pid_alloc();
  if (!pid) return -EAGAIN;
  struct proc *p = &procs[pid];
  memset(p, 0, sizeof *p);
  p->pid = pid;
  p->state = P_RUN;
  p->ppid = parent ? parent->pid : 0;
  res_inherit(p, parent); /* limits, priority, prctl state (kernel/resource.c); before vfs_exec_ids reads no_new_privs */
  p->cwd = parent ? parent->cwd : vfs_root;
  inode_get(p->cwd);
  vfs_proc_start(pid, parent ? parent->pid : 0, exe); /* file system: credentials, umask, chroot */
  vfs_exec_ids(pid, exe); /* set-user-ID programs, saved ids */
  if (parent) res_exec(p, fscred[pid].euid != fscred[parent->pid].euid || fscred[pid].egid != fscred[parent->pid].egid); /* spawn is fork + exec */
  p->pgid = parent ? parent->pgid : pid;
  p->sid = parent ? parent->sid : pid;
  p->args = args; p->args_len = args_len;
  p->block_ms = -1;
  const char *base = strrchr(path, '/');
  strlcpy(p->name, base ? base + 1 : path, sizeof p->name);
  if (parent) {
    for (int i = 0; i < NFD; i++) {
      int src = (fdmap && i < 3 && fdmap[i] >= 0) ? fdmap[i] : i;
      struct file *f = (src >= 0 && src < NFD) ? parent->fd[src] : NULL;
      if (!f || (parent->cloexec[src] && !(fdmap && i < 3 && fdmap[i] >= 0))) continue;
      f->refs++;
      p->fd[i] = f;
    }
    /* spawn is fork + exec: ignored signals and the mask are inherited, handlers are not */
    sig_fork_copy(p, parent);
    sig_exec_reset(p);
  }
  host_spawn(pid, exe->data, exe->size, !exe->owned);
  return pid;
}
static void proc_free(struct proc *p) {
  host_reap(p->pid);
  if (p->args) kfree(p->args);
  p->args = NULL;
  if (p->cwd) inode_put(p->cwd);
  vfs_proc_end(p->pid); /* file system: drop its chroot, exe and /proc entries */
  /* A process killed inside its own call with no parent to wait for it is freed at once
   * but runs until it next blocks: give it a directory that is never freed, not NULL. */
  p->cwd = vfs_root;
  p->state = P_FREE;
  int g = p->pgid;
  for (int i = 1; i < NPROC; i++) if (procs[i].state != P_FREE && procs[i].pgid == g) return;
  tty_pgrp_gone(g);
}
void proc_exit(struct proc *p, int code) {
  if (p->state != P_RUN) return;
  /* Mark it dead first. Closing a terminal kills other processes, and that chain must
   * never come back here for p. */
  if (p->mem_pages) { u32 n = p->mem_pages(); if (n > p->peak_pages) p->peak_pages = n; } /* for the parent's rusage */
  /* The host accounts a run when the process parks, and an exiting process never parks
   * again: count the run in progress here, or its last time slice is lost. */
  if (p == cur && p->resumed_at > 0) { p->cpu_ms += host_now() - p->resumed_at; p->resumed_at = 0; }
  p->exit_code = code;
  p->state = P_ZOMBIE;
  int heir = res_heir(p); /* the nearest live subreaper ancestor (prctl), else init, else nobody */
  for (int i = 1; i < NPROC; i++) { /* orphans go to the heir; dead orphans are reaped, unless a subreaper takes them */
    struct proc *c = &procs[i];
    if (c->state == P_FREE || c->ppid != p->pid) continue;
    c->ppid = heir;
    if (c->state == P_ZOMBIE) {
      struct proc *h = &procs[heir];
      /* init frees dead orphans itself (as before subreapers); so does a subreaper that ignores SIGCHLD or set SA_NOCLDWAIT */
      if (heir > 1 && h->sa[SIGCHLD].handler != 1 && !(h->sa[SIGCHLD].flags & SA_NOCLDWAIT)) { wq_wake(&h->child_wq); sig_child_exited(c); }
      else proc_free(c);
    } else if (c->pdeathsig) sig_send(c, c->pdeathsig, 0, p->pid, 0); /* prctl(PR_SET_PDEATHSIG), after the new parent is set */
  }
  for (int i = 0; i < NFD; i++) if (p->fd[i]) { struct file *f = p->fd[i]; p->fd[i] = NULL; file_put(f); }
  locks_proc_end(); /* file system: its record locks go with it, and waiters wake */
  if (p->state != P_ZOMBIE) return; /* its parent died meanwhile and it was reaped */
  struct proc *parent = (p->ppid > 0) ? &procs[p->ppid] : NULL;
  /* a parent that ignores SIGCHLD (or set SA_NOCLDWAIT) does not get zombies, as on Linux */
  if (parent && parent->state == P_RUN && (parent->sa[SIGCHLD].handler == 1 || (parent->sa[SIGCHLD].flags & SA_NOCLDWAIT))) {
    wq_wake(&parent->child_wq);
    proc_free(p);
    return;
  }
  if (parent && parent->state == P_RUN) { wq_wake(&parent->child_wq); sig_child_exited(p); }
  else proc_free(p); /* nobody will wait for it */
}
/* wait4 and waitid. idtype P_ALL, P_PID or P_PGID (id 0 = the caller's group). The status
 * goes to ustatus in wait4's encoding, or as Linux's siginfo fields to usi (waitid). With
 * WNOWAIT the child stays waitable. urusage gets the child's usage including its own
 * waited-for children, as Linux. */
static long wait_report(struct proc *c, int wstatus, int code, int sistatus, u32 ustatus, u32 usi, u32 urusage) {
  if (ustatus && copy_to_user(ustatus, &wstatus, 4)) return -EFAULT;
  if (usi) { /* si_signo, si_errno, si_code, si_pid, si_uid, si_status: the six fields Linux writes */
    s32 si[6] = {SIGCHLD, 0, code, c->pid, (s32)fscred[c->pid].uid, sistatus};
    if (copy_to_user(usi, si, sizeof si)) return -EFAULT;
  }
  if (urusage) {
    struct k_rusage r;
    res_fill_rusage(c, 2, &r);
    if (copy_to_user(urusage, &r, sizeof r)) return -EFAULT;
  }
  return 0;
}
static long wait_common(int idtype, int id, int options, u32 ustatus, u32 usi, u32 urusage) {
  int have = 0;
  if (idtype == P_PGID && id == 0) id = cur->pgid;
  for (int i = 1; i < NPROC; i++) {
    struct proc *c = &procs[i];
    if (c->state == P_FREE || c->ppid != cur->pid) continue;
    if (idtype == P_PID ? c->pid != id : idtype == P_PGID ? c->pgid != id : 0) continue;
    have = 1;
    if (c->state == P_RUN && c->wait_report && (options & (c->wait_report == 1 ? WSTOPPED : WCONTINUED))) {
      int stop = c->wait_report == 1;
      long e = wait_report(c, stop ? (c->stop_sig << 8) | 0x7f : 0xffff, stop ? 5 /* CLD_STOPPED */ : 6 /* CLD_CONTINUED */,
                           stop ? c->stop_sig : SIGCONT, ustatus, usi, urusage);
      if (e) return e;
      if (!(options & WNOWAIT)) c->wait_report = 0;
      return c->pid;
    }
    if (c->state != P_ZOMBIE || !(options & WEXITED)) continue;
    int killed = c->exit_code >= 256;
    int status = killed ? c->exit_code - 256 : (c->exit_code & 0xff) << 8; /* killed by signal n: status = n */
    long e = wait_report(c, status, killed ? 2 /* CLD_KILLED */ : 1 /* CLD_EXITED */,
                         killed ? c->exit_code - 256 : c->exit_code & 0xff, ustatus, usi, urusage);
    if (e) return e;
    int r = c->pid;
    if (!(options & WNOWAIT)) { res_reaped(c); proc_free(c); }
    return r;
  }
  if (!have) return -ECHILD;
  if (options & WNOHANG) {
    if (usi) { s32 z[6] = {0}; if (copy_to_user(usi, z, sizeof z)) return -EFAULT; }
    return 0;
  }
  wq_add(&cur->child_wq);
  return block(-1);
}
#define WAIT_IGNORED 0xe0000000 /* __WNOTHREAD, __WALL, __WCLONE: meaningless with one thread per process */
long proc_wait(int pid, u32 ustatus, int options, u32 urusage) {
  if (options & ~(WNOHANG | WUNTRACED | WCONTINUED | WAIT_IGNORED)) return -EINVAL;
  int idtype = pid > 0 ? P_PID : pid == -1 ? P_ALL : P_PGID;
  int id = pid > 0 ? pid : pid == 0 ? cur->pgid : -pid;
  if (pid == (int)0x80000000) return -ESRCH; /* -INT_MIN cannot be negated, as Linux */
  return wait_common(idtype, id, (options & ~WAIT_IGNORED) | WEXITED, ustatus, 0, urusage);
}
long proc_waitid(int idtype, int id, u32 usi, int options, u32 urusage) {
  if (options & ~(WNOHANG | WNOWAIT | WEXITED | WSTOPPED | WCONTINUED | WAIT_IGNORED)) return -EINVAL;
  if (!(options & (WEXITED | WSTOPPED | WCONTINUED))) return -EINVAL;
  if (idtype == P_ALL) id = 0;
  else if (idtype == P_PID) { if (id <= 0) return -EINVAL; }
  else if (idtype == P_PGID) { if (id < 0) return -EINVAL; }
  else if (idtype == 3) return id < 0 ? -EINVAL : -EBADF; /* P_PIDFD: no descriptor is a pidfd yet (the Linux-only interfaces) */
  else return -EINVAL;
  long r = wait_common(idtype, id, options & ~WAIT_IGNORED, 0, usi, urusage);
  return r > 0 ? 0 : r;
}

/* ---- entry points for the host ---- */
EXPORT(set_current) void set_current(int pid) { cur = &procs[pid]; }
EXPORT(proc_attach) void proc_attach(int pid, copy_fn in, copy_fn out, size_fn pages) {
  procs[pid].copy_in = in; procs[pid].copy_out = out; procs[pid].mem_pages = pages;
}
/* the host reports how long the process ran since it was last resumed */
EXPORT(proc_account) void proc_account(int pid, double ms) { procs[pid].cpu_ms += ms; procs[pid].resumed_at = 0; /* parked: not running */ }
EXPORT(proc_resumed) void proc_resumed(int pid, double now) { procs[pid].resumed_at = now; }
EXPORT(block_timeout) double block_timeout(int pid) {
  double t = procs[pid].block_ms;
  procs[pid].block_ms = -1;
  return t > 2147483647.0 ? 2147483647.0 : t; /* the host's timers cannot wait longer */
}
/* the program trapped (out-of-bounds access, unreachable, stack overflow) or failed to load */
EXPORT(proc_crashed) void proc_crashed(int pid, int sig) {
  struct proc *p = &procs[pid];
  if (p->state != P_RUN) return;
  kprintf("[kernel] pid %d (%s) killed by signal %d\n", pid, p->name, sig);
  cur = p; /* it is the one leaving: a terminal it hangs up must not spare someone else */
  proc_exit(p, 256 + sig);
}
