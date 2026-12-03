// SPDX-License-Identifier: GPL-2.0-or-later
/* File calls that move bytes inside the kernel (sendfile, copy_file_range, splice, tee,
 * vmsplice), pselect6, close_range, accept4, recvmmsg, sendmmsg, the advice calls, and the
 * ioctl and fcntl requests every kind of file answers. docs/syscalls/files.md.
 *
 * Moving bytes without the program. Every file's read and write take a program address
 * and copy through the process's copy functions (cur->copy_in, copy_out, mem_pages: the
 * multi-memory shim). kio_rw swaps those three for kernel ones for the length of one call,
 * so the same read or write runs on a kernel address instead. Nothing on the ordinary path
 * changes, and every kind of file works as a source or a destination with no new code in
 * it. A regular file's bytes, or a pipe's ring, are then handed straight to the other
 * file's write (or read): one copy, no bounce buffer, no trip through the program. */
#include "kernel.h"
struct pipe;
struct pipe *pipe_of(struct file *f, int *ends);
long pipe_splice_out(struct file *pf, struct file *out, s64 *pos, u32 len, int nonblock, int peek);
long pipe_splice_in(struct file *pf, struct file *in, s64 *pos, u32 len, int nonblock);
long pipe_size(struct file *f, int set, u32 want, int privileged);
long store_sync(struct file *f, int all);
long sys_recvmsg(int fd, u32 umsg, int flags);
long sys_sendmsg(int fd, u32 umsg, int flags);
long sys_socketpair(int domain, int type, int proto, u32 usv); /* sock.c */
extern const struct fops reg_lk_fops;

#define XFER_MAX (16u << 20) /* most bytes one call moves (assumed): about 2 ms of copying, well inside a time slice */

/* ---- running a file's own read or write on kernel memory ---- */
static int kcopy(u32 dst, u32 src, u32 len) { memmove((void *)(usize)dst, (const void *)(usize)src, len); return 0; }
static u32 kpages(void) { return __builtin_wasm_memory_size(0); }
/* f's read (wr = 0) or write (wr = 1) on the kernel address k; at *pos (advanced by the
 * count) when pos is given, else at and moving the file's own offset. */
long kio_rw(struct file *f, int wr, const void *k, u32 len, s64 *pos) {
  long (*op)(struct file *, u32, u32) = wr ? f->ops->write : f->ops->read;
  if (!op) return -EINVAL;
  u32 saved = f->off;
  int app = f->flags & O_APPEND;
  if (pos) {
    if (*pos >= 0xffffffffll) return wr ? -EFBIG : 0; /* files end below 4 GiB */
    if (wr && (u64)*pos + len > 0xffffffffull) len = 0xffffffffu - (u32)*pos;
    f->off = (u32)*pos;
    f->flags &= ~O_APPEND;
  }
  struct proc *p = cur;
  copy_fn in = p->copy_in, out = p->copy_out;
  size_fn pages = p->mem_pages;
  p->copy_in = p->copy_out = kcopy;
  p->mem_pages = kpages;
  long r = op(f, (u32)(usize)k, len);
  p->copy_in = in; p->copy_out = out; p->mem_pages = pages;
  if (pos) {
    if (r > 0) *pos += r;
    f->off = saved;
    f->flags |= app;
  }
  return r;
}
static void no_wait(void) { cur->sleeping = 0; cur->block_ms = -1; } /* report what was done instead of waiting */
static int is_reg(struct file *f) { return f->ops == &reg_fops || f->ops == &reg_lk_fops; }
static int readable(struct file *f) { return !(f->flags & O_PATH) && (f->flags & O_ACCMODE) != O_WRONLY; }
static int writable(struct file *f) { return !(f->flags & O_PATH) && (f->flags & O_ACCMODE) != O_RDONLY; }

/* From a regular file at *pos to out (at *opos if given): the file's bytes go straight to
 * out's write. When out is the same file its buffer may move as it grows, so those bytes
 * go through a kernel buffer, a piece at a time. */
