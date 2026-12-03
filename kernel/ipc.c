// SPDX-License-Identifier: GPL-2.0-or-later
/* Inter-process communication beyond pipes and sockets: POSIX message queues and
 * System V message queues and semaphores. Numbers, layouts, limits and errors follow
 * Linux (ipc/mqueue.c, ipc/msg.c, ipc/sem.c). System V shared memory is not here: it
 * needs memory shared between processes, which is an open choice (docs/syscalls/ipc.md).
 *
 * What each one is for, compared with a pipe:
 * - a POSIX queue keeps message boundaries and delivers the highest priority first;
 *   it has a name, survives its creator, and can signal a process when it fills;
 * - a System V queue keeps typed messages: a reader picks by type, so one queue serves
 *   many conversations;
 * - a System V semaphore set changes several counters in one atomic step, and undoes a
 *   process's changes when it dies (SEM_UNDO), which a pipe cannot do.
 *
 * Blocking follows the rest of the kernel: a call that must wait registers on a wait
 * queue and returns block(), and runs again from the start when woken. Nothing is
 * changed before the call knows it will not block, so a retry is always correct. */
#include "kernel.h"

#define IPCMNI 32768          /* ids are seq * IPCMNI + index, as on Linux */
#define MSGMAX 8192           /* largest System V message */
#define MSGMNB 16384          /* default byte limit of a System V queue */
#define MSGMNI 32000
#define SEMMSL 32000          /* semaphores per set */
#define SEMMNI 32000
#define SEMMNS (SEMMNI * SEMMSL)
#define SEMOPM 500            /* operations per semop */
#define SEMVMX 32767
#define SEMAEM SEMVMX
#define MQ_PRIO_MAX 32768
#define MQ_QUEUES_MAX 256     /* /proc/sys/fs/mqueue/queues_max */
#define MQ_MSG_MAX 10         /* msg_max: the most an unprivileged queue may hold */
#define MQ_MSGSIZE_MAX 8192   /* msgsize_max */
#define MQ_HARD_MSGMAX 65536  /* root's ceiling */
#define MQ_HARD_MSGSIZE (16 << 20)
#define MQ_RLIMIT 819200      /* RLIMIT_MSGQUEUE's default; fixed until the kernel has rlimits */
/* Kernel memory never shrinks, so everything this file allocates (queues, messages,
 * semaphore sets, undo records, queue heaps) shares one budget. Linux's limits above stay
 * what programs see; beyond the budget a call fails with the error Linux gives when it
 * runs out: ENOSPC for msgget and semget, ENOMEM for the others. */
#define IPC_MEM_MAX (16u << 20)

static u32 ipc_mem;           /* bytes allocated here, against IPC_MEM_MAX */
static void *ipc_alloc(u32 n, int zero) {
  if (n > IPC_MEM_MAX - ipc_mem) return NULL;
  void *p = zero ? kzalloc(n) : kmalloc(n);
  if (p) ipc_mem += n;
  return p;
}
static void ipc_free(void *p, u32 n) { if (p) { ipc_mem -= n; kfree(p); } }
/* Seconds since 1970 for the stime, rtime, otime and ctime fields, without a call into
 * JavaScript per operation (host_epoch costs about 70 ns, more than a whole mq_send): the
 * host reports the clock at every resume (proc_resumed), and the offset to the wall clock
 * is taken once. The error is how long the process has run since it last resumed, under a
 * time slice (8 ms) in practice. If the wall clock can ever be set, epoch_off must be
 * taken again then (the time area's clock_settime). */
static double epoch_off;
static u32 now_sec(void) {
#ifdef IPC_CLOCK_EACH /* the old way, kept for measuring against */
  return (u32)(host_epoch() / 1000.0);
#endif
  if (!epoch_off) epoch_off = host_epoch() - host_now();
  double ms = cur->resumed_at > 0 ? cur->resumed_at + epoch_off : host_epoch();
  return (u32)(ms / 1000.0);
}
static int is_root(void) { return vfs_enforce < 2 || fscred[cur->pid].euid == 0; }

/* ---- what each process is waiting for: EIDRM after a removal, GETNCNT and GETZCNT,
 * and "is a receiver waiting" for mq_notify ---- */
enum { W_NONE, W_MQRECV, W_MQSEND, W_MSGSND, W_MSGRCV, W_SEMN, W_SEMZ };
/* op: the semop it blocked on; delta: what earlier operations of the same call add to that semaphore */
static struct { void *obj; int id; u16 num; s16 op; s32 delta; u8 kind; u64 nsys; double deadline; } waits[NPROC];
static s16 wait_op;
static s32 wait_delta;
/* The timeout of the wait, in ms (-1: none). These calls keep their deadlines here and not
 * in proc->sleep_until, which every timed call shares: a signal handler's nanosleep would
 * otherwise inherit an interrupted mq_timedreceive's deadline (ipctest "sleepshare"). */
static double wait_ms = -1;
static long wait_on(waitq *q, int kind, void *obj, int id, int num, int restartable) {
  double t = wait_ms;
  wait_ms = -1;
  waits[cur->pid].obj = obj; waits[cur->pid].id = id; waits[cur->pid].num = (u16)num; waits[cur->pid].op = wait_op; waits[cur->pid].delta = wait_delta;
  waits[cur->pid].kind = (u8)kind; waits[cur->pid].nsys = cur->nsys;
  wq_add(q);
  /* System V calls are never restarted after a handler, POSIX queues are (signal(7)) */
  return restartable ? block(t) : block_nr(t);
}
static int sleeping_in(int pid, int kind, void *obj) {
  struct proc *p = &procs[pid];
  return p->state == P_RUN && p->sleeping && waits[pid].kind == kind && waits[pid].obj == obj && waits[pid].nsys == p->nsys;
}
/* The retry of the call that waited on this id. The record lives from the wait until the
 * call ends: done() on every return here, ipc_call_ended() when the signal path ends the
 * call with EINTR without coming back. Counting calls in between does not work: the libc
 * may make a sigtake call, and a handler can run between a wake-up and its retry, and the
 * call then goes on (sys-signals, 2026-12-01). */
static int retry_of(int id) { return waits[cur->pid].kind && waits[cur->pid].id == id; }
static long done(long r) { waits[cur->pid].kind = W_NONE; waits[cur->pid].deadline = 0; wait_ms = -1; return r; }

