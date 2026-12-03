// SPDX-License-Identifier: GPL-2.0-or-later
/* epoll, and the readiness mechanism the Linux-only descriptors share.
 *
 * How a file tells epoll that something changed. Every file signals readiness through its
 * wait queues (waitq: a 64-bit mask of pids). When epoll starts watching a file it asks the
 * file's poll method, with add = 2, which queues can change the answer; a capture sink
 * (wq_sink) makes wq_add record those queues instead of adding a pid. Each recorded queue
 * gets bit 0 set (pid 0 is never a process) and a link in a small hash table keyed by the
 * queue's address. wq_wake of a queue with bit 0 set calls ep_woken(), which puts the
 * watching items on their epoll's ready list. So epoll_wait looks only at items whose
 * queues were woken: O(ready), not O(watched). A queue nobody watches pays nothing: its
 * wq_wake never sees bit 0.
 *
 * Bit 0 is written only while the queue is known to be alive: set when the file's poll
 * method has just named it, cleared by ep_woken() when it finds no link left. Removing a
 * link never writes to the queue, because the object holding it (a peer socket, say) may
 * already be freed. A link to a freed queue only costs memory until its item goes; if the
 * address is reused by a new queue that someone watches, the old item gets a spurious
 * wake-up, and a spurious wake-up only makes epoll_wait poll that file again.
 *
 * Retries: like every blocking call, epoll_wait runs again from the start when woken. It
 * keeps nothing between runs except cur->sleep_until (the deadline), as ppoll does. */
#include "kernel.h"

#ifndef EP_NLINK /* tests build with -DEP_NLINK=1 to reach the fallback below */
#define EP_NLINK 2       /* wait queues per watched file (today's files use at most 2); a file naming more is polled at every wait */
#endif
#define EP_MAX_NESTS 4   /* epoll inside epoll, as Linux */
#define EP_MAX_ITEMS 16384 /* items in the whole machine, at most 1.3 MiB: ENOSPC beyond (Linux: max_user_watches) */
#define EP_PRIVATE (EPOLLET | EPOLLONESHOT | EPOLLEXCLUSIVE | EPOLLWAKEUP)
#define WTAB 128
#define FTAB 64

struct epitem;
struct wlink { waitq *q; struct wlink *hnext; struct epitem *it; };
struct eventpoll;
struct epitem {
  struct epitem *next;    /* in the instance's list */
  struct epitem *rnext;   /* in the ready list */
  struct epitem *fnext;   /* in the file hash */
  struct eventpoll *ep;
  struct file *file;
  int fd;
  u32 events;             /* what the program asked for, with EP_PRIVATE flags */
  u64 data;
  u8 nlink, ready, always; /* always: the file named more queues than fit; poll it every time */
  struct wlink link[EP_NLINK];
};
struct eventpoll {
  struct epitem *items;
  struct epitem *rhead, **rtail;
  waitq wq;               /* epoll_wait callers, and epolls that watch this one */
  u32 nitems, nalways;    /* nalways: items whose file names more queues than fit (polled, see ep_wait) */
  struct file *self;      /* its own open file, to find the epolls that watch it */
};

u32 ep_nitems;
static struct wlink *wtab[WTAB];
static struct epitem *ftab[FTAB];
static u32 hptr(const void *p, u32 n) { u32 x = (u32)(usize)p; x ^= x >> 7; x *= 0x9e3779b1u; return (x >> 16) & (n - 1); }

static void ready_add(struct epitem *it) {
  struct eventpoll *ep = it->ep;
  if (it->ready) return;
  it->ready = 1; it->rnext = NULL;
  *ep->rtail = it; ep->rtail = &it->rnext;
}
static void ready_remove(struct epitem *it) {
  struct eventpoll *ep = it->ep;
  if (!it->ready) return;
  struct epitem **pp = &ep->rhead, *last = NULL;
  while (*pp && *pp != it) { last = *pp; pp = &(*pp)->rnext; }
  if (*pp) { *pp = it->rnext; if (ep->rtail == &it->rnext) ep->rtail = last ? &last->rnext : &ep->rhead; }
  it->ready = 0;
}

/* a watched queue was woken */
void ep_woken(waitq *q) {
  int found = 0;
  for (struct wlink *l = wtab[hptr(q, WTAB)]; l; l = l->hnext) {
    if (l->q != q) continue;
    found = 1;
    struct epitem *it = l->it;
    if (!(it->events & ~EP_PRIVATE) || it->ready) continue; /* disabled (EPOLLONESHOT), or queued already */
    ready_add(it);
    wq_wake(&it->ep->wq);
  }
  if (!found) *q &= ~1ull; /* nobody watches it any more */
}