static long reg_send(struct file *in, s64 *pos, struct file *out, s64 *opos, u32 len) {
  struct inode *i = in->ino;
  if (i->sflags & S_LAZY_BIT) { long e = store_need_data(i); if (e) return e; }
  if (*pos >= i->size || !len) return 0;
  u32 n = i->size - (u32)*pos;
  if (n > len) n = len;
  if (n > XFER_MAX) n = XFER_MAX;
  long r;
  if (out->ino != i) r = kio_rw(out, 1, i->data + *pos, n, opos);
  else {
    u32 chunk = n < 65536 ? n : 65536, done = 0;
    u8 *tmp = kmalloc(chunk);
    if (!tmp) return -ENOMEM;
    r = 0;
    while (done < n) {
      u32 k = n - done < chunk ? n - done : chunk;
      memcpy(tmp, i->data + *pos + done, k); /* re-read each time: the write may have moved the buffer */
      long w = kio_rw(out, 1, tmp, k, opos);
      if (w < 0) { r = done ? (long)done : w; break; }
      done += w; r = done;
      if ((u32)w < k) break;
    }
    kfree(tmp);
  }
  if (r > 0) {
    *pos += r;
    if (i->atime < i->mtime || i->atime < i->ctime) vfs_touch(i, 1); /* as reg_read */
  }
  return r;
}
static long get_off(u32 uoff, s64 *v) {
  if (copy_from_user(v, uoff, 8)) return -EFAULT;
  return *v < 0 ? -EINVAL : 0;
}

/* ---- sendfile(out_fd, in_fd, loff_t *offset, count) ---- */
static long sys_sendfile(int ofd, int ifd, u32 uoff, u32 count) {
  struct file *in = fd_get(ifd), *out = fd_get(ofd);
  if (!in || !out || !readable(in) || !writable(out)) return -EBADF;
  if (out->flags & O_APPEND) return -EINVAL; /* as Linux */
  if (!out->ops->write) return -EINVAL;
  if (count > 0x7ffff000) count = 0x7ffff000;
  s64 pos;
  long r;
  int ends;
  if (is_reg(in)) {
    if (uoff) { if ((r = get_off(uoff, &pos))) return r; }
    else pos = in->off;
    r = reg_send(in, &pos, out, NULL, count);
    if (r > 0 && !uoff) in->off = (u32)pos;
  } else if (pipe_of(in, &ends) && (ends & 1)) {
    if (uoff) return -ESPIPE;
    return pipe_splice_out(in, out, NULL, count, 0, 0);
  } else {
    /* any other source (a socket, a terminal, /proc, a device), as Linux allows since 5.12:
     * into a pipe its read fills the ring directly; into a regular file through a kernel
     * buffer (a write there never waits, so nothing read is lost) */
    if (uoff) return -ESPIPE;
    if (!in->ops->read) return -EINVAL;
    if (pipe_of(out, &ends)) return pipe_splice_in(out, in, NULL, count, out->flags & O_NONBLOCK);
    if (!is_reg(out)) return -EINVAL; /* a socket or terminal to another: a short write could lose bytes already read */
    u32 n = count < 65536 ? count : 65536;
    u8 *tmp = kmalloc(n ? n : 1);
    if (!tmp) return -ENOMEM;
    r = kio_rw(in, 0, tmp, n, NULL);
    if (r > 0) r = kio_rw(out, 1, tmp, r, NULL);
    kfree(tmp);
    return r;
  }
  if (r >= 0 && uoff && copy_to_user(uoff, &pos, 8)) return -EFAULT;
  return r;
}

/* ---- copy_file_range(fd_in, loff_t *off_in, fd_out, loff_t *off_out, len, flags) ---- */
static long sys_copy_file_range(int ifd, u32 uin, int ofd, u32 uout, u32 len, u32 flags) {
  struct file *in = fd_get(ifd), *out = fd_get(ofd);
  if (!in || !out || !readable(in) || !writable(out)) return -EBADF;
  if (flags) return -EINVAL;
  if ((in->ino && S_ISDIR(in->ino->mode)) || (out->ino && S_ISDIR(out->ino->mode))) return -EISDIR;
  if (!is_reg(in) || !is_reg(out)) return -EINVAL;
  if (out->flags & O_APPEND) return -EBADF;
  s64 ip, op;
  long r;
  if (uin) { if ((r = get_off(uin, &ip))) return r; } else ip = in->off;
  if (uout) { if ((r = get_off(uout, &op))) return r; } else op = out->off;
  if (ip + len < ip || op + len < op) return -EOVERFLOW;
  if (in->ino == out->ino && ip < op + len && op < ip + len && len) return -EINVAL; /* overlapping ranges of one file */
  r = reg_send(in, &ip, out, &op, len);
  if (r < 0) return r;
  if (uin) { if (copy_to_user(uin, &ip, 8)) return -EFAULT; } else in->off = (u32)ip;
  if (uout) { if (copy_to_user(uout, &op, 8)) return -EFAULT; } else out->off = (u32)op;
  return r;
}