/* ---- timeouts ---- */
static long read_ts(u32 uts, struct timespec *ts) {
  if (copy_from_user(ts, uts, sizeof *ts)) return -EFAULT;
  return (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) ? -EINVAL : 0;
}
/* 0: go on and wait; -ETIMEDOUT (or the caller's error) when the time is up */
static long arm(const struct timespec *ts, int absolute) {
  double ms = (double)ts->tv_sec * 1000.0 + (double)ts->tv_nsec / 1e6;
  if (absolute) ms -= host_epoch(); /* an absolute deadline needs no state: recomputed on every entry */
  else {
    /* a relative one is kept across the immediate retry of the same wait (System V calls
     * are never restarted after a handler, so no other call comes in between) */
    double now = host_now();
    if (waits[cur->pid].deadline && waits[cur->pid].kind) ms = waits[cur->pid].deadline - now;
    else waits[cur->pid].deadline = now + ms;
  }
  if (ms <= 0) return -ETIMEDOUT;
  wait_ms = ms;
  return 0;
}

/* ---- System V ids and permissions ---- */
struct kipc { struct k_ipc64_perm perm; u32 ctime, idx; };
struct ipcids { struct kipc **o; u16 *seq; u32 cap, used, top, hint; }; /* hint: no free slot below it */
static struct ipcids msg_ids, sem_ids;

static int in_groups(u32 g) {
  struct fscred *c = &fscred[cur->pid];
  if (c->egid == g) return 1;
  for (u32 k = 0; k < c->ngroups; k++) if (c->groups[k] == g) return 1;
  return 0;
}
/* Linux's ipcperms: want is 4 read, 2 write (alter), from the low bits of a mode */
static int ipc_may(struct kipc *k, int want) {
  if (vfs_enforce < 2) return 0;
  struct fscred *c = &fscred[cur->pid];
  if (c->euid == 0) return 0;
  u32 m = k->perm.mode;
  if (c->euid == k->perm.uid || c->euid == k->perm.cuid) m >>= 6;
  else if (in_groups(k->perm.gid) || in_groups(k->perm.cgid)) m >>= 3;
  return (want & ~m & 7) ? -EACCES : 0;
}
static int ipc_owner(struct kipc *k) {
  u32 e = fscred[cur->pid].euid;
  return is_root() || e == k->perm.uid || e == k->perm.cuid;
}
static struct kipc *ipc_get(struct ipcids *t, int id) {
  if (id < 0) return NULL;
  u32 i = (u32)id % IPCMNI;
  return (i < t->cap && t->o[i] && t->seq[i] == (u32)id / IPCMNI) ? t->o[i] : NULL;
}
static int ipc_id(struct ipcids *t, struct kipc *k) { return (int)(t->seq[k->idx] * IPCMNI + k->idx); }
static struct kipc *ipc_find_key(struct ipcids *t, s32 key) {
  for (u32 i = 0; i < t->top; i++) if (t->o[i] && t->o[i]->perm.key == key) return t->o[i];
  return NULL;
}
/* new object in the lowest free slot; returns its id, or -ENOSPC / -ENOMEM */
static int ipc_add(struct ipcids *t, struct kipc *k, u32 max, s32 key, int flg) {
  if (t->used >= max) return -ENOSPC;
  u32 i = t->hint;
  while (i < t->cap && t->o[i]) i++;
  if (i >= IPCMNI) return -ENOSPC;
  if (i == t->cap) {
    u32 n = t->cap ? t->cap * 2 : 16;
    if (n > IPCMNI) n = IPCMNI;
    struct kipc **o = krealloc(t->o, n * sizeof *o);
    if (!o) return -ENOMEM;
    t->o = o;
    u16 *s = krealloc(t->seq, n * sizeof *s);
    if (!s) return -ENOMEM;
    t->seq = s;
    for (u32 j = t->cap; j < n; j++) { t->o[j] = NULL; t->seq[j] = 0; }
    t->cap = n;
  }
  struct fscred *c = &fscred[cur->pid];
  k->perm.key = key;
  k->perm.uid = k->perm.cuid = c->euid;
  k->perm.gid = k->perm.cgid = c->egid;
  k->perm.mode = flg & 0777;
  k->perm.seq = t->seq[i];
  k->ctime = now_sec();
  k->idx = i;
  t->o[i] = k;
  t->hint = i + 1;
  t->used++;
  if (i >= t->top) t->top = i + 1;
  return (int)(t->seq[i] * IPCMNI + i);
}
static void ipc_del(struct ipcids *t, struct kipc *k) {
  u32 i = k->idx;
  t->o[i] = NULL;
  t->seq[i] = (u16)(t->seq[i] + 1);
  t->used--;
  if (i < t->hint) t->hint = i;
  while (t->top && !t->o[t->top - 1]) t->top--;
}
/* the common part of msgget and semget; *make is set when the caller must create */
static long ipc_lookup(struct ipcids *t, s32 key, int flg, struct kipc **out) {
  *out = NULL;
  if (key == IPC_PRIVATE) return 1;
  struct kipc *k = ipc_find_key(t, key);
  if (!k) return (flg & IPC_CREAT) ? 1 : -ENOENT;
  if ((flg & IPC_CREAT) && (flg & IPC_EXCL)) return -EEXIST;
  long e = ipc_may(k, (flg >> 6 | flg >> 3 | flg) & 7); /* every bit asked for in any class */
  if (e) return e;
  *out = k;
  return 0;
}
static void put_perm(struct k_ipc64_perm *d, struct kipc *k) { *d = k->perm; d->pad2 = 0; d->unused1 = d->unused2 = 0; }
static long ipc_set(struct kipc *k, const struct k_ipc64_perm *p) {
  if (!ipc_owner(k)) return -EPERM;
  k->perm.uid = p->uid; k->perm.gid = p->gid;
  k->perm.mode = (k->perm.mode & ~0777u) | (p->mode & 0777);
  k->ctime = now_sec();
  return 0;
}

/* ================= System V message queues ================= */
struct smsg { struct smsg *next; s32 type; u32 len; u8 data[]; };
struct msq {
  struct kipc k;
  struct smsg *head, *tail;
  u32 qbytes, cbytes, qnum, stime, rtime;
  s32 lspid, lrpid;
  waitq rq, wq;
};
static u32 msg_count, msg_bytes;   /* MSG_INFO: messages and bytes queued in all queues */

