// SPDX-License-Identifier: GPL-2.0-or-later
/* Pipes and named FIFOs. A pipe is one ring buffer whose size is a power of two (64 KiB
 * unless F_SETPIPE_SZ changes it). A FIFO is the same object hung on its inode: it gets a
 * buffer when the first side opens it and loses it (and any unread bytes, as on Linux)
 * when the last side closes. kernel/fileio.c moves bytes between a pipe and another file
 * without a copy through the program (splice, tee, sendfile) with the helpers at the end. */
#include "kernel.h"
#define PIPE_DEF 65536u          /* Linux's default: 16 pages */
#define PIPE_MIN 4096u           /* one page */
#define PIPE_MAX_USER (1u << 20) /* Linux's /proc/sys/fs/pipe-max-size */
#define PIPE_MAX_ROOT (1u << 24) /* assumed: Linux lets root go higher; 16 MiB here */
struct pipe {
  u8 *buf;
  u32 head, len, cap;   /* cap is a power of two; 0 while a FIFO has no buffer */
  int readers, writers;
  waitq rq, wq;
  struct inode *fifo;   /* a named FIFO: its inode (whose priv points back here) */
  u32 rgen, wgen;       /* FIFO: how many times each side was opened, for the open handshake */
  waitq oq;             /* FIFO: opens waiting for the other side */
};
long kio_rw(struct file *f, int wr, const void *k, u32 len, s64 *pos); /* fileio.c */
static int fifo_waiting(struct inode *i, int dir);
/* A FIFO's other side is between its open's wait and its retry: it counts as there (as on
 * Linux, where a waiting opener is already counted). A read or write that would see "no
 * writer" or "no reader" waits a moment instead, then looks again: if that opener died
 * meanwhile, the next look sees nobody. */
#define PEER_POLL_MS 20.0
static int peer_coming(struct pipe *p, int dir) { return p->fifo && fifo_waiting(p->fifo, dir); }

/* The waiting cases are out of line: the common read and write stay small. */
static __attribute__((noinline)) long read_empty(struct file *f, struct pipe *p, u32 len) {
  int coming = !p->writers && peer_coming(p, O_WRONLY);
  if ((!p->writers && !coming) || !len) return 0;
  if (f->flags & O_NONBLOCK) return -EAGAIN;
  wq_add(&p->rq);
  return block(coming ? PEER_POLL_MS : -1);
}
static long pipe_read(struct file *f, u32 ubuf, u32 len) {
  struct pipe *p = f->priv;
  if (!p->len) return read_empty(f, p, len);
  if (len > p->len) len = p->len;
  u32 first = p->cap - p->head < len ? p->cap - p->head : len;
  if (copy_to_user(ubuf, p->buf + p->head, first) || copy_to_user(ubuf + first, p->buf, len - first)) return -EFAULT;
  p->head = (p->head + len) & (p->cap - 1);
  p->len -= len;
  if (!p->len) p->head = 0; /* an empty ring starts again at the front: longer runs for splice */
  wq_wake(&p->wq);
  return len;
}
/* No reader, or no room. Room as POSIX wants it: a write of at most PIPE_BUF bytes goes in
 * whole or waits; a longer one may be split. */