static void link_drop(struct wlink *l) {
  struct wlink **pp = &wtab[hptr(l->q, WTAB)];
  while (*pp && *pp != l) pp = &(*pp)->hnext;
  if (*pp) *pp = l->hnext;
}
/* Ask the file for its readiness and its queues (add = 2), and keep the links current. */
static int ep_capture(struct epitem *it) {
  waitq *qs[EP_NLINK + 1];
  struct wq_sink sink = {qs, qs + EP_NLINK + 1}, *saved = wq_sink;
  wq_sink = &sink;
  int m = it->file->ops->poll(it->file, 2);
  wq_sink = saved;
  int n = (int)(sink.pos - qs);
  int same = n == it->nlink;
  for (int i = 0; same && i < n; i++) if (it->link[i].q != qs[i]) same = 0;
  if (same) return m;
  for (int i = 0; i < it->nlink; i++) link_drop(&it->link[i]);
  it->nlink = 0;
  if (it->always) it->ep->nalways--;
  it->always = n > EP_NLINK;
  if (it->always) it->ep->nalways++;
  for (int i = 0; i < n && i < EP_NLINK; i++) {
    struct wlink *l = &it->link[i];
    l->q = qs[i]; l->it = it;
    u32 h = hptr(qs[i], WTAB);
    l->hnext = wtab[h]; wtab[h] = l;
    *qs[i] |= 1; /* alive: the file just named it */
    it->nlink++;
  }
  return m;
}

static void item_free(struct epitem *it) {
  struct eventpoll *ep = it->ep;
  ready_remove(it);
  for (int i = 0; i < it->nlink; i++) link_drop(&it->link[i]);
  if (it->always) ep->nalways--;
  for (struct epitem **pp = &ep->items; *pp; pp = &(*pp)->next) if (*pp == it) { *pp = it->next; break; }
  for (struct epitem **pp = &ftab[hptr(it->file, FTAB)]; *pp; pp = &(*pp)->fnext) if (*pp == it) { *pp = it->fnext; break; }
  ep->nitems--;
  ep_nitems--;
  kfree(it);
}
/* the file's last reference went: epoll forgets it, as Linux does at the final close */
void ep_file_gone(struct file *f) {
  struct epitem **pp = &ftab[hptr(f, FTAB)];
  while (*pp) {
    struct epitem *it = *pp;
    if (it->file == f) item_free(it); /* unlinks it from this chain */
    else pp = &it->fnext;
  }
}

static int ep_poll(struct file *f, int add);
static void ep_close(struct file *f) {
  struct eventpoll *ep = f->priv;
  while (ep->items) item_free(ep->items);
  kfree(ep);
}
static const struct fops ep_fops = {NULL, NULL, ep_poll, ep_close, NULL};
static struct eventpoll *ep_of(struct file *f) { return f && f->ops == &ep_fops ? f->priv : NULL; }
int ep_is(struct file *f) { return f->ops == &ep_fops; }

/* An epoll descriptor is readable when one of its ready items really is ready. */
static int ep_poll(struct file *f, int add) {
  struct eventpoll *ep = f->priv;
  int ready = 0;
  for (struct epitem *it = ep->rhead, *nx; it; it = nx) {
    nx = it->rnext;
    u32 want = it->events & ~EP_PRIVATE;
    if (want && (it->file->ops->poll(it->file, 0) & (want | EPOLLERR | EPOLLHUP))) { ready = 1; break; }
    if (!it->always) ready_remove(it); /* not ready: it comes back when its queue is woken */
  }
  if (POLL_WAIT(add, !ready)) wq_add(&ep->wq);
  return ready ? POLLIN : 0;
}

long sys_epoll_create1(int flags) {
  if (flags & ~EPOLL_CLOEXEC) return -EINVAL;
  struct eventpoll *ep = kzalloc(sizeof *ep);
  if (!ep) return -ENOMEM;
  ep->rtail = &ep->rhead;
  struct file *f = file_new(&ep_fops, NULL, O_RDWR, ep);
  if (!f) { kfree(ep); return -ENOMEM; }
  ep->self = f;
  int fd = fd_alloc(cur, f, 0);
  if (fd < 0) { file_put(f); return fd; }
  cur->cloexec[fd] = !!(flags & EPOLL_CLOEXEC);
  return fd;
}