static long sys_msgget(s32 key, int flg) {
  struct kipc *k;
  long r = ipc_lookup(&msg_ids, key, flg, &k);
  if (r <= 0) return r ? r : ipc_id(&msg_ids, k);
  struct msq *q = ipc_alloc(sizeof *q, 1);
  if (!q) return -ENOSPC;
  q->qbytes = MSGMNB;
  int id = ipc_add(&msg_ids, &q->k, MSGMNI, key, flg);
  if (id < 0) ipc_free(q, sizeof *q);
  return id;
}
static long sys_msgsnd(int id, u32 umsg, u32 sz, int flg) {
  if ((s32)sz < 0 || sz > MSGMAX) return done(-EINVAL);
  struct msq *q = (struct msq *)ipc_get(&msg_ids, id);
  if (!q) return done(retry_of(id) ? -EIDRM : -EINVAL);
  s32 type;
  if (copy_from_user(&type, umsg, 4)) return done(-EFAULT);
  if (type < 1) return done(-EINVAL);
  long e = ipc_may(&q->k, 2);
  if (e) return done(e);
  if (sz && !user_ok(umsg + 4, sz)) return done(-EFAULT); /* Linux copies the text before it looks for room */
  if (sz + q->cbytes > q->qbytes || q->qnum + 1 > q->qbytes) {
    if (flg & IPC_NOWAIT) return done(-EAGAIN);
    return wait_on(&q->wq, W_MSGSND, q, id, 0, 0);
  }
  struct smsg *m = ipc_alloc(sizeof *m + sz, 0);
  if (!m) return done(-ENOMEM);
  if (copy_from_user(m->data, umsg + 4, sz)) { ipc_free(m, sizeof *m + sz); return done(-EFAULT); }
  m->next = NULL; m->type = type; m->len = sz;
  if (q->tail) q->tail->next = m; else q->head = m;
  q->tail = m;
  q->qnum++; q->cbytes += sz; q->lspid = cur->pid; q->stime = now_sec();
  msg_count++; msg_bytes += sz;
  wq_wake(&q->rq);
  return done(0);
}
static int msg_match(struct smsg *m, s32 want, int flg) {
  if (want == 0) return 1;
  if (want > 0) return (flg & MSG_EXCEPT) ? m->type != want : m->type == want;
  return 0; /* negative types are handled by the caller: lowest type <= -want */
}
static long sys_msgrcv(int id, u32 umsg, u32 sz, s32 want, int flg) {
  if ((s32)sz < 0 || id < 0) return done(-EINVAL);
  if (flg & MSG_COPY) return done(-ENOSYS); /* as a Linux kernel without CONFIG_CHECKPOINT_RESTORE */
  struct msq *q = (struct msq *)ipc_get(&msg_ids, id);
  if (!q) return done(retry_of(id) ? -EIDRM : -EINVAL);
  long e = ipc_may(&q->k, 4);
  if (e) return done(e);
  struct smsg *m = NULL, *prev = NULL;
  if (want >= 0) {
    for (struct smsg *p = NULL, *x = q->head; x; p = x, x = x->next) if (msg_match(x, want, flg)) { m = x; prev = p; break; }
  } else { /* the first message with the lowest type not above -want */
    s32 lim = want == (s32)0x80000000 ? 0x7fffffff : -want;
    for (struct smsg *p = NULL, *x = q->head; x; p = x, x = x->next)
      if (x->type <= lim && (!m || x->type < m->type)) { m = x; prev = p; if (x->type == 1) break; }
  }
  if (!m) {
    if (flg & IPC_NOWAIT) return done(-ENOMSG);
    return wait_on(&q->rq, W_MSGRCV, q, id, 0, 0);
  }
  u32 n = m->len;
  if (n > sz) { if (!(flg & MSG_NOERROR)) return done(-E2BIG); n = sz; }
  if (!user_ok(umsg, 4 + n)) return done(-EFAULT); /* checked first: a fault must not lose the message */
  copy_to_user(umsg, &m->type, 4);
  copy_to_user(umsg + 4, m->data, n);
  if (prev) prev->next = m->next; else q->head = m->next;
  if (q->tail == m) q->tail = prev;
  q->qnum--; q->cbytes -= m->len; q->lrpid = cur->pid; q->rtime = now_sec();
  msg_count--; msg_bytes -= m->len;
  ipc_free(m, sizeof *m + m->len);
  wq_wake(&q->wq);
  return done((long)n);
}
static void msq_free(struct msq *q) {
  ipc_del(&msg_ids, &q->k);
  for (struct smsg *m = q->head, *n; m; m = n) { n = m->next; msg_count--; msg_bytes -= m->len; ipc_free(m, sizeof *m + m->len); }
  wq_wake(&q->rq); wq_wake(&q->wq); /* waiters retry and get EIDRM */
  ipc_free(q, sizeof *q);
}
static long sys_msgctl(int id, int cmd, u32 ubuf) {
  cmd &= ~IPC_64;
  if (cmd == IPC_INFO || cmd == MSG_INFO) {
    struct k_msginfo mi;
    memset(&mi, 0, sizeof mi);
    mi.msgmax = MSGMAX; mi.msgmnb = MSGMNB; mi.msgmni = MSGMNI; mi.msgssz = 16; mi.msgseg = 0xffff;
    if (cmd == MSG_INFO) { mi.msgpool = (s32)msg_ids.used; mi.msgmap = (s32)msg_count; mi.msgtql = (s32)msg_bytes; }
    else { mi.msgpool = MSGMNI * MSGMNB / 1024; mi.msgmap = MSGMNI * MSGMNB / 16; mi.msgtql = MSGMNB; }
    if (copy_to_user(ubuf, &mi, sizeof mi)) return -EFAULT;
    return msg_ids.top ? (long)msg_ids.top - 1 : 0;
  }
  struct msq *q;
  if (cmd == MSG_STAT || cmd == MSG_STAT_ANY) { /* id is an index here */
    q = (id >= 0 && (u32)id < msg_ids.top) ? (struct msq *)msg_ids.o[id] : NULL;
    if (!q) return -EINVAL;
  } else {
    q = (struct msq *)ipc_get(&msg_ids, id);
    if (!q) return -EINVAL;
  }
  if (cmd == IPC_STAT || cmd == MSG_STAT || cmd == MSG_STAT_ANY) {
    if (cmd != MSG_STAT_ANY) { long e = ipc_may(&q->k, 4); if (e) return e; }
    struct k_msqid64_ds d;
    memset(&d, 0, sizeof d);
    put_perm(&d.msg_perm, &q->k);
    d.msg_stime = q->stime; d.msg_rtime = q->rtime; d.msg_ctime = q->k.ctime;
    d.msg_cbytes = q->cbytes; d.msg_qnum = q->qnum; d.msg_qbytes = q->qbytes;
    d.msg_lspid = q->lspid; d.msg_lrpid = q->lrpid;
    if (copy_to_user(ubuf, &d, sizeof d)) return -EFAULT;
    return cmd == IPC_STAT ? 0 : ipc_id(&msg_ids, &q->k);
  }
  if (cmd == IPC_SET) {
    struct k_msqid64_ds d;
    if (copy_from_user(&d, ubuf, sizeof d)) return -EFAULT;
    if (!ipc_owner(&q->k)) return -EPERM;
    if (d.msg_qbytes > MSGMNB && !is_root()) return -EPERM;
    long e = ipc_set(&q->k, &d.msg_perm);
    if (e) return e;
    q->qbytes = d.msg_qbytes;
    wq_wake(&q->wq); /* more room, maybe */
    return 0;
  }
  if (cmd == IPC_RMID) {
    if (!ipc_owner(&q->k)) return -EPERM;
    msq_free(q);
    return 0;
  }
  return -EINVAL;
}