/* ---- splice(fd_in, loff_t *off_in, fd_out, loff_t *off_out, len, flags) ----
 * One side must be a pipe. Pipe to anything: the ring goes to the other file's write.
 * Anything to a pipe: the other file's read fills the ring. SPLICE_F_NONBLOCK makes only
 * the pipe side non-blocking, as on Linux; MOVE, MORE and GIFT are hints. */
static long sys_splice(int ifd, u32 uin, int ofd, u32 uout, u32 len, u32 flags) {
  struct file *in = fd_get(ifd), *out = fd_get(ofd);
  if (!in || !out || !readable(in) || !writable(out)) return -EBADF;
  if (flags & ~(SPLICE_F_MOVE | SPLICE_F_NONBLOCK | SPLICE_F_MORE | SPLICE_F_GIFT)) return -EINVAL;
  int ie, oe;
  struct pipe *ip = pipe_of(in, &ie), *op = pipe_of(out, &oe);
  int nb = !!(flags & SPLICE_F_NONBLOCK);
  if (ip && op) {
    if (uin || uout) return -ESPIPE;
    if (ip == op) return -EINVAL;
    int save = out->flags;
    if (nb) out->flags |= O_NONBLOCK;
    long r = pipe_splice_out(in, out, NULL, len, nb || (in->flags & O_NONBLOCK), 0);
    out->flags = save;
    return r;
  }
  if (!ip && !op) return -EINVAL;
  s64 pos, *pp = NULL;
  struct file *other = ip ? out : in;
  u32 uoff = ip ? uout : uin;
  if (ip ? uin : uout) return -ESPIPE; /* no offset on the pipe side */
  if (uoff) {
    if (!other->ino || !S_ISREG(other->ino->mode)) return -ESPIPE;
    long e = get_off(uoff, &pos);
    if (e) return e;
    pp = &pos;
  }
  if (other->ino && S_ISDIR(other->ino->mode)) return -EISDIR;
  if (ip && (other->flags & O_APPEND)) return -EINVAL; /* as Linux */
  long r;
  if (len > XFER_MAX) len = XFER_MAX;
  if (ip) r = pipe_splice_out(in, out, pp, len, nb || (in->flags & O_NONBLOCK), 0);
  else r = pipe_splice_in(out, in, pp, len, nb || (out->flags & O_NONBLOCK));
  if (r >= 0 && pp && copy_to_user(uoff, &pos, 8)) return -EFAULT;
  return r;
}
/* ---- tee(fd_in, fd_out, len, flags): copy between two pipes, leaving the bytes in the first ---- */
static long sys_tee(int ifd, int ofd, u32 len, u32 flags) {
  struct file *in = fd_get(ifd), *out = fd_get(ofd);
  if (!in || !out || !readable(in) || !writable(out)) return -EBADF;
  if (flags & ~(SPLICE_F_MOVE | SPLICE_F_NONBLOCK | SPLICE_F_MORE | SPLICE_F_GIFT)) return -EINVAL;
  int ie, oe;
  struct pipe *ip = pipe_of(in, &ie), *op = pipe_of(out, &oe);
  if (!ip || !op || ip == op || !(ie & 1) || !(oe & 2)) return -EINVAL;
  int nb = !!(flags & SPLICE_F_NONBLOCK), save = out->flags;
  if (nb) out->flags |= O_NONBLOCK;
  long r = pipe_splice_out(in, out, NULL, len, nb || (in->flags & O_NONBLOCK), 1);
  out->flags = save;
  return r;
}
/* ---- vmsplice(fd, iov, nr_segs, flags): the program's memory into a pipe, or out of one ---- */
static long sys_vmsplice(int fd, u32 uiov, u32 nseg, u32 flags) {
  struct file *f = fd_get(fd);
  int ends;
  if (!f) return -EBADF;
  if (flags & ~(SPLICE_F_MOVE | SPLICE_F_NONBLOCK | SPLICE_F_MORE | SPLICE_F_GIFT)) return -EINVAL;
  if (!pipe_of(f, &ends)) return -EBADF;
  if (nseg > 1024) return -EINVAL;
  int wr = (f->flags & O_ACCMODE) != O_RDONLY; /* the write end fills the pipe, the read end empties it */
  long (*op)(struct file *, u32, u32) = wr ? f->ops->write : f->ops->read;
  int save = f->flags;
  if (flags & SPLICE_F_NONBLOCK) f->flags |= O_NONBLOCK;
  long done = 0;
  struct iovec v;
  for (u32 k = 0; k < nseg; k++) {
    if (copy_from_user(&v, uiov + k * sizeof v, sizeof v)) { if (!done) done = -EFAULT; break; }
    if (!v.iov_len) continue;
    long r = op(f, (u32)(usize)v.iov_base, v.iov_len);
    if (r < 0) { if (done && r == -ERESTARTSYS) no_wait(); if (!done) done = r; break; }
    done += r;
    if ((u32)r < v.iov_len) break;
  }
  f->flags = save;
  return done;
}