static __attribute__((noinline)) long write_stuck(struct file *f, struct pipe *p) {
  if (!p->readers) {
    if (!peer_coming(p, O_RDONLY)) return sig_pipe(); /* SIGPIPE, then -EPIPE */
    if (f->flags & O_NONBLOCK) return -EAGAIN;
    wq_add(&p->wq);
    return block(PEER_POLL_MS);
  }
  if (f->flags & O_NONBLOCK) return -EAGAIN;
  wq_add(&p->wq);
  return block(-1);
}
static long pipe_write(struct file *f, u32 ubuf, u32 len) {
  struct pipe *p = f->priv;
  u32 room = p->cap - p->len;
  if (!p->readers || !room || (len <= PIPE_BUF && room < len)) {
    if (p->readers && !len) return 0;
    return write_stuck(f, p);
  }
  if (!len) return 0;
  if (len > room) len = room; /* short write; the libc loops */
  u32 tail = (p->head + p->len) & (p->cap - 1);
  u32 first = p->cap - tail < len ? p->cap - tail : len;
  if (copy_from_user(p->buf + tail, ubuf, first) || copy_from_user(p->buf, ubuf + first, len - first)) return -EFAULT;
  p->len += len;
  wq_wake(&p->rq);
  return len;
}
/* Linux reports hangup on a FIFO's reader only after a writer has come and gone since it
 * opened; the reader's file keeps the writer count of that moment in f->off. */
static int pipe_poll_r(struct file *f, int add) {
  struct pipe *p = f->priv;
  int hup = !p->writers && (!p->fifo || (f->off != p->wgen && !peer_coming(p, O_WRONLY)));
  int m = (p->len ? POLLIN : 0) | (hup ? POLLHUP : 0);
  if (!m && add) wq_add(&p->rq);
  return m;
}
static int pipe_poll_w(struct file *f, int add) {
  struct pipe *p = f->priv;
  int m = (p->cap - p->len >= PIPE_BUF ? POLLOUT : 0) | (!p->readers && !peer_coming(p, O_RDONLY) ? POLLERR : 0);
  if (!m && add) wq_add(&p->wq);
  return m;
}
static int pipe_poll_rw(struct file *f, int add) { /* a FIFO opened O_RDWR */
  struct pipe *p = f->priv;
  int m = (p->len ? POLLIN : 0) | (p->cap - p->len >= PIPE_BUF ? POLLOUT : 0);
  if (add && !(m & POLLIN)) wq_add(&p->rq);
  if (add && !(m & POLLOUT)) wq_add(&p->wq);
  return m;
}
static long pipe_ioctl(struct file *f, u32 cmd, u32 arg) {
  struct pipe *p = f->priv;
  if (cmd != FIONREAD) return -ENOTTY;
  int n = p->len;
  return copy_to_user(arg, &n, 4);
}
static void pipe_free(struct pipe *p) {
  if (p->readers || p->writers) return;
  if (p->fifo) { kfree(p->buf); p->buf = NULL; p->cap = p->head = p->len = 0; return; } /* the FIFO object stays on its inode */
  kfree(p->buf);
  kfree(p);
}
static void pipe_close_r(struct file *f) { struct pipe *p = f->priv; p->readers--; wq_wake(&p->wq); pipe_free(p); }
static void pipe_close_w(struct file *f) { struct pipe *p = f->priv; p->writers--; wq_wake(&p->rq); pipe_free(p); }
static void pipe_close_rw(struct file *f) { struct pipe *p = f->priv; p->readers--; p->writers--; wq_wake(&p->rq); wq_wake(&p->wq); pipe_free(p); }
static const struct fops pipe_r_fops = {pipe_read, NULL, pipe_poll_r, pipe_close_r, pipe_ioctl};
static const struct fops pipe_w_fops = {NULL, pipe_write, pipe_poll_w, pipe_close_w, pipe_ioctl};
static const struct fops pipe_rw_fops = {pipe_read, pipe_write, pipe_poll_rw, pipe_close_rw, pipe_ioctl};

int pipe_create(struct file **r, struct file **w) {
  struct pipe *p = kzalloc(sizeof *p);
  if (p && (p->buf = kmalloc(PIPE_DEF))) p->cap = PIPE_DEF;
  *r = p && p->buf ? file_new(&pipe_r_fops, NULL, O_RDONLY, p) : NULL;
  *w = *r ? file_new(&pipe_w_fops, NULL, O_WRONLY, p) : NULL;
  if (!*w) {
    kfree(*r);
    if (p) kfree(p->buf);
    kfree(p);
    return -ENOMEM;
  }
  p->readers = p->writers = 1;
  return 0;
}