/* ================= System V semaphores ================= */
struct sem { u16 val, pid; };
struct semset {
  struct kipc k;
  u32 nsems, otime;
  waitq q;
  struct sem s[];
};
/* SEM_UNDO: per process, one record per set it changed with that flag */
struct semundo { struct semundo *next; int id; u32 nsems; s16 adj[]; };
static struct semundo *undos[NPROC];
static u32 sem_total;        /* semaphores in all sets, for SEMMNS and SEM_INFO */

/* Wake only the waiters that can now get past the operation they blocked on. One that
 * cannot is left asleep: if that operation still fails, its whole array would. This keeps a
 * post on one semaphore from resuming every process asleep on the set (each resume is a
 * switch of a few microseconds). Anything not asleep here, as recorded, is woken as before. */
static void sem_wake(struct semset *s) {
#ifdef IPC_WAKE_ALL /* the old behaviour, kept for measuring against */
  wq_wake(&s->q); return;
#endif
  u64 m = s->q, keep = 0;
  for (int pid = 0; m; pid++, m >>= 1) {
    if (!(m & 1)) continue;
    int v = waits[pid].num < s->nsems ? s->s[waits[pid].num].val + waits[pid].delta : 0;
    if (sleeping_in(pid, W_SEMN, s) && waits[pid].num < s->nsems && v + waits[pid].op < 0) { keep |= 1ull << pid; continue; }
    if (sleeping_in(pid, W_SEMZ, s) && waits[pid].num < s->nsems && v != 0) { keep |= 1ull << pid; continue; }
    host_wake(pid);
  }
  s->q = keep;
}
static long sys_semget(s32 key, int nsems, int flg) {
  if (nsems < 0 || nsems > SEMMSL) return -EINVAL;
  struct kipc *k;
  long r = ipc_lookup(&sem_ids, key, flg, &k);
  if (r < 0) return r;
  if (!r) return nsems > (int)((struct semset *)k)->nsems ? -EINVAL : ipc_id(&sem_ids, k);
  if (nsems == 0) return -EINVAL;
  if (sem_total + (u32)nsems > SEMMNS) return -ENOSPC;
  struct semset *s = ipc_alloc(sizeof *s + (u32)nsems * sizeof(struct sem), 1);
  if (!s) return -ENOSPC;
  s->nsems = (u32)nsems;
  int id = ipc_add(&sem_ids, &s->k, SEMMNI, key, flg);
  if (id < 0) { ipc_free(s, sizeof *s + (u32)nsems * sizeof(struct sem)); return id; }
  sem_total += (u32)nsems;
  return id;
}
static struct semundo *undo_find(int pid, int id) {
  for (struct semundo *u = undos[pid]; u; u = u->next) if (u->id == id) return u;
  return NULL;
}
static void undo_clear_sem(int id, int num) { /* SETVAL, SETALL: everyone's adjustment goes */
  for (int p = 0; p < NPROC; p++)
    for (struct semundo *u = undos[p]; u; u = u->next)
      if (u->id == id) { if (num < 0) memset(u->adj, 0, u->nsems * sizeof u->adj[0]); else if ((u32)num < u->nsems) u->adj[num] = 0; }
}
static long sys_semtimedop(int id, u32 usops, u32 nsops, u32 uts) {
  if (id < 0 || (s32)nsops < 1) return done(-EINVAL);
  if (nsops > SEMOPM) return done(-E2BIG);
  struct timespec ts;
  if (uts) { long e = read_ts(uts, &ts); if (e) return done(e); }
  struct k_sembuf fast[16], *ops = nsops <= 16 ? fast : kmalloc(nsops * sizeof *ops);
  if (!ops) return done(-ENOMEM);
  long r = 0;
  if (copy_from_user(ops, usops, nsops * sizeof *ops)) { r = -EFAULT; goto out; }
  struct semset *s = (struct semset *)ipc_get(&sem_ids, id);
  if (!s) { r = retry_of(id) ? -EIDRM : -EINVAL; goto out; }
  int alter = 0, undo = 0;
  for (u32 i = 0; i < nsops; i++) {
    if (ops[i].sem_num >= s->nsems) { r = -EFBIG; goto out; }
    if (ops[i].sem_op) alter = 1;
    if (ops[i].sem_flg & SEM_UNDO) undo = 1;
  }
  if ((r = ipc_may(&s->k, alter ? 2 : 4))) goto out;
  struct semundo *u = NULL;
  if (undo && !(u = undo_find(cur->pid, id))) { /* made before anything changes: it may fail */
    u = ipc_alloc(sizeof *u + s->nsems * sizeof u->adj[0], 1);
    if (!u) { r = -ENOMEM; goto out; }
    u->id = id; u->nsems = s->nsems; u->next = undos[cur->pid]; undos[cur->pid] = u;
  }
  /* Try the whole array, in order, as Linux does: each operation sees the values the
   * earlier ones of this call left. Nothing is written until all of them can proceed. */
  for (u32 i = 0; i < nsops; i++) {
    struct k_sembuf *o = &ops[i];
    int v = s->s[o->sem_num].val, a = u ? u->adj[o->sem_num] : 0;
    for (u32 j = 0; j < i; j++)
      if (ops[j].sem_num == o->sem_num) { v += ops[j].sem_op; if (ops[j].sem_flg & SEM_UNDO) a -= ops[j].sem_op; }
    if (o->sem_op > 0) {
      if (v + o->sem_op > SEMVMX) { r = -ERANGE; goto out; }
    } else if ((o->sem_op < 0 && v + o->sem_op < 0) || (o->sem_op == 0 && v != 0)) {
      if (o->sem_flg & IPC_NOWAIT) { r = -EAGAIN; goto out; }
      if (uts && arm(&ts, 0)) { r = -EAGAIN; goto out; } /* semtimedop's timeout is EAGAIN */
      int num = o->sem_num, kind = o->sem_op ? W_SEMN : W_SEMZ;
      wait_op = o->sem_op; wait_delta = v - s->s[num].val;
      if (ops != fast) kfree(ops);
      return wait_on(&s->q, kind, s, id, num, 0);
    }
    if ((o->sem_flg & SEM_UNDO) && (a - o->sem_op < -SEMAEM - 1 || a - o->sem_op > SEMAEM)) { r = -ERANGE; goto out; }
  }
  for (u32 i = 0; i < nsops; i++) { /* commit */
    struct k_sembuf *o = &ops[i];
    s->s[o->sem_num].val = (u16)(s->s[o->sem_num].val + o->sem_op);
    s->s[o->sem_num].pid = (u16)cur->pid;
    if (o->sem_flg & SEM_UNDO) u->adj[o->sem_num] = (s16)(u->adj[o->sem_num] - o->sem_op);
  }
  s->otime = now_sec();
  if (alter) sem_wake(s);
out:
  if (ops != fast) kfree(ops);
  return done(r);
}
static void semset_free(struct semset *s, int id) {
  for (int p = 0; p < NPROC; p++) /* adjustments for a set that is gone are dropped */
    for (struct semundo **pu = &undos[p]; *pu;) {
      struct semundo *u = *pu;
      if (u->id == id) { *pu = u->next; ipc_free(u, sizeof *u + u->nsems * sizeof u->adj[0]); } else pu = &u->next;
    }
  ipc_del(&sem_ids, &s->k);
  sem_total -= s->nsems;
  wq_wake(&s->q); /* waiters retry and get EIDRM */
  ipc_free(s, sizeof *s + s->nsems * sizeof(struct sem));
}
static int sem_count(struct semset *s, int num, int kind) { /* GETNCNT, GETZCNT */
  int n = 0;
  for (int p = 1; p < NPROC; p++) if (sleeping_in(p, kind, s) && waits[p].num == num) n++;
  return n;
}
static long sys_semctl(int id, int num, int cmd, u32 arg) {
  cmd &= ~IPC_64;
  if (cmd == IPC_INFO || cmd == SEM_INFO) {
    struct k_seminfo si;
    si.semmni = SEMMNI; si.semmns = SEMMNS; si.semmsl = SEMMSL; si.semopm = SEMOPM;
    si.semvmx = SEMVMX; si.semume = SEMOPM; si.semmnu = SEMMNS; si.semmap = SEMMNS;
    si.semusz = 20; si.semaem = SEMAEM;
    if (cmd == SEM_INFO) { si.semusz = (s32)sem_ids.used; si.semaem = (s32)sem_total; }
    if (copy_to_user(arg, &si, sizeof si)) return -EFAULT;
    return sem_ids.top ? (long)sem_ids.top - 1 : 0;
  }
  struct semset *s;
  if (cmd == SEM_STAT || cmd == SEM_STAT_ANY) {
    s = (id >= 0 && (u32)id < sem_ids.top) ? (struct semset *)sem_ids.o[id] : NULL;
  } else s = (struct semset *)ipc_get(&sem_ids, id);
  if (!s) return -EINVAL;
  int realid = ipc_id(&sem_ids, &s->k);
  long e;
  switch (cmd) {
  case IPC_STAT: case SEM_STAT: case SEM_STAT_ANY: {
    if (cmd != SEM_STAT_ANY && (e = ipc_may(&s->k, 4))) return e;
    struct k_semid64_ds d;
    memset(&d, 0, sizeof d);
    put_perm(&d.sem_perm, &s->k);
    d.sem_otime = s->otime; d.sem_ctime = s->k.ctime; d.sem_nsems = s->nsems;
    if (copy_to_user(arg, &d, sizeof d)) return -EFAULT;
    return cmd == IPC_STAT ? 0 : realid;
  }
  case IPC_SET: {
    struct k_semid64_ds d;
    if (copy_from_user(&d, arg, sizeof d)) return -EFAULT;
    return ipc_set(&s->k, &d.sem_perm);
  }
  case IPC_RMID:
    if (!ipc_owner(&s->k)) return -EPERM;
    semset_free(s, realid);
    return 0;
  case GETALL: case SETALL: {
    if ((e = ipc_may(&s->k, cmd == GETALL ? 4 : 2))) return e;
    u32 n = s->nsems * 2;
    u16 *v = kmalloc(n);
    if (!v) return -ENOMEM;
    if (cmd == GETALL) {
      for (u32 i = 0; i < s->nsems; i++) v[i] = s->s[i].val;
      e = copy_to_user(arg, v, n) ? -EFAULT : 0;
    } else if (copy_from_user(v, arg, n)) e = -EFAULT;
    else {
      e = 0;
      for (u32 i = 0; i < s->nsems; i++) if (v[i] > SEMVMX) e = -ERANGE;
      if (!e) {
        for (u32 i = 0; i < s->nsems; i++) { s->s[i].val = v[i]; s->s[i].pid = (u16)cur->pid; }
        undo_clear_sem(realid, -1);
        s->k.ctime = now_sec();
        sem_wake(s);
      }
    }
    kfree(v);
    return e;
  }
  }
  if (num < 0 || (u32)num >= s->nsems) return -EINVAL;
  switch (cmd) {
  case GETVAL: case GETPID: case GETNCNT: case GETZCNT:
    if ((e = ipc_may(&s->k, 4))) return e;
    return cmd == GETVAL ? s->s[num].val : cmd == GETPID ? s->s[num].pid : sem_count(s, num, cmd == GETNCNT ? W_SEMN : W_SEMZ);
  case SETVAL:
    if ((e = ipc_may(&s->k, 2))) return e;
    if ((s32)arg < 0 || (s32)arg > SEMVMX) return -ERANGE;
    s->s[num].val = (u16)arg; s->s[num].pid = (u16)cur->pid;
    undo_clear_sem(realid, num);
    s->k.ctime = now_sec();
    sem_wake(s);
    return 0;
  }
  return -EINVAL;
}
/* exit: apply the process's SEM_UNDO adjustments, clamped as Linux does */
static void sem_exit(struct proc *p) {
  for (struct semundo *u = undos[p->pid], *n; u; u = n) {
    n = u->next;
    struct semset *s = (struct semset *)ipc_get(&sem_ids, u->id);
    if (s) {
      int changed = 0;
      for (u32 i = 0; i < u->nsems && i < s->nsems; i++) {
        if (!u->adj[i]) continue;
        int v = s->s[i].val + u->adj[i];
        s->s[i].val = (u16)(v < 0 ? 0 : v > SEMVMX ? SEMVMX : v);
        s->s[i].pid = (u16)p->pid;
        changed = 1;
      }
      if (changed) { s->otime = now_sec(); sem_wake(s); }
    }
    ipc_free(u, sizeof *u + u->nsems * sizeof u->adj[0]);
  }
  undos[p->pid] = NULL;
}