/* ---- pselect6(nfds, readfds, writefds, exceptfds, timeout, {sigmask, size}) ----
 * The sets are Linux's: bit n of 32-bit word n / 32. Readable means POLLIN, POLLHUP or
 * POLLERR; writable POLLOUT or POLLERR; exceptional POLLPRI, as Linux maps them. The
 * timeout is written back with the time that was left, as Linux does. A signal mask is
 * set for the length of the wait like rt_sigsuspend does it, and any handler ends the
 * call with EINTR (pselect is never restarted). */
#define SET_WORDS ((NFD + 31) / 32)
#define UNBLOCKABLE ((1ull << (SIGKILL - 1)) | (1ull << (SIGSTOP - 1)))
static void end_mask(void) {
  if (!cur->in_sigsuspend) return;
  cur->sig_blocked = cur->sig_saved_mask;
  cur->in_sigsuspend = 0;
  if (cur->sig_pending & ~cur->sig_blocked) sig_kick(cur);
}
static long sys_pselect6(int nfds, u32 ur, u32 uw, u32 ue, u32 uts, u32 usig) {
  if (nfds < 0 || nfds > 1024) return -EINVAL;
  u32 in[3][SET_WORDS], outs[3][SET_WORDS];
  u32 uset[3] = {ur, uw, ue};
  u32 words = (nfds + 31) / 32, have = words < SET_WORDS ? words : SET_WORDS;
  memset(in, 0, sizeof in);
  for (int s = 0; s < 3; s++) {
    if (!uset[s] || !have) continue;
    if (copy_from_user(in[s], uset[s], have * 4)) return -EFAULT;
    if (nfds < NFD && nfds % 32) in[s][have - 1] &= (1u << (nfds % 32)) - 1;
    for (u32 w = SET_WORDS; w < words; w++) { /* descriptors past the table cannot be open */
      u32 x;
      if (copy_from_user(&x, uset[s] + w * 4, 4)) return -EFAULT;
      if (w * 32 + 32 > (u32)nfds && nfds % 32) x &= (1u << (nfds % 32)) - 1;
      if (x) return -EBADF;
    }
  }
  double now = host_now(), timeout = -1;
  struct timespec ts;
  if (uts) {
    if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) return -EINVAL;
    timeout = (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
  }
  if (usig && !cur->in_sigsuspend) {
    u32 sd[2];
    if (copy_from_user(sd, usig, 8)) return -EFAULT;
    if (sd[0]) {
      u64 set;
      if (sd[1] != 8) return -EINVAL;
      if (copy_from_user(&set, sd[0], 8)) return -EFAULT;
      cur->sig_saved_mask = cur->sig_blocked;
      cur->sig_blocked = set & ~UNBLOCKABLE;
      cur->in_sigsuspend = 1;
    }
  }
  int expired = cur->sleep_until != 0 && now >= cur->sleep_until, ready = 0;
  for (int pass = 0; pass < 2; pass++) { /* pass 0: look; pass 1: also register as a waiter */
    memset(outs, 0, sizeof outs);
    for (int fd = 0; fd < nfds && fd < NFD; fd++) {
      u32 bit = 1u << (fd % 32), w = fd / 32;
      int want = (in[0][w] & bit ? 1 : 0) | (in[1][w] & bit ? 2 : 0) | (in[2][w] & bit ? 4 : 0);
      if (!want) continue;
      struct file *f = fd_get(fd);
      if (!f) { cur->sleep_until = 0; end_mask(); return -EBADF; }
      int m = f->ops->poll ? f->ops->poll(f, pass) : (POLLIN | POLLOUT);
      if ((want & 1) && (m & (POLLIN | POLLHUP | POLLERR))) { outs[0][w] |= bit; ready++; }
      if ((want & 2) && (m & (POLLOUT | POLLERR))) { outs[1][w] |= bit; ready++; }
      if ((want & 4) && (m & POLLPRI)) { outs[2][w] |= bit; ready++; }
    }
    if (ready || timeout == 0 || expired) break;
  }
  if (!ready && timeout != 0 && !expired) {
    if (timeout > 0 && cur->sleep_until == 0) cur->sleep_until = now + timeout;
    return block_nr(timeout > 0 ? cur->sleep_until - now : -1);
  }
  /* time left: all of it if the call never waited, none if it timed out */
  double left = !ready ? 0 : cur->sleep_until ? cur->sleep_until - now : timeout;
  cur->sleep_until = 0;
  end_mask();
  for (int s = 0; s < 3; s++) if (uset[s] && have && copy_to_user(uset[s], outs[s], have * 4)) return -EFAULT;
  if (uts && timeout > 0) {
    if (left < 0) left = 0;
    else if (left > timeout) left = timeout;
    ts.tv_sec = (s64)(left / 1000.0);
    ts.tv_nsec = (long)((left - (double)ts.tv_sec * 1000.0) * 1e6);
    copy_to_user(uts, &ts, sizeof ts);
  }
  return ready;
}