/* The pipe behind a file, or NULL. *ends: 1 the read end, 2 the write end, 3 both. */
struct pipe *pipe_of(struct file *f, int *ends) {
  int e = f->ops == &pipe_r_fops ? 1 : f->ops == &pipe_w_fops ? 2 : f->ops == &pipe_rw_fops ? 3 : 0;
  if (ends) *ends = e;
  return e ? f->priv : NULL;
}

/* ---- F_GETPIPE_SZ, F_SETPIPE_SZ ---- */
long pipe_size(struct file *f, int set, u32 want, int privileged) {
  struct pipe *p = pipe_of(f, NULL);
  if (!p) return -EBADF; /* as Linux for a file that is not a pipe */
  if (!set) return p->cap;
  if (want > PIPE_MAX_USER && !privileged) return -EPERM;
  if (want > PIPE_MAX_ROOT) return -ENOMEM;
  u32 cap = PIPE_MIN;
  while (cap < want) cap <<= 1;
  if (cap == p->cap) return cap;
  if (cap < p->len) return -EBUSY;
  u8 *nb = kmalloc(cap);
  if (!nb) return -ENOMEM;
  u32 first = p->cap - p->head < p->len ? p->cap - p->head : p->len;
  memcpy(nb, p->buf + p->head, first);
  memcpy(nb + first, p->buf, p->len - first);
  kfree(p->buf);
  p->buf = nb; p->cap = cap; p->head = 0;
  wq_wake(&p->wq); /* more room, perhaps */
  return cap;
}

/* ---- named FIFOs ----
 * open(2) of a FIFO waits for the other side, as POSIX says: a reader until there is a
 * writer, a writer until there is a reader (with O_NONBLOCK a reader goes on and a writer
 * fails with ENXIO). O_RDWR never waits. A blocked system call is run again from the start
 * when it wakes, so a waiting open is remembered per process instead of being counted in
 * the pipe: a call that a signal ends with EINTR leaves nothing behind. A waiter counts
 * while it sleeps and has made no system call since (the test the record locks use). */
struct fifo_wait { struct inode *ino; u32 gen, snap; u64 nsys; u8 dir; };
static struct fifo_wait fwait[NPROC];
static int fifo_waiting(struct inode *i, int dir) {
  for (int k = 1; k < NPROC; k++) {
    struct fifo_wait *w = &fwait[k];
    if (w->ino == i && w->dir == dir && procs[k].state == P_RUN && procs[k].sleeping &&
        procs[k].nsys == w->nsys && fscred[k].gen == w->gen) return 1;
  }
  return 0;
}
static long fifo_wait_for(struct pipe *p, int acc, u32 snap) {
  struct fifo_wait *w = &fwait[cur->pid];
  w->ino = p->fifo; w->dir = acc; w->gen = fscred[cur->pid].gen; w->snap = snap; w->nsys = cur->nsys;
  wq_add(&p->oq);
  return block(-1);
}
struct file *fifo_open(struct inode *i, int flags, long *err) {
  struct pipe *p = i->priv;
  if (!p) {
    if (!(p = kzalloc(sizeof *p))) { *err = -ENOMEM; return NULL; }
    p->fifo = i;
    i->priv = p;
  }
  int acc = flags & O_ACCMODE, nb = flags & O_NONBLOCK;
  struct fifo_wait *w = &fwait[cur->pid];
  int mine = w->ino == i && w->dir == acc && w->gen == fscred[cur->pid].gen; /* the retry of a wait */
  if (acc == O_RDONLY && !nb && !p->writers && !(mine && p->wgen != w->snap) && !fifo_waiting(i, O_WRONLY)) {
    *err = fifo_wait_for(p, acc, p->wgen);
    return NULL;
  }
  if (acc == O_WRONLY && !p->readers && !(mine && p->rgen != w->snap) && !fifo_waiting(i, O_RDONLY)) {
    *err = nb ? -ENXIO : fifo_wait_for(p, acc, p->rgen);
    return NULL;
  }
  if (mine) w->ino = NULL;
  if (!p->buf) {
    if (!(p->buf = kmalloc(PIPE_DEF))) { *err = -ENOMEM; return NULL; }
    p->cap = PIPE_DEF; p->head = p->len = 0;
  }
  const struct fops *ops = acc == O_RDONLY ? &pipe_r_fops : acc == O_WRONLY ? &pipe_w_fops : &pipe_rw_fops;
  struct file *f = file_new(ops, i, flags, p);
  if (!f) { pipe_free(p); *err = -ENOMEM; return NULL; }
  if (acc != O_WRONLY) { p->readers++; p->rgen++; }
  if (acc != O_RDONLY) { p->writers++; p->wgen++; }
  if (acc == O_RDONLY) f->off = p->wgen; /* see pipe_poll_r */
  wq_wake(&p->oq);
  wq_wake(&p->rq); wq_wake(&p->wq); /* a read or write that waited for this opener (peer_coming) */
  return f;
}
void fifo_release(struct inode *i) { /* the inode is freed: no file holds it, so nobody has the FIFO open */
  struct pipe *p = i->priv;
  i->priv = NULL;
  if (p) { kfree(p->buf); kfree(p); }
}