/* ================= POSIX message queues ================= */
struct mqmsg { u32 prio, seq, len; u8 data[]; };
struct mq {
  struct mq *next;
  u32 mode, uid, gid, charge_uid, charge;
  s32 refs;             /* open descriptions */
  u8 unlinked;
  s32 maxmsg, msgsize, cur;
  u32 bytes, seq;
  struct mqmsg **heap;  /* highest priority first, then oldest first */
  u32 heapcap;
  waitq rq, wq;
  int npid;             /* mq_notify registration: the process, or 0 */
  struct k_sigevent ev;
  char name[];
};
static struct mq *mqs;
static u32 mq_count;
/* RLIMIT_MSGQUEUE accounting: one record per user that has queues, freed with the last one */
struct mqcharge { struct mqcharge *next; u32 uid, bytes; };
static struct mqcharge *charges;
static struct mqcharge *charge_of(u32 uid, int make) {
  for (struct mqcharge *c = charges; c; c = c->next) if (c->uid == uid) return c;
  if (!make) return NULL;
  struct mqcharge *c = ipc_alloc(sizeof *c, 1);
  if (c) { c->uid = uid; c->next = charges; charges = c; }
  return c;
}
static void charge_drop(struct mqcharge *c, u32 n) {
  c->bytes -= n;
  if (c->bytes) return;
  for (struct mqcharge **pc = &charges; *pc; pc = &(*pc)->next) if (*pc == c) { *pc = c->next; ipc_free(c, sizeof *c); return; }
}
static int before(struct mqmsg *a, struct mqmsg *b) { return a->prio > b->prio || (a->prio == b->prio && a->seq < b->seq); }
static void heap_up(struct mq *q, u32 i) {
  while (i) {
    u32 p = (i - 1) / 2;
    if (!before(q->heap[i], q->heap[p])) break;
    struct mqmsg *t = q->heap[i]; q->heap[i] = q->heap[p]; q->heap[p] = t; i = p;
  }
}
static void heap_down(struct mq *q) {
  u32 i = 0, n = (u32)q->cur;
  for (;;) {
    u32 l = 2 * i + 1, r = l + 1, m = i;
    if (l < n && before(q->heap[l], q->heap[m])) m = l;
    if (r < n && before(q->heap[r], q->heap[m])) m = r;
    if (m == i) return;
    struct mqmsg *t = q->heap[i]; q->heap[i] = q->heap[m]; q->heap[m] = t; i = m;
  }
}
static void mq_free(struct mq *q) {
  for (s32 i = 0; i < q->cur; i++) ipc_free(q->heap[i], sizeof(struct mqmsg) + q->heap[i]->len);
  ipc_free(q->heap, q->heapcap * sizeof *q->heap);
  struct mqcharge *c = charge_of(q->charge_uid, 0);
  if (c) charge_drop(c, q->charge);
  mq_count--;
  ipc_free(q, sizeof *q + (u32)strlen(q->name) + 1);
}
static void mq_unnotify(struct mq *q) { q->npid = 0; }

