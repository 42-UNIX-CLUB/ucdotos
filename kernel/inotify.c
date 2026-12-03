// SPDX-License-Identifier: GPL-2.0-or-later
/* inotify: file system events. The file system calls fsnotify() at each change, behind a
 * test of fsn_nwatch, so nothing is paid while no watch exists. A watch holds a reference
 * on its inode (as Linux pins it), so its pointer stays valid; the watch ends with
 * inotify_rm_watch, when the file loses its last name (IN_DELETE_SELF, IN_IGNORED), or
 * when the instance is closed.
 *
 * Differences from Linux, all from having no dentry cache: an event about a file inside a
 * watched directory is found through the file's one remembered name (inode->alias), so a
 * file with several hard links reports content events (IN_MODIFY, IN_OPEN...) only to the
 * directory of that name; IN_DELETE_SELF and IN_IGNORED come when the last name goes, not
 * when the last open descriptor closes. */
#include "kernel.h"

#define IN_MAX_EVENTS 16384  /* queued per instance, then IN_Q_OVERFLOW (Linux's default) */
#define IN_MAX_QUEUED 16384  /* queued in the whole machine: kernel memory never shrinks, so at most about 5 MiB of events with the longest names */
#define IN_MAX_WATCHES 8192  /* in the machine: 32 bytes each, 256 KiB */
#define IN_MAX_INSTANCES 128 /* in the machine, then EMFILE (Linux's max_user_instances) */
#define WHASH 64

struct ievent { struct ievent *next; s32 wd; u32 mask, cookie, len; char name[]; }; /* len: name with its padding */
struct inotify;
struct iwatch {
  struct iwatch *next;   /* in the instance */
  struct iwatch *hnext;  /* in the inode hash */
  struct inotify *in;
  struct inode *ino;
  s32 wd;
  u32 mask;
};
struct inotify {
  struct iwatch *watches;
  struct ievent *head, **tail;
  u32 nevents, bytes;
  s32 nextwd;
  waitq rq;
};
u32 fsn_nwatch;
static u32 nqueued, ninstances;
u32 fsn_cookie(void) { static u32 c; if (!++c) c = 1; return c; }
static struct iwatch *whash[WHASH];
static u32 hptr(const void *p) { u32 x = (u32)(usize)p; x ^= x >> 9; x *= 0x9e3779b1u; return (x >> 16) & (WHASH - 1); }

static void queue(struct inotify *in, s32 wd, u32 mask, u32 cookie, const char *name, u32 nlen) {
  /* the same event as the last one queued is merged, as Linux does */
  if (in->head) {
    struct ievent *l = (struct ievent *)((u8 *)in->tail - __builtin_offsetof(struct ievent, next));
    if (l->wd == wd && l->mask == mask && l->cookie == cookie && ((!nlen && !l->len) || (nlen && l->len && !strncmp(l->name, name, nlen) && !l->name[nlen]))) return;
  }
  if (in->nevents >= IN_MAX_EVENTS || nqueued >= IN_MAX_QUEUED) {
    if (in->head && ((struct ievent *)in->tail)->mask == IN_Q_OVERFLOW) return; /* the overflow event is queued already */
    wd = -1; mask = IN_Q_OVERFLOW; cookie = 0; nlen = 0;
  }
  u32 len = nlen ? (nlen + 1 + 15) & ~15u : 0; /* the name, its NUL, padded to 16 bytes */
  struct ievent *e = kzalloc(sizeof *e + len);
  if (!e) return;
  e->wd = wd; e->mask = mask; e->cookie = cookie; e->len = len;
  if (nlen) memcpy(e->name, name, nlen);
  *in->tail = e; in->tail = &e->next;
  in->nevents++; nqueued++;
  in->bytes += sizeof(struct inotify_event) + len;
  wq_wake(&in->rq);
}
static void watch_free(struct iwatch *w, int ignored) {
  struct inotify *in = w->in;
  if (ignored) queue(in, w->wd, IN_IGNORED, 0, NULL, 0);
  for (struct iwatch **pp = &in->watches; *pp; pp = &(*pp)->next) if (*pp == w) { *pp = w->next; break; }
  for (struct iwatch **pp = &whash[hptr(w->ino)]; *pp; pp = &(*pp)->hnext) if (*pp == w) { *pp = w->hnext; break; }
  fsn_nwatch--;
  struct inode *i = w->ino;
  kfree(w);
  inode_put(i);
}