static struct epitem *find(struct eventpoll *ep, struct file *f, int fd) {
  for (struct epitem *it = ep->items; it; it = it->next) if (it->file == f && it->fd == fd) return it;
  return NULL;
}
/* nesting: how deep the epolls under t go, and how high the ones above e */
static int depth_down(struct eventpoll *t, struct eventpoll *e, int lvl) {
  if (lvl > EP_MAX_NESTS) return -EINVAL;
  int d = 0;
  for (struct epitem *it = t->items; it; it = it->next) {
    struct eventpoll *s = ep_of(it->file);
    if (!s) continue;
    if (s == e) return -ELOOP;
    int r = depth_down(s, e, lvl + 1);
    if (r < 0) return r;
    if (r + 1 > d) d = r + 1;
  }
  return d;
}
static int depth_up(struct eventpoll *e, int lvl) {
  if (lvl > EP_MAX_NESTS) return lvl;
  int d = 0;
  for (struct epitem *it = ftab[hptr(e->self, FTAB)]; it; it = it->fnext)
    if (it->file == e->self) { int r = depth_up(it->ep, lvl + 1) + 1; if (r > d) d = r; }
  return d;
}

long sys_epoll_ctl(int epfd, int op, int fd, u32 uevent) {
  struct epoll_event ev = {0, {0}};
  if (op != EPOLL_CTL_DEL && copy_from_user(&ev, uevent, sizeof ev)) return -EFAULT;
  struct file *ef = fd_get(epfd), *tf = fd_get(fd);
  if (!ef || !tf) return -EBADF;
  /* Linux refuses files without a poll method: regular files and directories */
  if (!tf->ops->poll || (tf->ino && (S_ISREG(tf->ino->mode) || S_ISDIR(tf->ino->mode)))) return -EPERM;
  struct eventpoll *ep = ep_of(ef);
  if (!ep || ef == tf) return -EINVAL;
  struct epitem *it = find(ep, tf, fd);
  struct eventpoll *tep = ep_of(tf);
  switch (op) {
  case EPOLL_CTL_ADD: {
    if (it) return -EEXIST;
    if ((ev.events & EPOLLEXCLUSIVE) && ((ev.events & ~(EPOLLEXCLUSIVE | EPOLLIN | EPOLLOUT | EPOLLERR | EPOLLHUP | EPOLLWAKEUP | EPOLLET)) || tep))
      return -EINVAL; /* Linux's EPOLLEXCLUSIVE_OK_BITS; not on an epoll. One process wakes at a time anyway */
    if (tep) {
      int down = depth_down(tep, ep, 1);
      if (down < 0) return down;
      if (depth_up(ep, 1) + 1 + down > EP_MAX_NESTS) return -EINVAL;
    }
    if (ep_nitems >= EP_MAX_ITEMS) return -ENOSPC;
    it = kzalloc(sizeof *it);
    if (!it) return -ENOMEM;
    it->ep = ep; it->file = tf; it->fd = fd;
    it->events = (ev.events & ~EPOLLWAKEUP) | EPOLLERR | EPOLLHUP; /* no suspend here: EPOLLWAKEUP is dropped, as Linux does without CAP_BLOCK_SUSPEND */
    it->data = ev.data.u64;
    it->next = ep->items; ep->items = it;
    u32 h = hptr(tf, FTAB);
    it->fnext = ftab[h]; ftab[h] = it;
    ep->nitems++; ep_nitems++;
    break;
  }
  case EPOLL_CTL_MOD:
    if (!it) return -ENOENT;
    if ((ev.events & EPOLLEXCLUSIVE) || (it->events & EPOLLEXCLUSIVE)) return -EINVAL;
    it->events = (ev.events & ~EPOLLWAKEUP) | EPOLLERR | EPOLLHUP;
    it->data = ev.data.u64;
    break;
  case EPOLL_CTL_DEL:
    if (!it) return -ENOENT;
    item_free(it);
    return 0;
  default:
    return -EINVAL;
  }
  /* look now, as Linux does: a file that is already ready is queued at once */
  int m = ep_capture(it);
  if ((m & it->events & ~EP_PRIVATE) || it->always) { ready_add(it); wq_wake(&ep->wq); }
  return 0;
}

/* Hand ready events to the program. Level-triggered items that were reported go back at
 * the end of the list (as Linux, so one busy file cannot starve the others); items that
 * were not looked at stay at the front. */