static long mq_read(struct file *f, u32 ubuf, u32 len) { /* the status line Linux's mqueue files show */
  struct mq *q = f->priv;
  char line[80];
  int n = snprintf(line, sizeof line, "QSIZE:%-10u NOTIFY:%-5d SIGNO:%-5d NOTIFY_PID:%-6d\n",
                   q->bytes, q->npid ? q->ev.notify : 0, q->npid && q->ev.notify == SIGEV_SIGNAL ? q->ev.signo : 0, q->npid);
  if (f->off >= (u32)n) return 0;
  if (len > (u32)n - f->off) len = (u32)n - f->off;
  if (copy_to_user(ubuf, line + f->off, len)) return -EFAULT;
  f->off += len;
  return len;
}
static int mq_poll(struct file *f, int add) {
  struct mq *q = f->priv;
  int m = (q->cur ? POLLIN : 0) | (q->cur < q->maxmsg ? POLLOUT : 0);
  if (add) { if (!(m & POLLIN)) wq_add(&q->rq); if (!(m & POLLOUT)) wq_add(&q->wq); }
  return m;
}
static void mq_close(struct file *f) {
  struct mq *q = f->priv;
  if (--q->refs == 0 && q->unlinked) mq_free(q);
}
static const struct fops mq_fops = {mq_read, NULL, mq_poll, mq_close, NULL};