/* ---- close_range(first, last, flags) ---- */
static long sys_close_range(u32 first, u32 last, u32 flags) {
  if (flags & ~(CLOSE_RANGE_UNSHARE | CLOSE_RANGE_CLOEXEC)) return -EINVAL;
  if (first > last) return -EINVAL;
  /* UNSHARE: a process never shares its descriptor table, so there is nothing to unshare */
  for (u32 fd = first; fd <= last && fd < NFD; fd++) {
    struct file *f = cur->fd[fd];
    if (!f) continue;
    if (flags & CLOSE_RANGE_CLOEXEC) { cur->cloexec[fd] = 1; continue; }
    cur->fd[fd] = NULL;
    if (f->ino && f->ino->locks) fs_close_fd(f);
    file_put(f); /* may hang up a terminal and end this very process: then its table is empty */
  }
  return 0;
}

/* ---- advice: the file system is in memory, so there is nothing to read ahead or drop ---- */
static int seekable_file(struct file *f) { return f->ino && !(f->flags & O_PATH) && !pipe_of(f, NULL) && (f->ino->mode & S_IFMT) != S_IFSOCK; }
static long sys_fadvise64(int fd, long off, long len, int advice) {
  struct file *f = fd_get(fd);
  if (!f) return -EBADF;
  if (!seekable_file(f)) return -ESPIPE;
  if (advice < POSIX_FADV_NORMAL || advice > POSIX_FADV_NOREUSE || len < 0) return -EINVAL;
  (void)off;
  return 0;
}
static long sys_readahead(int fd, long off, u32 count) {
  struct file *f = fd_get(fd);
  (void)off; (void)count;
  if (!f || !readable(f)) return -EBADF;
  if (!f->ino || !S_ISREG(f->ino->mode)) return -EINVAL;
  return 0;
}
static long sys_sync_file_range(int fd, long off, long n, u32 flags) {
  struct file *f = fd_get(fd);
  if (flags & ~7u) return -EINVAL;
  if (off < 0 || n < 0) return -EINVAL;
  if (!f) return -EBADF;
  if (!f->ino || pipe_of(f, NULL) || (f->ino->mode & S_IFMT) == S_IFSOCK) return -ESPIPE;
  if (!S_ISREG(f->ino->mode) && !S_ISDIR(f->ino->mode) && !S_ISLNK(f->ino->mode)) return -ESPIPE;
  /* Linux promises no durability here; waiting for the store when asked to wait is more */
  if (flags & SYNC_FILE_RANGE_WAIT_AFTER) return store_sync(f, 0);
  return 0;
}

/* ---- sockets: accept4, recvmmsg, sendmmsg ---- */
static long sys_accept4(int fd, u32 uaddr, u32 ulen, int flags) {
  if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) return -EINVAL;
  if (!fd_get(fd)) return -EBADF;
  long r = sys_accept(fd, uaddr, ulen);
  if (r < 0) return r;
  if (flags & SOCK_NONBLOCK) cur->fd[r]->flags |= O_NONBLOCK;
  cur->cloexec[r] = !!(flags & SOCK_CLOEXEC);
  return r;
}
/* The first message may wait; the rest are taken only if they are there already, since a
 * call that waits is run again from the start and would send or take the first ones
 * twice. Linux waits for all vlen without MSG_WAITFORONE: here they behave the same. */