/* deliver to the watches on i: mask, with a name when it is about an entry of i */
static void deliver(struct inode *i, u32 mask, u32 cookie, const char *name, u32 nlen) {
  for (struct iwatch *w = whash[hptr(i)], *nx; w; w = nx) {
    nx = w->hnext;
    if (w->ino != i || !(w->mask & mask & (IN_ALL_EVENTS | IN_ISDIR) & ~IN_ISDIR)) continue;
    queue(w->in, w->wd, mask, cookie, name, nlen);
    if (w->mask & IN_ONESHOT) watch_free(w, 1);
  }
}
static void self_gone(struct inode *i) { /* its last name went: IN_DELETE_SELF, then the watch ends */
  for (struct iwatch *w = whash[hptr(i)], *nx; w; w = nx) {
    nx = w->hnext;
    if (w->ino != i) continue;
    if (w->mask & IN_DELETE_SELF) queue(w->in, w->wd, IN_DELETE_SELF, 0, NULL, 0);
    watch_free(w, 1);
  }
}
/* dir and name given: an entry of dir changed (IN_CREATE, IN_DELETE, IN_MOVED_*).
 * Otherwise an event on i itself, also reported to the directory of its name. */
void fsnotify(struct inode *dir, struct inode *i, u32 mask, const char *name, u32 nlen, u32 cookie) {
  u32 isdir = i && S_ISDIR(i->mode) ? IN_ISDIR : 0;
  if (name && dir) {
    deliver(dir, mask | isdir, cookie, name, nlen);
    if (mask & IN_DELETE) { /* the name went: the file's own watches hear of it */
      if (isdir || i->nlink <= 1) self_gone(i);
      else deliver(i, IN_ATTRIB, 0, NULL, 0); /* one link fewer */
    }
    if (mask & IN_MOVED_FROM) deliver(i, IN_MOVE_SELF, 0, NULL, 0);
    if (mask & IN_CREATE && !isdir && i->nlink > 1) deliver(i, IN_ATTRIB, 0, NULL, 0); /* a new hard link */
    return;
  }
  if (mask & IN_DELETE_SELF) { self_gone(i); return; }
  deliver(i, mask | isdir, 0, NULL, 0);
  struct dentry *a = i->alias;
  if (a && i->nlink) deliver(a->dir, mask | isdir, 0, a->name, a->nlen);
}

static long in_read(struct file *f, u32 ubuf, u32 len) {
  struct inotify *in = f->priv;
  if (!in->head) {
    if (f->flags & O_NONBLOCK) return -EAGAIN;
    wq_add(&in->rq);
    return block(-1);
  }
  u32 done = 0;
  while (in->head) {
    struct ievent *e = in->head;
    u32 n = sizeof(struct inotify_event) + e->len;
    if (n > len - done) { if (!done) return -EINVAL; break; } /* the buffer cannot hold the next event */
    struct inotify_event h = {e->wd, e->mask, e->cookie, e->len};
    if (copy_to_user(ubuf + done, &h, sizeof h) || (e->len && copy_to_user(ubuf + done + sizeof h, e->name, e->len)))
      return done ? (long)done : -EFAULT;
    done += n;
    in->head = e->next;
    if (!in->head) in->tail = &in->head;
    in->nevents--; nqueued--;
    in->bytes -= n;
    kfree(e);
  }
  return done;
}
static int in_poll(struct file *f, int add) {
  struct inotify *in = f->priv;
  int m = in->head ? POLLIN : 0;
  if (POLL_WAIT(add, !m)) wq_add(&in->rq);
  return m;
}
static long in_ioctl(struct file *f, u32 cmd, u32 arg) {
  struct inotify *in = f->priv;
  if (cmd != FIONREAD) return -ENOTTY;
  int n = (int)in->bytes;
  return copy_to_user(arg, &n, sizeof n);
}
static void in_close(struct file *f) {
  struct inotify *in = f->priv;
  while (in->watches) watch_free(in->watches, 0);
  while (in->head) { struct ievent *e = in->head; in->head = e->next; kfree(e); nqueued--; }
  ninstances--;
  kfree(in);
}
static const struct fops in_fops = {in_read, NULL, in_poll, in_close, in_ioctl};
int inotify_name(struct file *f, char *buf, u32 cap) { return f->ops == &in_fops ? snprintf(buf, cap, "anon_inode:inotify") : -1; }

