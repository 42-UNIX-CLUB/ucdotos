// SPDX-License-Identifier: GPL-2.0-or-later
/* POSIX message queues and System V IPC: thin wrappers over the kernel's calls
 * (kernel/ipc.c). The *ctl calls convert between the kernel's 32-bit layouts, where a
 * time is two halves, and the public structures with a 64-bit time_t. */
#include <mqueue.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

static time_t t64(u32 lo, u32 hi) { return (time_t)(((u64)hi << 32) | lo); }
static void perm_out(struct ipc_perm *d, const struct k_ipc64_perm *s) {
  d->__key = s->key; d->uid = s->uid; d->gid = s->gid; d->cuid = s->cuid; d->cgid = s->cgid;
  d->mode = s->mode; d->__seq = s->seq;
}
static void perm_in(struct k_ipc64_perm *d, const struct ipc_perm *s) {
  memset(d, 0, sizeof *d);
  d->key = s->__key; d->uid = s->uid; d->gid = s->gid; d->cuid = s->cuid; d->cgid = s->cgid;
  d->mode = s->mode; d->seq = s->__seq;
}

key_t ftok(const char *path, int id) { /* glibc's formula */
  struct stat st;
  if (stat(path, &st) < 0) return -1;
  return (key_t)((st.st_ino & 0xffff) | ((st.st_dev & 0xff) << 16) | ((u32)(id & 0xff) << 24));
}

/* ---- System V message queues ---- */
int msgget(key_t key, int flags) { return (int)__sysret(__syscall2(SYS_msgget, key, flags)); }
int msgsnd(int id, const void *msg, size_t size, int flags) { return (int)__sysret(__syscall4(SYS_msgsnd, id, msg, size, flags)); }
ssize_t msgrcv(int id, void *msg, size_t size, long type, int flags) {
  return __sysret(__syscall6(SYS_msgrcv, id, (long)msg, (long)size, type, flags, 0));
}
/* the conversions write through the caller's buffer: a NULL one is EFAULT, as the kernel says */
#define NEED(p) do { if (!(p)) { errno = EFAULT; return -1; } } while (0)
int msgctl(int id, int cmd, struct msqid_ds *buf) {
  int c = cmd & ~IPC_64;
  if (c == IPC_STAT || c == MSG_STAT || c == MSG_STAT_ANY || c == IPC_SET) NEED(buf);
  if (c == IPC_STAT || c == MSG_STAT || c == MSG_STAT_ANY) {
    struct k_msqid64_ds k;
    long r = __syscall3(SYS_msgctl, id, c, &k);
    if (r < 0) return (int)__sysret(r);
    memset(buf, 0, sizeof *buf);
    perm_out(&buf->msg_perm, &k.msg_perm);
    buf->msg_stime = t64(k.msg_stime, k.msg_stime_high);
    buf->msg_rtime = t64(k.msg_rtime, k.msg_rtime_high);
    buf->msg_ctime = t64(k.msg_ctime, k.msg_ctime_high);
    buf->msg_cbytes = k.msg_cbytes; buf->msg_qnum = k.msg_qnum; buf->msg_qbytes = k.msg_qbytes;
    buf->msg_lspid = k.msg_lspid; buf->msg_lrpid = k.msg_lrpid;
    return (int)r;
  }
  if (c == IPC_SET) {
    struct k_msqid64_ds k;
    memset(&k, 0, sizeof k);
    perm_in(&k.msg_perm, &buf->msg_perm);
    k.msg_qbytes = (u32)buf->msg_qbytes;
    return (int)__sysret(__syscall3(SYS_msgctl, id, c, &k));
  }
  return (int)__sysret(__syscall3(SYS_msgctl, id, c, buf)); /* IPC_RMID; IPC_INFO and MSG_INFO share the layout */
}

/* ---- System V semaphores ---- */
int semget(key_t key, int nsems, int flags) { return (int)__sysret(__syscall3(SYS_semget, key, nsems, flags)); }
int semop(int id, struct sembuf *ops, size_t nops) { return (int)__sysret(__syscall3(SYS_semop, id, ops, nops)); }
int semtimedop(int id, struct sembuf *ops, size_t nops, const struct timespec *timeout) {
  return (int)__sysret(__syscall4(SYS_semtimedop, id, ops, nops, timeout));
}
#undef semctl
static int has_arg(int c) { return c != IPC_RMID && c != GETVAL && c != GETPID && c != GETNCNT && c != GETZCNT; }
static int semctl_core(int id, int num, int cmd, long arg);
union semun_any { int val; struct semid_ds *buf; unsigned short *array; struct seminfo *info; };
int semctl(int id, int num, int cmd, ...) {
  long arg = 0;
  if (has_arg(cmd & ~IPC_64)) { va_list ap; va_start(ap, cmd); arg = __builtin_bit_cast(long, va_arg(ap, union semun_any)); va_end(ap); }
  return semctl_core(id, num, cmd, arg);
}
int __semctl_word(int id, int num, int cmd, ...) {
  long arg = 0;
  if (has_arg(cmd & ~IPC_64)) { va_list ap; va_start(ap, cmd); arg = va_arg(ap, long); va_end(ap); }
  return semctl_core(id, num, cmd, arg);
}
static int semctl_core(int id, int num, int cmd, long arg) {
  int c = cmd & ~IPC_64;
  if (c == IPC_STAT || c == SEM_STAT || c == SEM_STAT_ANY || c == IPC_SET) NEED(arg);
  if (c == IPC_STAT || c == SEM_STAT || c == SEM_STAT_ANY) {
    struct k_semid64_ds k;
    long r = __syscall4(SYS_semctl, id, num, c, &k);
    if (r < 0) return (int)__sysret(r);
    struct semid_ds *d = (struct semid_ds *)arg;
    memset(d, 0, sizeof *d);
    perm_out(&d->sem_perm, &k.sem_perm);
    d->sem_otime = t64(k.sem_otime, k.sem_otime_high);
    d->sem_ctime = t64(k.sem_ctime, k.sem_ctime_high);
    d->sem_nsems = k.sem_nsems;
    return (int)r;
  }
  if (c == IPC_SET) {
    struct k_semid64_ds k;
    memset(&k, 0, sizeof k);
    perm_in(&k.sem_perm, &((struct semid_ds *)arg)->sem_perm);
    return (int)__sysret(__syscall4(SYS_semctl, id, num, c, &k));
  }
  return (int)__sysret(__syscall4(SYS_semctl, id, num, c, arg));
}