static long mq_name(u32 uname, char *name) {
  long n = str_from_user(name, uname, VFS_NAME_MAX + 1);
  if (n == -ENAMETOOLONG) return -ENAMETOOLONG;
  if (n < 0) return n;
  if (n == 0) return -ENOENT;
  for (long i = 0; i < n; i++) if (name[i] == '/') return -EACCES;
  if (!strcmp(name, ".") || !strcmp(name, "..")) return -EACCES;
  return n;
}
static struct mq *mq_lookup(const char *name) {
  for (struct mq *q = mqs; q; q = q->next) if (!strcmp(q->name, name)) return q;
  return NULL;
}
/* the queue's mode against the caller's file system ids, like any file */
static int mq_may(struct mq *q, int want) {
  struct inode i;
  memset(&i, 0, sizeof i);
  i.mode = S_IFREG | q->mode; i.uid = q->uid; i.gid = q->gid;
  return vfs_may(&i, want);
}
static long sys_mq_open(u32 uname, int oflag, u32 mode, u32 uattr) {
  char name[VFS_NAME_MAX + 1];
  long n = mq_name(uname, name);
  if (n < 0) return n;
  int acc = oflag & O_ACCMODE;
  if (acc == O_ACCMODE) return -EINVAL;
  int want = acc == O_RDONLY ? 4 : acc == O_WRONLY ? 2 : 6;
  struct mq *q = mq_lookup(name);
  if (q) {
    if ((oflag & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL)) return -EEXIST;
    long e = mq_may(q, want);
    if (e) return e;
  } else {
    if (!(oflag & O_CREAT)) return -ENOENT;
    struct k_mq_attr a = {0, MQ_MSG_MAX, MQ_MSGSIZE_MAX, 0, {0}};
    if (uattr) {
      if (copy_from_user(&a, uattr, sizeof a)) return -EFAULT;
      if (a.mq_maxmsg <= 0 || a.mq_msgsize <= 0) return -EINVAL;
      if (!is_root() && (a.mq_maxmsg > MQ_MSG_MAX || a.mq_msgsize > MQ_MSGSIZE_MAX)) return -EINVAL;
      if (a.mq_maxmsg > MQ_HARD_MSGMAX || a.mq_msgsize > MQ_HARD_MSGSIZE) return -EINVAL;
    }
    if (mq_count >= MQ_QUEUES_MAX && !is_root()) return -ENFILE;
    struct fscred *c = &fscred[cur->pid];
    /* Linux charges the worst case at creation; 16 bytes stand for its per-message overhead */
    u64 charge = (u64)a.mq_maxmsg * ((u64)a.mq_msgsize + 16);
    struct mqcharge *have = charge_of(c->euid, 1);
    if (!have) return -ENOMEM;
    if (charge + have->bytes > MQ_RLIMIT) { charge_drop(have, 0); return -EMFILE; }
    /* Linux's /dev/mqueue is mode 1777: anyone may create a queue there */
    q = ipc_alloc(sizeof *q + (u32)n + 1, 1);
    if (!q) { charge_drop(have, 0); return -ENOMEM; }
    memcpy(q->name, name, (u32)n + 1);
    q->mode = mode & 07777 & ~c->umask;
    q->uid = c->fsuid; q->gid = c->fsgid;
    q->maxmsg = a.mq_maxmsg; q->msgsize = a.mq_msgsize;
    q->charge_uid = c->euid; q->charge = (u32)charge;
    have->bytes += (u32)charge;
    q->next = mqs; mqs = q;
    mq_count++;
  }
  /* if this fails, a queue this call just made stays under its name, as on Linux */
  struct file *f = file_new(&mq_fops, NULL, acc | (oflag & O_NONBLOCK), q);
  if (!f) return -ENOMEM;
  int fd = fd_alloc(cur, f, 0);
  if (fd < 0) { kfree(f); return fd; }
  q->refs++;
  cur->cloexec[fd] = 1; /* always, as Linux: POSIX says exec closes queue descriptors */
  return fd;
}
static long sys_mq_unlink(u32 uname) {
  char name[VFS_NAME_MAX + 1];
  long n = mq_name(uname, name);
  if (n < 0) return n;
  struct mq **pp = &mqs;
  while (*pp && strcmp((*pp)->name, name)) pp = &(*pp)->next;
  if (!*pp) return -ENOENT;
  struct mq *q = *pp;
  /* the directory is sticky (1777): only the queue's owner or root removes it */
  struct fscred *c = &fscred[cur->pid];
  if (vfs_enforce >= 2 && c->fsuid != 0 && c->fsuid != q->uid) return -EPERM;
  *pp = q->next;
  q->unlinked = 1;
  if (!q->refs) mq_free(q);
  return 0;
}
static struct mq *mq_fd(int fd, struct file **fp) {
  struct file *f = fd_get(fd);
  if (!f || f->ops != &mq_fops) return NULL;
  *fp = f;
  return f->priv;
}
/* a message arrived in an empty queue and nobody is waiting to receive it */
static void mq_notify_now(struct mq *q) {
  if (!q->npid || q->cur != 1) return;
  for (int p = 1; p < NPROC; p++) if (sleeping_in(p, W_MQRECV, q)) return;
  struct proc *t = &procs[q->npid];
  if (t->state == P_RUN && q->ev.notify == SIGEV_SIGNAL)
    sig_send(t, q->ev.signo, SI_MESGQ, cur->pid, (int)q->ev.value); /* the value travels where si_value sits in Linux's siginfo */
  mq_unnotify(q); /* a registration is used once */
}
static long sys_mq_timedsend(int fd, u32 ubuf, u32 len, u32 prio, u32 uts) {
  struct file *f;
  if (prio >= MQ_PRIO_MAX) return done(-EINVAL); /* Linux's order: priority, timeout, descriptor, size */
  struct timespec ts;
  if (uts) { long e = read_ts(uts, &ts); if (e) return done(e); }
  struct mq *q = mq_fd(fd, &f);
  if (!q || (f->flags & O_ACCMODE) == O_RDONLY) return done(-EBADF);
  if (len > (u32)q->msgsize) return done(-EMSGSIZE);
  if (len && !user_ok(ubuf, len)) return done(-EFAULT); /* Linux copies the message before it looks for room */
  if (q->cur >= q->maxmsg) {
    if (f->flags & O_NONBLOCK) return done(-EAGAIN);
    if (uts && arm(&ts, 1)) return done(-ETIMEDOUT);
    return wait_on(&q->wq, W_MQSEND, q, fd, 0, 1);
  }
  if ((u32)q->cur >= q->heapcap) {
    u32 cap = q->heapcap ? q->heapcap * 2 : 4;
    if (cap > (u32)q->maxmsg) cap = (u32)q->maxmsg;
    if ((cap - q->heapcap) * sizeof *q->heap > IPC_MEM_MAX - ipc_mem) return done(-ENOMEM);
    struct mqmsg **h = krealloc(q->heap, cap * sizeof *h);
    if (!h) return done(-ENOMEM);
    ipc_mem += (cap - q->heapcap) * sizeof *h;
    q->heap = h; q->heapcap = cap;
  }
  struct mqmsg *m = ipc_alloc(sizeof *m + len, 0);
  if (!m) return done(-ENOMEM);
  if (copy_from_user(m->data, ubuf, len)) { ipc_free(m, sizeof *m + len); return done(-EFAULT); }
  m->prio = prio; m->seq = q->seq++; m->len = len;
  q->heap[q->cur] = m;
  heap_up(q, (u32)q->cur++);
  q->bytes += len;
  mq_notify_now(q);
  wq_wake(&q->rq);
  return done(0);
}
static long sys_mq_timedreceive(int fd, u32 ubuf, u32 len, u32 uprio, u32 uts) {
  struct file *f;
  struct mq *q = mq_fd(fd, &f);
  struct timespec ts;
  if (uts) { long e = read_ts(uts, &ts); if (e) return done(e); }
  if (!q || (f->flags & O_ACCMODE) == O_WRONLY) return done(-EBADF);
  if (len < (u32)q->msgsize) return done(-EMSGSIZE);
  if (!q->cur) {
    if (f->flags & O_NONBLOCK) return done(-EAGAIN);
    if (uts && arm(&ts, 1)) return done(-ETIMEDOUT);
    return wait_on(&q->rq, W_MQRECV, q, fd, 0, 1);
  }
  struct mqmsg *m = q->heap[0];
  /* both ranges checked first: a fault must not lose the message */
  if (!user_ok(ubuf, m->len ? m->len : 1) || (uprio && !user_ok(uprio, 4))) return done(-EFAULT);
  copy_to_user(ubuf, m->data, m->len);
  if (uprio) copy_to_user(uprio, &m->prio, 4);
  q->heap[0] = q->heap[--q->cur];
  heap_down(q);
  q->bytes -= m->len;
  long n = (long)m->len;
  ipc_free(m, sizeof *m + m->len);
  wq_wake(&q->wq);
  return done(n);
}
static long sys_mq_notify(int fd, u32 usev) {
  struct file *f;
  struct mq *q = mq_fd(fd, &f);
  struct k_sigevent ev;
  if (usev && copy_from_user(&ev, usev, sizeof ev)) return -EFAULT;
  if (!q) return -EBADF;
  if (!usev) { if (q->npid == cur->pid) mq_unnotify(q); return 0; }
  if (ev.notify == SIGEV_SIGNAL) { if (ev.signo <= 0 || ev.signo > 64) return -EINVAL; }
  else if (ev.notify != SIGEV_NONE) return -EINVAL; /* SIGEV_THREAD is the libc's job (needs threads) */
  if (q->npid && procs[q->npid].state == P_RUN) return -EBUSY;
  q->npid = cur->pid; q->ev = ev;
  return 0;
}
static long sys_mq_getsetattr(int fd, u32 unew, u32 uold) {
  struct file *f;
  struct mq *q = mq_fd(fd, &f);
  struct k_mq_attr a;
  if (unew) {
    if (copy_from_user(&a, unew, sizeof a)) return -EFAULT;
    if (a.mq_flags & ~O_NONBLOCK) return -EINVAL;
  }
  if (!q) return -EBADF;
  if (uold) {
    struct k_mq_attr o;
    memset(&o, 0, sizeof o);
    o.mq_flags = f->flags & O_NONBLOCK; o.mq_maxmsg = q->maxmsg; o.mq_msgsize = q->msgsize; o.mq_curmsgs = q->cur;
    if (copy_to_user(uold, &o, sizeof o)) return -EFAULT;
  }
  if (unew) f->flags = (f->flags & ~O_NONBLOCK) | (a.mq_flags & O_NONBLOCK);
  return 0;
}