static long mmsg(int send, int fd, u32 uvec, u32 vlen, int flags) {
  if (vlen > 1024) vlen = 1024;
  int fl = flags & ~MSG_WAITFORONE;
  u32 n = 0;
  for (; n < vlen; n++) {
    u32 at = uvec + n * sizeof(struct k_mmsghdr);
    long r = send ? sys_sendmsg(fd, at, n ? fl | MSG_DONTWAIT : fl) : sys_recvmsg(fd, at, n ? fl | MSG_DONTWAIT : fl);
    if (r < 0) {
      if (!n) return r;
      if (r == -ERESTARTSYS) no_wait();
      break;
    }
    u32 len = r;
    if (copy_to_user(at + 28, &len, 4)) return n ? (long)n : -EFAULT;
    if (!send && !r) { n++; break; } /* end of the stream */
  }
  return n;
}

/* ---- ioctl: the requests every file answers, then the file's own ---- */
long fio_ioctl(int fd, u32 cmd, u32 arg) {
  struct file *f = fd_get(fd);
  if (!f) return -EBADF;
  if (f->flags & O_PATH) return -EBADF;
  switch (cmd) {
  case FIOCLEX: cur->cloexec[fd] = 1; return 0;
  case FIONCLEX: cur->cloexec[fd] = 0; return 0;
  case FIONBIO: {
    int on;
    if (copy_from_user(&on, arg, 4)) return -EFAULT;
    if (on) f->flags |= O_NONBLOCK; else f->flags &= ~O_NONBLOCK;
    return 0;
  }
  case FIONREAD:
    if (f->ino && S_ISREG(f->ino->mode) && !f->ino->kind) { /* as Linux: bytes from the offset to the end */
      int n = f->ino->size > f->off ? (int)(f->ino->size - f->off) : 0;
      return copy_to_user(arg, &n, 4);
    }
    break;
  }
  return f->ops->ioctl ? f->ops->ioctl(f, cmd, arg) : -ENOTTY;
}
/* ---- fcntl requests syscall.c leaves to this file ---- */
long fio_fcntl(int fd, int cmd, long arg) {
  struct file *f = fd_get(fd);
  if (!f) return -EBADF;
  switch (cmd) {
  case F_GETPIPE_SZ: return pipe_size(f, 0, 0, 0);
  case F_SETPIPE_SZ: return pipe_size(f, 1, (u32)arg, fscred[cur->pid].euid == 0);
  case F_DUPFD_QUERY: { struct file *g = fd_get(arg); return !g ? -EBADF : g == f; }
  }
  return -EINVAL;
}

/* ---- mount, umount2, pivot_root: there is no mount table yet (what one means here is a
 * question for the owners, docs/syscalls/files.md). Callers without privilege get EPERM,
 * as on Linux; root gets ENOSYS until a design exists. ---- */
#define MNT_KNOWN 0xf /* MNT_FORCE, MNT_DETACH, MNT_EXPIRE, UMOUNT_NOFOLLOW (8) */
static long sys_mounts(long nr, long flags) {
  if (nr == SYS_umount2 && (flags & ~MNT_KNOWN)) return -EINVAL;
  if (fscred[cur->pid].euid != 0) return -EPERM;
  return -ENOSYS;
}

long fio_syscall(long nr, long a, long b, long c, long d, long e, long f) {
  switch (nr) {
  case SYS_sendfile: return sys_sendfile(a, b, c, d);
  case SYS_copy_file_range: return sys_copy_file_range(a, b, c, d, e, f);
  case SYS_splice: return sys_splice(a, b, c, d, e, f);
  case SYS_tee: return sys_tee(a, b, c, d);
  case SYS_vmsplice: return sys_vmsplice(a, b, c, d);
  case SYS_pselect6: return sys_pselect6(a, b, c, d, e, f);
  case SYS_close_range: return sys_close_range(a, b, c);
  case SYS_fadvise64: return sys_fadvise64(a, b, c, d);
  case SYS_readahead: return sys_readahead(a, b, c);
  case SYS_sync_file_range: return sys_sync_file_range(a, b, c, d);
  case SYS_socketpair: return sys_socketpair(a, b, c, d);
  case SYS_accept4: return sys_accept4(a, b, c, d);
  case SYS_recvmmsg: return mmsg(0, a, b, c, d); /* the timeout (e) never matters: only the first message waits */
  case SYS_sendmmsg: return mmsg(1, a, b, c, d);
  case SYS_mount: case SYS_pivot_root: return sys_mounts(nr, 0);
  case SYS_umount2: return sys_mounts(nr, b);
  }
  return -ENOSYS;
}