long sys_inotify_init1(int flags) {
  if (flags & ~(IN_CLOEXEC | IN_NONBLOCK)) return -EINVAL;
  if (ninstances >= IN_MAX_INSTANCES) return -EMFILE;
  struct inotify *in = kzalloc(sizeof *in);
  if (!in) return -ENOMEM;
  in->tail = &in->head;
  in->nextwd = 1;
  struct file *f = file_new(&in_fops, NULL, O_RDONLY | (flags & O_NONBLOCK), in);
  if (!f) { kfree(in); return -ENOMEM; }
  ninstances++;
  int fd = fd_alloc(cur, f, 0);
  if (fd < 0) { file_put(f); return fd; }
  cur->cloexec[fd] = !!(flags & IN_CLOEXEC);
  return fd;
}
static struct inotify *in_of(int fd, long *err) {
  struct file *f = fd_get(fd);
  *err = !f ? -EBADF : f->ops != &in_fops ? -EINVAL : 0;
  return *err ? NULL : f->priv;
}
long sys_inotify_add_watch(int fd, u32 upath, u32 mask) {
  long err;
  struct inotify *in = in_of(fd, &err);
  if (!in) return err;
  if (!(mask & IN_ALL_EVENTS)) return -EINVAL;
  if ((mask & IN_MASK_ADD) && (mask & IN_MASK_CREATE)) return -EINVAL;
  char path[VFS_PATH_MAX];
  long n = path_from_user(path, upath);
  if (n < 0) return n;
  struct nameidata nd;
  int e = vfs_walk(cur->cwd, path, (mask & IN_DONT_FOLLOW) ? 0 : W_FOLLOW, &nd);
  if (e) return e;
  struct inode *i = nd.ino;
  if (!i) return -ENOENT;
  if ((mask & IN_ONLYDIR) && !S_ISDIR(i->mode)) return -ENOTDIR;
  if ((e = vfs_may(i, 4))) return e; /* read permission on the file, as Linux */
  u32 keep = mask & (IN_ALL_EVENTS | IN_ONESHOT | IN_EXCL_UNLINK | IN_ONLYDIR | IN_DONT_FOLLOW);
  for (struct iwatch *w = in->watches; w; w = w->next) {
    if (w->ino != i) continue;
    if (mask & IN_MASK_CREATE) return -EEXIST;
    w->mask = (mask & IN_MASK_ADD) ? w->mask | keep : keep;
    return w->wd;
  }
  if (fsn_nwatch >= IN_MAX_WATCHES) return -ENOSPC;
  struct iwatch *w = kzalloc(sizeof *w);
  if (!w) return -ENOMEM;
  w->in = in; w->ino = i; w->mask = keep; w->wd = in->nextwd++;
  if (in->nextwd <= 0) in->nextwd = 1;
  inode_get(i);
  w->next = in->watches; in->watches = w;
  u32 h = hptr(i);
  w->hnext = whash[h]; whash[h] = w;
  fsn_nwatch++;
  return w->wd;
}
long sys_inotify_rm_watch(int fd, int wd) {
  long err;
  struct inotify *in = in_of(fd, &err);
  if (!in) return err;
  for (struct iwatch *w = in->watches; w; w = w->next) if (w->wd == wd) { watch_free(w, 1); return 0; }
  return -EINVAL;
}