/* ================= entry points ================= */
/* close(2) of one descriptor, as Linux's mqueue flush: the owner of a registration loses
 * it when it closes any descriptor of that queue, even one a forked child still shares */
void ipc_close_fd(struct file *f) {
  if (f->ops != &mq_fops) return;
  struct mq *q = f->priv;
  if (q->npid == cur->pid) mq_unnotify(q);
}
/* The signal path ended a call with EINTR without running it again: its wait is over. */
void ipc_call_ended(struct proc *p) { waits[p->pid].kind = W_NONE; waits[p->pid].deadline = 0; }
/* proc_exit: SEM_UNDO, and registrations and waits of a process that is gone */
void ipc_proc_exit(struct proc *p) {
  sem_exit(p);
  for (struct mq *q = mqs; q; q = q->next) if (q->npid == p->pid) mq_unnotify(q);
  waits[p->pid].kind = W_NONE;
}
long ipc_syscall(long nr, long a, long b, long c, long d, long e) {
  switch (nr) {
  case SYS_mq_open: return sys_mq_open(a, b, c, d);
  case SYS_mq_unlink: return sys_mq_unlink(a);
  case SYS_mq_timedsend: return sys_mq_timedsend(a, b, c, d, e);
  case SYS_mq_timedreceive: return sys_mq_timedreceive(a, b, c, d, e);
  case SYS_mq_notify: return sys_mq_notify(a, b);
  case SYS_mq_getsetattr: return sys_mq_getsetattr(a, b, c);
  case SYS_msgget: return sys_msgget(a, b);
  case SYS_msgctl: return sys_msgctl(a, b, c);
  case SYS_msgrcv: return sys_msgrcv(a, b, c, d, e);
  case SYS_msgsnd: return sys_msgsnd(a, b, c, d);
  case SYS_semget: return sys_semget(a, b, c);
  case SYS_semctl: return sys_semctl(a, b, c, d);
  case SYS_semtimedop: return sys_semtimedop(a, b, c, d);
  case SYS_semop: return sys_semtimedop(a, b, c, 0);
  }
  return -ENOSYS; /* shmget, shmctl, shmat, shmdt: shared memory is an open choice */
}