/* ---- moving bytes without the program: kernel/fileio.c ----
 * Each helper copies straight between the ring and the other file (kio_rw runs that file's
 * own read or write on a kernel address), so a byte is copied once. A helper that has
 * moved something and would then have to wait returns the count instead. */
static void no_wait(void) { cur->sleeping = 0; cur->block_ms = -1; }
/* from the read end of a pipe to out (at *pos if pos); peek: leave the bytes in the pipe (tee) */
long pipe_splice_out(struct file *pf, struct file *out, s64 *pos, u32 len, int nonblock, int peek) {
  struct pipe *p = pf->priv;
  if (!p->len) {
    if (!p->writers || !len) return 0;
    if (nonblock) return -EAGAIN;
    wq_add(&p->rq);
    return block(-1);
  }
  u32 n = len < p->len ? len : p->len, done = 0, at = p->head;
  while (done < n) {
    u32 seg = p->cap - at < n - done ? p->cap - at : n - done;
    long r = kio_rw(out, 1, p->buf + at, seg, pos);
    if (r < 0) { if (!done) return r; if (r == -ERESTARTSYS) no_wait(); break; }
    done += r;
    at = (at + r) & (p->cap - 1);
    if (!peek) { p->head = at; p->len -= r; }
    if ((u32)r < seg) break;
  }
  if (!peek && done) {
    if (!p->len) p->head = 0;
    wq_wake(&p->wq);
  }
  return done;
}
/* from in (at *pos if pos) into the write end of a pipe */
long pipe_splice_in(struct file *pf, struct file *in, s64 *pos, u32 len, int nonblock) {
  struct pipe *p = pf->priv;
  if (!p->readers) return sig_pipe();
  if (!len) return 0;
  u32 room = p->cap - p->len;
  if (!room) {
    if (nonblock) return -EAGAIN;
    wq_add(&p->wq);
    return block(-1);
  }
  u32 n = len < room ? len : room, done = 0;
  while (done < n) {
    u32 tail = (p->head + p->len) & (p->cap - 1);
    u32 seg = p->cap - tail < n - done ? p->cap - tail : n - done;
    long r = kio_rw(in, 0, p->buf + tail, seg, pos);
    if (r < 0) { if (!done) return r; if (r == -ERESTARTSYS) no_wait(); break; }
    if (!r) break; /* end of file */
    p->len += r;
    done += r;
    if ((u32)r < seg) break;
  }
  if (done) wq_wake(&p->rq);
  return done;
}