/* ---- System V shared memory: the kernel answers ENOSYS until there is shared memory ---- */
int shmget(key_t key, size_t size, int flags) { return (int)__sysret(__syscall3(SYS_shmget, key, size, flags)); }
void *shmat(int id, const void *addr, int flags) {
  long r = __syscall3(SYS_shmat, id, addr, flags);
  if (r < 0 && r > -4096) { errno = (int)-r; return (void *)-1; }
  return (void *)r;
}
int shmdt(const void *addr) { return (int)__sysret(__syscall1(SYS_shmdt, addr)); }
int shmctl(int id, int cmd, struct shmid_ds *buf) {
  int c = cmd & ~IPC_64;
  if (c == IPC_STAT || c == SHM_STAT || c == SHM_STAT_ANY || c == IPC_SET) NEED(buf);
  if (c == IPC_STAT || c == SHM_STAT || c == SHM_STAT_ANY) {
    struct k_shmid64_ds k;
    long r = __syscall3(SYS_shmctl, id, c, &k);
    if (r < 0) return (int)__sysret(r);
    memset(buf, 0, sizeof *buf);
    perm_out(&buf->shm_perm, &k.shm_perm);
    buf->shm_segsz = k.shm_segsz; buf->shm_lpid = k.shm_lpid; buf->shm_cpid = k.shm_cpid;
    buf->shm_nattch = k.shm_nattch;
    buf->shm_atime = t64(k.shm_atime, k.shm_atime_high);
    buf->shm_dtime = t64(k.shm_dtime, k.shm_dtime_high);
    buf->shm_ctime = t64(k.shm_ctime, k.shm_ctime_high);
    return (int)r;
  }
  if (c == IPC_SET) {
    struct k_shmid64_ds k;
    memset(&k, 0, sizeof k);
    perm_in(&k.shm_perm, &buf->shm_perm);
    return (int)__sysret(__syscall3(SYS_shmctl, id, c, &k));
  }
  return (int)__sysret(__syscall3(SYS_shmctl, id, c, buf));
}

/* ---- POSIX message queues ---- */
mqd_t mq_open(const char *name, int oflag, ...) {
  if (name[0] != '/') { errno = EINVAL; return -1; } /* glibc's rule; the kernel gets the rest */
  unsigned mode = 0;
  struct mq_attr *attr = NULL;
  if (oflag & O_CREAT) {
    va_list ap;
    va_start(ap, oflag);
    mode = va_arg(ap, unsigned);
    attr = va_arg(ap, struct mq_attr *);
    va_end(ap);
  }
  return (mqd_t)__sysret(__syscall4(SYS_mq_open, name + 1, oflag, mode, attr));
}
int mq_close(mqd_t mq) { return close(mq); }
int mq_unlink(const char *name) {
  if (name[0] != '/') { errno = ENOENT; return -1; }
  return (int)__sysret(__syscall1(SYS_mq_unlink, name + 1));
}
int mq_timedsend(mqd_t mq, const char *msg, size_t len, unsigned prio, const struct timespec *t) {
  return (int)__sysret(__syscall6(SYS_mq_timedsend, mq, (long)msg, (long)len, (long)prio, (long)t, 0));
}
int mq_send(mqd_t mq, const char *msg, size_t len, unsigned prio) { return mq_timedsend(mq, msg, len, prio, NULL); }
ssize_t mq_timedreceive(mqd_t mq, char *msg, size_t len, unsigned *prio, const struct timespec *t) {
  return __sysret(__syscall6(SYS_mq_timedreceive, mq, (long)msg, (long)len, (long)prio, (long)t, 0));
}
ssize_t mq_receive(mqd_t mq, char *msg, size_t len, unsigned *prio) { return mq_timedreceive(mq, msg, len, prio, NULL); }
int mq_notify(mqd_t mq, const struct sigevent *ev) {
  /* SIGEV_THREAD starts a thread for each notification: there are no threads yet */
  if (ev && ev->sigev_notify == SIGEV_THREAD) { errno = ENOSYS; return -1; }
  return (int)__sysret(__syscall2(SYS_mq_notify, mq, ev));
}
int mq_getattr(mqd_t mq, struct mq_attr *attr) { return (int)__sysret(__syscall3(SYS_mq_getsetattr, mq, 0, attr)); }
int mq_setattr(mqd_t mq, const struct mq_attr *attr, struct mq_attr *old) {
  return (int)__sysret(__syscall3(SYS_mq_getsetattr, mq, attr, old));
}