static long collect(struct eventpoll *ep, u32 uev, int maxev) {
  struct epoll_event out[16];
  int n = 0, nout = 0, fault = 0;
  long copied = 0;
  struct epitem *list = ep->rhead, *keep = NULL, **ktail = &keep;
  ep->rhead = NULL; ep->rtail = &ep->rhead;
  while (list && n < maxev) {
    struct epitem *it = list;
    list = it->rnext;
    it->ready = 0;
    u32 want = it->events & ~EP_PRIVATE;
    if (!want) continue; /* a disabled EPOLLONESHOT item */
    int m = ep_capture(it) & want;
    if (!m) { if (it->always) { it->ready = 1; it->rnext = NULL; *ktail = it; ktail = &it->rnext; } continue; }
    out[nout].events = (u32)m; out[nout].data.u64 = it->data; nout++; n++;
    if (it->events & EPOLLONESHOT) it->events &= EP_PRIVATE;
    else if (!(it->events & EPOLLET) || it->always) { it->ready = 1; it->rnext = NULL; *ktail = it; ktail = &it->rnext; }
    if (nout == 16) {
      if (copy_to_user(uev + copied * sizeof out[0], out, sizeof out)) { fault = 1; nout = 0; break; }
      copied += 16; nout = 0;
    }
  }
  /* the list is: what was not looked at, then the level-triggered ones just reported */
  struct epitem **tail = &list;
  while (*tail) tail = &(*tail)->rnext;
  *tail = keep;
  if (keep) ep->rtail = ktail; else ep->rtail = tail;
  ep->rhead = list;
  if (!list) ep->rtail = &ep->rhead;
  if (fault || (nout && copy_to_user(uev + copied * sizeof out[0], out, nout * sizeof out[0])))
    return copied ? copied : -EFAULT; /* the list is whole again; events not copied are lost, as on Linux */
  return n;
}

/* The temporary signal mask of epoll_pwait, through the state rt_sigsuspend uses. MERGE:
 * the signals branch has sig_mask_begin(set) and sig_mask_end() with these meanings; when
 * both branches meet, these two bodies become those calls and after_unblock goes back to
 * being static in signal.c. */
static long mask_begin(u32 usigmask) {
  u64 old = cur->sig_blocked;
  long e = sys_signal_call(SYS_rt_sigprocmask, 2 /* SIG_SETMASK */, usigmask, 0, 8);
  if (e) return e;
  cur->sig_saved_mask = old;
  cur->in_sigsuspend = 1;
  return cur->state == P_RUN ? 0 : -ERESTARTSYS;
}
static long mask_end(void) {
  if (!cur->in_sigsuspend) return 0;
  cur->sig_blocked = cur->sig_saved_mask; cur->in_sigsuspend = 0;
  after_unblock(cur);
  return cur->state == P_RUN ? 0 : -ERESTARTSYS; /* a signal blocked during the wait killed it */
}

/* timeout_ms < 0: forever. usigmask: the mask to wait with (epoll_pwait), or 0. */
static long ep_wait(int epfd, u32 uev, int maxev, double timeout, u32 usigmask, u32 sigsetsize) {
  struct file *f = fd_get(epfd);
  if (!f) return -EBADF;
  struct eventpoll *ep = ep_of(f);
  if (!ep || maxev <= 0 || maxev > 0x7fffffff / (int)sizeof(struct epoll_event)) return -EINVAL;
  if (!user_ok(uev, (u32)maxev * sizeof(struct epoll_event))) return -EFAULT;
  if (usigmask && !cur->in_sigsuspend) {
    /* wait with this mask; the signal code puts the old one back when a handler interrupts
     * the wait, and the return below does on every other path */
    if (sigsetsize != 8) return -EINVAL;
    long e = mask_begin(usigmask);
    if (e) return e;
  }
  double now = host_now();
  int expired = cur->sleep_until != 0 && now >= cur->sleep_until;
  long n = collect(ep, uev, maxev);
  if (n || timeout == 0 || expired) {
    cur->sleep_until = 0;
    long e = mask_end(); /* epoll_pwait: the caller's mask again */
    return e ? e : n;
  }
  wq_add(&ep->wq);
  if (timeout > 0 && cur->sleep_until == 0) cur->sleep_until = now + timeout;
  double wait = timeout > 0 ? cur->sleep_until - now : -1;
  if (ep->nalways && (wait < 0 || wait > 10)) wait = 10; /* a file epoll cannot hear from: look again every 10 ms */
  return block_nr(wait); /* never restarted: EINTR after a handler, as Linux */
}
long sys_epoll_pwait(int epfd, u32 uev, int maxev, int timeout, u32 usigmask, u32 sigsetsize) {
  return ep_wait(epfd, uev, maxev, timeout < 0 ? -1 : (double)timeout, usigmask, sigsetsize);
}
long sys_epoll_pwait2(int epfd, u32 uev, int maxev, u32 uts, u32 usigmask, u32 sigsetsize) {
  double t = -1;
  if (uts) {
    struct timespec ts;
    if (copy_from_user(&ts, uts, sizeof ts)) return -EFAULT;
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) return -EINVAL;
    t = (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
  }
  return ep_wait(epfd, uev, maxev, t, usigmask, sigsetsize);
}
