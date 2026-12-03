// SPDX-License-Identifier: GPL-2.0-or-later
/* linuxtest: the Linux-only interfaces. epoll, eventfd, timerfd, signalfd, pidfd,
 * memfd_create and seals, rseq, inotify, extended attributes, file handles. Prints ok/FAIL
 * per check and a count, like ktest. Run as pid 1 (root): node tools/run.mjs --init=/bin/linuxtest
 * Children are "linuxtest child-NAME ...". "linuxtest mem" prints kernel memory per object. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <sys/sysinfo.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <sys/inotify.h>
#include <sys/xattr.h>
#include <sys/pidfd.h>
#include <sys/memfd.h>
#include <sys/rseq.h>

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)
static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
static long heap_used(void) { struct sysinfo si; return sysinfo(&si) ? -1 : (long)si.bufferram; }
static char *self = "/bin/linuxtest";
static int child(const char *a1, const char *a2, const char *a3, int out) { /* spawn "linuxtest a1 a2 a3", stdout = out */
  char *argv[] = {self, (char *)a1, (char *)a2, (char *)a3, NULL};
  int map[3] = {0, out, 2};
  return spawn(self, argv, NULL, map);
}
static void reap(int pid) { int st; waitpid(pid, &st, 0); }
static int ep_add(int ep, int fd, unsigned ev, unsigned long long data) {
  struct epoll_event e = {ev, {.u64 = data}};
  return epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
}
static int ep_mod(int ep, int fd, unsigned ev, unsigned long long data) {
  struct epoll_event e = {ev, {.u64 = data}};
  return epoll_ctl(ep, EPOLL_CTL_MOD, fd, &e);
}
static volatile int hits[65];
static void on_sig(int s) { hits[s]++; }

/* ---------------- epoll ---------------- */
static void epoll_checks(void) {
  printf("epoll\n");
  struct epoll_event ev[8];
  errno = 0;
  CHECK("epoll_create1 with an unknown flag: EINVAL", epoll_create1(1) < 0 && errno == EINVAL);
  CHECK("epoll_create(0): EINVAL", epoll_create(0) < 0 && errno == EINVAL);
  int ep = epoll_create1(EPOLL_CLOEXEC);
  CHECK("epoll_create1(EPOLL_CLOEXEC) gives a close-on-exec descriptor", ep >= 0 && fcntl(ep, F_GETFD) == 1);
  int p[2]; pipe(p);
  CHECK("add a pipe's read end", ep_add(ep, p[0], EPOLLIN, 0x1122334455667788ull) == 0);
  CHECK("adding it again: EEXIST", ep_add(ep, p[0], EPOLLIN, 0) < 0 && errno == EEXIST);
  CHECK("MOD of a descriptor not in the set: ENOENT", ep_mod(ep, p[1], EPOLLOUT, 0) < 0 && errno == ENOENT);
  CHECK("DEL of a descriptor not in the set: ENOENT", epoll_ctl(ep, EPOLL_CTL_DEL, p[1], NULL) < 0 && errno == ENOENT);
  CHECK("an epoll cannot watch itself: EINVAL", ep_add(ep, ep, EPOLLIN, 0) < 0 && errno == EINVAL);
  CHECK("an unknown op: EINVAL", epoll_ctl(ep, 9, p[1], ev) < 0 && errno == EINVAL);
  CHECK("a bad descriptor: EBADF", ep_add(ep, 63, EPOLLIN, 0) < 0 && errno == EBADF);
  int rf = open("/tmp/lt-reg", O_CREAT | O_RDWR, 0644);
  CHECK("a regular file: EPERM, as Linux", ep_add(ep, rf, EPOLLIN, 0) < 0 && errno == EPERM);
  int df = open("/tmp", O_RDONLY);
  CHECK("a directory: EPERM", ep_add(ep, df, EPOLLIN, 0) < 0 && errno == EPERM);
  close(df);
  CHECK("epoll_ctl on something that is not an epoll: EINVAL", ep_add(p[1], p[0], EPOLLIN, 0) < 0 && errno == EINVAL);
  CHECK("nothing ready, timeout 0: 0 events", epoll_wait(ep, ev, 8, 0) == 0);
  CHECK("maxevents 0: EINVAL", epoll_wait(ep, ev, 0, 0) < 0 && errno == EINVAL);
  CHECK("an events pointer outside memory: EFAULT", epoll_wait(ep, (void *)0x7ffffff0, 8, 0) < 0 && errno == EFAULT);
  write(p[1], "ab", 2);
  int n = epoll_wait(ep, ev, 8, 0);
  CHECK("level-triggered: one event after a write, with the data word", n == 1 && ev[0].events == EPOLLIN && ev[0].data.u64 == 0x1122334455667788ull);
  CHECK("level-triggered: still reported while data is left", epoll_wait(ep, ev, 8, 0) == 1);
  char b[16];
  read(p[0], b, sizeof b);
  CHECK("level-triggered: nothing after the data is read", epoll_wait(ep, ev, 8, 0) == 0);
  /* edge-triggered */
  CHECK("MOD to EPOLLIN | EPOLLET", ep_mod(ep, p[0], EPOLLIN | EPOLLET, 7) == 0);
  write(p[1], "x", 1);
  CHECK("edge-triggered: one event for a write", epoll_wait(ep, ev, 8, 0) == 1 && ev[0].data.u64 == 7);
  CHECK("edge-triggered: no second event while the data stays", epoll_wait(ep, ev, 8, 0) == 0);
  write(p[1], "y", 1);
  CHECK("edge-triggered: a new write is a new event", epoll_wait(ep, ev, 8, 0) == 1);
  read(p[0], b, sizeof b);
  /* one-shot */
  CHECK("MOD to EPOLLIN | EPOLLONESHOT", ep_mod(ep, p[0], EPOLLIN | EPOLLONESHOT, 8) == 0);
  write(p[1], "z", 1);
  CHECK("one-shot: reported once", epoll_wait(ep, ev, 8, 0) == 1);
  CHECK("one-shot: then disabled, though data is left", epoll_wait(ep, ev, 8, 0) == 0);
  write(p[1], "z", 1);
  CHECK("one-shot: a new write does not wake it either", epoll_wait(ep, ev, 8, 0) == 0);
  CHECK("one-shot: MOD arms it again and it reports at once", ep_mod(ep, p[0], EPOLLIN | EPOLLONESHOT, 9) == 0 && epoll_wait(ep, ev, 8, 0) == 1 && ev[0].data.u64 == 9);
  read(p[0], b, sizeof b);
  /* write side, filling and draining */
  CHECK("add the write end for EPOLLOUT | EPOLLET", ep_add(ep, p[1], EPOLLOUT | EPOLLET, 2) == 0);
  CHECK("the empty pipe's write end is ready", epoll_wait(ep, ev, 8, 0) == 1 && ev[0].events == EPOLLOUT && ev[0].data.u64 == 2);
  fcntl(p[1], F_SETFL, O_NONBLOCK);
  static char big[4096];
  while (write(p[1], big, sizeof big) > 0) ;
  n = epoll_wait(ep, ev, 8, 0);
  CHECK("a full pipe's write end: no event", n == 0 || (n == 1 && ev[0].data.u64 != 2)); /* the read end is a disabled one-shot */
  ep_mod(ep, p[0], EPOLLIN, 1);
  epoll_ctl(ep, EPOLL_CTL_DEL, p[0], NULL);
  CHECK("still no EPOLLOUT while it is full", epoll_wait(ep, ev, 8, 0) == 0);
  read(p[0], big, sizeof big);
  n = epoll_wait(ep, ev, 8, 0);
  CHECK("reading makes room: edge-triggered EPOLLOUT", n == 1 && ev[0].events == EPOLLOUT);
  while (read(p[0], big, sizeof big) == sizeof big && 0) ;
  close(p[0]); /* hang up on the writer */
  n = epoll_wait(ep, ev, 8, 0);
  CHECK("the reader closed: EPOLLERR reported without being asked for", n == 1 && (ev[0].events & EPOLLERR));
  close(p[1]);
  CHECK("closing the last descriptor removes it from the set", epoll_wait(ep, ev, 8, 0) == 0);
  /* hangup on the read side, and a duplicate keeping the file alive */
  pipe(p);
  int d = dup(p[0]);
  ep_add(ep, p[0], EPOLLIN, 5);
  close(p[0]); /* the file is still open through d: Linux keeps the item */
  close(p[1]);
  n = epoll_wait(ep, ev, 8, 0);
  CHECK("the writer closed: EPOLLHUP; an item lives while a duplicate holds the file", n == 1 && (ev[0].events & EPOLLHUP) && ev[0].data.u64 == 5);
  close(d);
  CHECK("closing the duplicate removes the item", epoll_wait(ep, ev, 8, 0) == 0);
  /* many descriptors, a few ready */
  int r[12], w[12];
  for (int i = 0; i < 12; i++) { int q[2]; pipe(q); r[i] = q[0]; w[i] = q[1]; ep_add(ep, r[i], EPOLLIN, 100 + i); }
  write(w[3], "a", 1); write(w[7], "a", 1); write(w[11], "a", 1);
  n = epoll_wait(ep, ev, 8, 0);
  int sum = 0;
  for (int i = 0; i < n; i++) sum += (int)ev[i].data.u64;
  CHECK("12 watched, 3 ready: exactly those 3", n == 3 && sum == 103 + 107 + 111);
  n = epoll_wait(ep, ev, 2, 0);
  int n2 = epoll_wait(ep, ev + 2, 6, 0);
  CHECK("maxevents 2: two now, and the level-triggered ones keep coming", n == 2 && n2 == 3);
  /* fairness: the two reported first go to the back */
  n = epoll_wait(ep, ev, 1, 0);
  int first = (int)ev[0].data.u64;
  n = epoll_wait(ep, ev, 1, 0);
  CHECK("level-triggered items take turns", n == 1 && (int)ev[0].data.u64 != first);
  for (int i = 0; i < 12; i++) { close(r[i]); close(w[i]); }
  CHECK("all closed: the set is empty", epoll_wait(ep, ev, 8, 0) == 0);
  /* waiting */
  pipe(p);
  ep_add(ep, p[0], EPOLLIN, 1);
  double t0 = now_ms();
  n = epoll_wait(ep, ev, 8, 80);
  double dt = now_ms() - t0;
  CHECK("a timeout of 80 ms with nothing ready: 0 after about 80 ms", n == 0 && dt >= 75 && dt < 400);
  int pid = child("child-write", "60", NULL, p[1]);
  t0 = now_ms();
  n = epoll_wait(ep, ev, 8, -1);
  dt = now_ms() - t0;
  CHECK("blocks until another process writes (about 60 ms)", n == 1 && dt >= 40 && dt < 1000);
  reap(pid);
  read(p[0], b, sizeof b);
  /* epoll in ppoll, and epoll in epoll */
  struct pollfd pf = {ep, POLLIN, 0};
  CHECK("an epoll with nothing ready is not readable in ppoll", poll(&pf, 1, 0) == 0);
  write(p[1], "q", 1);
  CHECK("one ready item makes the epoll readable in ppoll", poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN));
  read(p[0], b, sizeof b);
  int outer = epoll_create1(0);
  CHECK("an epoll inside another", ep_add(outer, ep, EPOLLIN, 42) == 0);
  CHECK("the outer one has nothing to report", epoll_wait(outer, ev, 8, 0) == 0);
  write(p[1], "q", 1);
  n = epoll_wait(outer, ev, 8, 0);
  CHECK("a write to the inner one's pipe reaches the outer one", n == 1 && ev[0].data.u64 == 42);
  CHECK("a loop (outer inside inner): ELOOP", ep_add(ep, outer, EPOLLIN, 0) < 0 && errno == ELOOP);
  read(p[0], b, sizeof b);
  pid = child("child-write", "50", NULL, p[1]);
  t0 = now_ms();
  n = epoll_wait(outer, ev, 8, 2000);
  CHECK("the outer one blocks and wakes through the inner one", n == 1 && now_ms() - t0 >= 30);
  reap(pid);
  read(p[0], b, sizeof b);
  close(outer);
  /* nesting depth: a chain of 6 epolls */
  int chain[6];
  chain[0] = epoll_create1(0);
  int depth_ok = 1, refused = 0;
  for (int i = 1; i < 6; i++) {
    chain[i] = epoll_create1(0);
    if (ep_add(chain[i], chain[i - 1], EPOLLIN, 0) < 0) { refused = errno == EINVAL; depth_ok = i; break; }
  }
  CHECK("nesting deeper than Linux allows: EINVAL", refused && depth_ok >= 4);
  for (int i = 0; i < 6; i++) close(chain[i]);
  /* signals: a handler ends the wait with EINTR, even with SA_RESTART */
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_sig; sa.sa_flags = SA_RESTART;
  sigaction(SIGALRM, &sa, NULL);
  struct itimerval it = {{0, 0}, {0, 50000}};
  setitimer(ITIMER_REAL, &it, NULL);
  errno = 0;
  n = epoll_wait(ep, ev, 8, 3000);
  CHECK("a signal handler interrupts epoll_wait: EINTR even with SA_RESTART", n < 0 && errno == EINTR && hits[SIGALRM] == 1);
  /* epoll_pwait: the alarm is blocked during the wait, and runs after it */
  sigset_t blk; sigemptyset(&blk); sigaddset(&blk, SIGALRM);
  setitimer(ITIMER_REAL, &it, NULL);
  t0 = now_ms();
  n = epoll_pwait(ep, ev, 8, 150, &blk);
  dt = now_ms() - t0;
  CHECK("epoll_pwait with SIGALRM blocked: the wait times out instead of EINTR", n == 0 && dt >= 140);
  CHECK("after epoll_pwait the mask is restored and the pending alarm's handler runs once", hits[SIGALRM] == 2);
  struct timespec ts = {0, 30000000};
  t0 = now_ms();
  n = epoll_pwait2(ep, ev, 8, &ts, NULL);
  CHECK("epoll_pwait2 with a 30 ms timespec", n == 0 && now_ms() - t0 >= 25);
  ts.tv_nsec = 1000000000;
  CHECK("epoll_pwait2 with a bad timespec: EINVAL", epoll_pwait2(ep, ev, 8, &ts, NULL) < 0 && errno == EINVAL);
  /* a listening unix socket and a stream */
  int ls = socket(AF_UNIX, SOCK_STREAM, 0);
  struct { unsigned short fam; char path[108]; } addr = {AF_UNIX, "/tmp/lt.sock"};
  unlink("/tmp/lt.sock");
  bind(ls, (void *)&addr, sizeof addr);
  listen(ls, 4);
  ep_add(ep, ls, EPOLLIN, 77);
  pid = child("child-connect", "/tmp/lt.sock", NULL, 1);
  n = epoll_wait(ep, ev, 8, 2000);
  CHECK("a listening unix socket: EPOLLIN when a client connects", n == 1 && ev[0].data.u64 == 77);
  int cs = accept(ls, NULL, NULL);
  reap(pid);
  /* a socket watched before it connects hears of data after it connects */
  int c2 = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK("an unconnected socket can be watched", ep_add(ep, c2, EPOLLIN | EPOLLET, 79) == 0);
  CHECK("nothing to report before it connects", epoll_wait(ep, ev, 8, 0) == 0);
  int conn_ok = connect(c2, (void *)&addr, sizeof addr) == 0;
  int a2 = accept(ls, NULL, NULL);
  write(a2, "x", 1);
  n = epoll_wait(ep, ev, 8, 1000);
  CHECK("after connect, data wakes it (EPOLLIN)", conn_ok && n == 1 && ev[0].data.u64 == 79 && (ev[0].events & EPOLLIN));
  close(a2); close(c2);
  pid = child("child-connect", "/tmp/lt.sock", NULL, 1);
  close(cs);
  cs = accept(ls, NULL, NULL);
  ep_add(ep, cs, EPOLLIN | EPOLLRDHUP, 78);
  n = epoll_wait(ep, ev, 8, 2000);
  CHECK("the accepted stream: EPOLLIN when the client writes", n >= 1 && ev[0].data.u64 == 78);
  reap(pid);
  close(cs); close(ls); unlink("/tmp/lt.sock");
  /* EPOLLRDHUP on a unix socketpair: socketpair and POLLRDHUP come from the files branch;
   * skipped only while socketpair itself is missing, so after the merge it must pass */
  int sv[2];
  long sp = __syscall4(199 /* SYS_socketpair */, AF_UNIX, SOCK_STREAM, 0, sv);
  if (sp == -ENOSYS) printf("  skip  EPOLLRDHUP on a socketpair (no socketpair in this kernel yet)\n");
  else {
    ep_add(ep, sv[0], EPOLLIN | EPOLLRDHUP, 80);
    CHECK("socketpair: nothing to report while the peer is open", sp == 0 && epoll_wait(ep, ev, 8, 0) == 0);
    close(sv[1]);
    n = epoll_wait(ep, ev, 8, 0);
    CHECK("socketpair: the peer closing reports EPOLLRDHUP and EPOLLIN", n == 1 && ev[0].data.u64 == 80 && (ev[0].events & EPOLLRDHUP) && (ev[0].events & EPOLLIN));
    close(sv[0]);
  }
  close(p[0]); close(p[1]); close(rf); unlink("/tmp/lt-reg");
  close(ep);
}

/* ---------------- eventfd ---------------- */
static void eventfd_checks(void) {
  printf("eventfd\n");
  unsigned long long v = 0;
  CHECK("an unknown flag: EINVAL", eventfd(0, 0x40) < 0 && errno == EINVAL);
  int e = eventfd(3, EFD_NONBLOCK);
  CHECK("eventfd(3) reads 3", e >= 0 && read(e, &v, 8) == 8 && v == 3);
  CHECK("then it is empty: EAGAIN", read(e, &v, 8) < 0 && errno == EAGAIN);
  v = 5; write(e, &v, 8); v = 2; write(e, &v, 8);
  CHECK("two writes add up", read(e, &v, 8) == 8 && v == 7);
  char small[4];
  CHECK("a read shorter than 8 bytes: EINVAL", read(e, small, 4) < 0 && errno == EINVAL);
  v = ~0ull;
  CHECK("writing 2^64-1: EINVAL", write(e, &v, 8) < 0 && errno == EINVAL);
  v = ~0ull - 1; write(e, &v, 8); v = 1;
  CHECK("the counter would pass its maximum: EAGAIN", write(e, &v, 8) < 0 && errno == EAGAIN);
  read(e, &v, 8);
  close(e);
  e = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
  unsigned long long a = 0, b = 0;
  read(e, &a, 8); read(e, &b, 8);
  CHECK("EFD_SEMAPHORE: reads 1 at a time", a == 1 && b == 1 && read(e, &v, 8) < 0 && errno == EAGAIN);
  int ep = epoll_create1(0);
  ep_add(ep, e, EPOLLIN | EPOLLOUT, 1);
  struct epoll_event ev[2];
  CHECK("in epoll: writable, not readable when 0", epoll_wait(ep, ev, 2, 0) == 1 && ev[0].events == EPOLLOUT);
  CHECK("eventfd_write", eventfd_write(e, 4) == 0);
  CHECK("readable after a write", epoll_wait(ep, ev, 2, 0) == 1 && ev[0].events == (EPOLLIN | EPOLLOUT));
  eventfd_t got = 0;
  CHECK("eventfd_read (semaphore: 1)", eventfd_read(e, &got) == 0 && got == 1);
  close(ep); close(e);
  e = eventfd(0, 0);
  int pid = child("child-efd", "40", NULL, e);
  double t0 = now_ms();
  CHECK("a blocking read waits for another process's write", read(e, &v, 8) == 8 && v == 9 && now_ms() - t0 >= 25);
  reap(pid);
  close(e);
}

/* ---------------- timerfd ---------------- */
static void timerfd_checks(void) {
  printf("timerfd\n");
  CHECK("an unknown clock: EINVAL", timerfd_create(5, 0) < 0 && errno == EINVAL);
  CHECK("an unknown flag: EINVAL", timerfd_create(CLOCK_MONOTONIC, 1) < 0 && errno == EINVAL);
  int t = timerfd_create(CLOCK_MONOTONIC, 0);
  struct itimerspec its = {{0, 0}, {0, 50000000}}, cur;
  unsigned long long n = 0;
  CHECK("arm a 50 ms one-shot", t >= 0 && timerfd_settime(t, 0, &its, NULL) == 0);
  CHECK("gettime: running, at most 50 ms left", timerfd_gettime(t, &cur) == 0 && cur.it_value.tv_sec == 0 && cur.it_value.tv_nsec > 0 && cur.it_value.tv_nsec <= 50000000);
  double t0 = now_ms();
  CHECK("a blocking read returns 1 expiration after about 50 ms", read(t, &n, 8) == 8 && n == 1 && now_ms() - t0 >= 40);
  CHECK("expired one-shot: gettime reads zero", timerfd_gettime(t, &cur) == 0 && !cur.it_value.tv_sec && !cur.it_value.tv_nsec);
  close(t);
  t = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
  struct itimerspec iv = {{0, 10000000}, {0, 10000000}};
  timerfd_settime(t, 0, &iv, NULL);
  CHECK("non-blocking, not expired yet: EAGAIN", read(t, &n, 8) < 0 && errno == EAGAIN);
  usleep(56000);
  CHECK("a 10 ms interval read after 56 ms counts 5 expirations (4 to 6 allowed)", read(t, &n, 8) == 8 && n >= 4 && n <= 6);
  char small[4];
  CHECK("a read shorter than 8 bytes: EINVAL", read(t, small, 4) < 0 && errno == EINVAL);
  struct itimerspec off = {{0, 0}, {0, 0}}, old;
  CHECK("disarm returns the old setting", timerfd_settime(t, 0, &off, &old) == 0 && old.it_interval.tv_nsec == 10000000);
  usleep(25000);
  CHECK("disarmed: nothing to read", read(t, &n, 8) < 0 && errno == EAGAIN);
  struct itimerspec bad = {{0, 0}, {0, 1000000000}};
  CHECK("a bad timespec: EINVAL", timerfd_settime(t, 0, &bad, NULL) < 0 && errno == EINVAL);
  close(t);
  t = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
  struct itimerspec past = {{0, 0}, {1000, 0}}; /* 1970: long ago */
  CHECK("an absolute wall-clock time in the past expires at once", timerfd_settime(t, TFD_TIMER_ABSTIME, &past, NULL) == 0 && read(t, &n, 8) == 8 && n == 1);
  unsigned long long ticks = 3;
  CHECK("TFD_IOC_SET_TICKS", ioctl(t, TFD_IOC_SET_TICKS, &ticks) == 0 && read(t, &n, 8) == 8 && n == 3);
  close(t);
  t = timerfd_create(CLOCK_MONOTONIC, 0);
  int ep = epoll_create1(0);
  ep_add(ep, t, EPOLLIN, 3);
  struct itimerspec in30 = {{0, 0}, {0, 30000000}};
  timerfd_settime(t, 0, &in30, NULL);
  struct epoll_event ev[2];
  t0 = now_ms();
  int got = epoll_wait(ep, ev, 2, 2000);
  CHECK("in epoll: wakes the wait when it expires (about 30 ms)", got == 1 && ev[0].data.u64 == 3 && now_ms() - t0 >= 20);
  struct pollfd pf = {t, POLLIN, 0};
  CHECK("readable in ppoll until read", poll(&pf, 1, 0) == 1);
  read(t, &n, 8);
  CHECK("not readable after the read", poll(&pf, 1, 0) == 0);
  close(ep); close(t);
}

/* ---------------- signalfd ---------------- */
static void signalfd_checks(void) {
  printf("signalfd\n");
  sigset_t m; sigemptyset(&m); sigaddset(&m, SIGUSR1);
  sigprocmask(SIG_BLOCK, &m, NULL);
  CHECK("a bad mask size: EINVAL", __syscall4(SYS_signalfd4, -1, &m, 4, 0) == -EINVAL);
  int s = signalfd(-1, &m, SFD_NONBLOCK);
  struct signalfd_siginfo si;
  CHECK("nothing pending: EAGAIN", s >= 0 && read(s, &si, sizeof si) < 0 && errno == EAGAIN);
  kill(getpid(), SIGUSR1);
  memset(&si, 0, sizeof si);
  CHECK("a blocked SIGUSR1 is read from it, with the sender's pid", read(s, &si, sizeof si) == sizeof si && si.ssi_signo == SIGUSR1 && si.ssi_pid == (unsigned)getpid());
  sigset_t pend; sigpending(&pend);
  CHECK("reading it takes it off the pending set", !sigismember(&pend, SIGUSR1));
  char small[64];
  CHECK("a buffer smaller than one siginfo: EINVAL", read(s, small, sizeof small) < 0 && errno == EINVAL);
  int ep = epoll_create1(0);
  ep_add(ep, s, EPOLLIN, 4);
  struct epoll_event ev[2];
  CHECK("in epoll: nothing pending, no event", epoll_wait(ep, ev, 2, 0) == 0);
  int pid = child("child-kill", "40", "10", 1); /* SIGUSR1 to us in 40 ms */
  double t0 = now_ms();
  int n = epoll_wait(ep, ev, 2, 2000);
  CHECK("a signal from another process wakes epoll_wait", n == 1 && ev[0].data.u64 == 4 && now_ms() - t0 >= 20);
  read(s, &si, sizeof si);
  CHECK("its siginfo names the child", si.ssi_signo == SIGUSR1 && (int)si.ssi_pid == pid);
  reap(pid);
  sigset_t m2; sigemptyset(&m2); sigaddset(&m2, SIGUSR2);
  sigprocmask(SIG_BLOCK, &m2, NULL);
  CHECK("signalfd(fd, ...) changes the mask of an existing one", signalfd(s, &m2, 0) == s);
  kill(getpid(), SIGUSR2);
  CHECK("then it reads SIGUSR2", read(s, &si, sizeof si) == sizeof si && si.ssi_signo == SIGUSR2);
  int p[2]; pipe(p);
  CHECK("signalfd on a descriptor that is not one: EINVAL", signalfd(p[0], &m, 0) < 0 && errno == EINVAL);
  close(p[0]); close(p[1]);
  close(ep); close(s);
  sigprocmask(SIG_UNBLOCK, &m, NULL); sigprocmask(SIG_UNBLOCK, &m2, NULL);
}

/* ---------------- pidfd ---------------- */
static void pidfd_checks(void) {
  printf("pidfd\n");
  CHECK("pidfd_open(0): EINVAL", pidfd_open(0, 0) < 0 && errno == EINVAL);
  CHECK("pidfd_open of no process: ESRCH", pidfd_open(60, 0) < 0 && errno == ESRCH);
  CHECK("an unknown flag: EINVAL", pidfd_open(getpid(), 2) < 0 && errno == EINVAL);
  int pid = child("child-sleep", "60", NULL, 1);
  int pf = pidfd_open(pid, 0);
  CHECK("pidfd_open of a child; always close-on-exec", pf >= 0 && fcntl(pf, F_GETFD) == 1);
  struct pollfd p = {pf, POLLIN, 0};
  CHECK("not readable while the child runs", poll(&p, 1, 0) == 0);
  char b[8];
  CHECK("read: EINVAL", read(pf, b, 8) < 0 && errno == EINVAL);
  int ep = epoll_create1(0);
  ep_add(ep, pf, EPOLLIN, 6);
  struct epoll_event ev[2];
  int n = epoll_wait(ep, ev, 2, 3000);
  CHECK("epoll_wait wakes when the child exits", n == 1 && ev[0].data.u64 == 6);
  CHECK("readable, not hung up, while it is a zombie", poll(&p, 1, 0) == 1 && p.revents == POLLIN);
  CHECK("signal 0 to a zombie: ESRCH", pidfd_send_signal(pf, 0, NULL, 0) < 0 && errno == ESRCH);
  reap(pid);
  CHECK("POLLHUP once it is reaped", poll(&p, 1, 0) == 1 && (p.revents & POLLHUP));
  /* pids are reused at once: the old pidfd must not reach the new process */
  int pid2 = child("child-sleep", "300", NULL, 1);
  CHECK("an old pidfd does not signal a new process with the same pid", pidfd_send_signal(pf, SIGTERM, NULL, 0) < 0 && errno == ESRCH);
  close(pf); close(ep);
  int pf2 = pidfd_open(pid2, 0);
  CHECK("pidfd_send_signal(SIGTERM) ends a child", pidfd_send_signal(pf2, SIGTERM, NULL, 0) == 0);
  int st = 0;
  waitpid(pid2, &st, 0);
  CHECK("it died of SIGTERM", WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);
  CHECK("unknown flags: EINVAL", pidfd_send_signal(pf2, 0, NULL, 1) < 0 && errno == EINVAL);
  close(pf2);
  int me = pidfd_open(getpid(), 0), pp[2];
  pipe(pp);
  int got = pidfd_getfd(me, pp[1], 0);
  CHECK("pidfd_getfd copies a descriptor, close-on-exec", got >= 0 && fcntl(got, F_GETFD) == 1);
  write(got, "k", 1);
  CHECK("the copy is the same open file", read(pp[0], b, 1) == 1 && b[0] == 'k');
  CHECK("pidfd_getfd of a closed descriptor: EBADF", pidfd_getfd(me, 50, 0) < 0 && errno == EBADF);
  int np[2]; pipe(np);
  CHECK("pidfd calls on something that is not a pidfd: EBADF", pidfd_send_signal(np[0], 0, NULL, 0) < 0 && errno == EBADF);
  close(np[0]); close(np[1]);
  close(got); close(pp[0]); close(pp[1]); close(me);
}

/* ---------------- memfd ---------------- */
static void memfd_checks(void) {
  printf("memfd\n");
  long h0 = heap_used();
  int m = memfd_create("test", 0);
  char b[64];
  CHECK("memfd_create", m >= 0);
  CHECK("write and read back", write(m, "hello", 5) == 5 && lseek(m, 0, SEEK_SET) == 0 && read(m, b, 5) == 5 && !memcmp(b, "hello", 5));
  struct stat st;
  CHECK("fstat: a regular file, 5 bytes, no links", fstat(m, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 5 && st.st_nlink == 0);
  char lp[32], tgt[64] = {0};
  snprintf(lp, sizeof lp, "/proc/self/fd/%d", m);
  CHECK("its /proc/self/fd link reads /memfd:test (deleted)", readlink(lp, tgt, sizeof tgt - 1) > 0 && !strcmp(tgt, "/memfd:test (deleted)"));
  CHECK("without MFD_ALLOW_SEALING: F_SEAL_SEAL is set", fcntl(m, F_GET_SEALS) == F_SEAL_SEAL);
  CHECK("so adding a seal fails: EPERM", fcntl(m, F_ADD_SEALS, F_SEAL_WRITE) < 0 && errno == EPERM);
  close(m);
  h0 = heap_used(); /* after the readlink: /proc keeps its link inodes until the process ends */
  m = memfd_create("again", 0);
  write(m, b, 64);
  close(m);
  long h1 = heap_used();
  CHECK("closing it gives the memory back", h1 <= h0);
  m = memfd_create("seal", MFD_ALLOW_SEALING | MFD_CLOEXEC);
  CHECK("MFD_CLOEXEC; no seals with MFD_ALLOW_SEALING", fcntl(m, F_GETFD) == 1 && fcntl(m, F_GET_SEALS) == 0);
  write(m, "0123456789", 10);
  CHECK("F_SEAL_GROW", fcntl(m, F_ADD_SEALS, F_SEAL_GROW) == 0 && fcntl(m, F_GET_SEALS) == F_SEAL_GROW);
  CHECK("sealed against growing: ftruncate to more fails", ftruncate(m, 20) < 0 && errno == EPERM);
  CHECK("a write past the end fails", write(m, "x", 1) < 0 && errno == EPERM);
  CHECK("a write inside works", pwrite(m, "AB", 2, 0) == 2);
  CHECK("shrinking works", ftruncate(m, 8) == 0);
  CHECK("F_SEAL_SHRINK: ftruncate to less fails", fcntl(m, F_ADD_SEALS, F_SEAL_SHRINK) == 0 && ftruncate(m, 4) < 0 && errno == EPERM);
  CHECK("F_SEAL_WRITE: writes fail", fcntl(m, F_ADD_SEALS, F_SEAL_WRITE) == 0 && pwrite(m, "x", 1, 0) < 0 && errno == EPERM);
  CHECK("reading still works", pread(m, b, 2, 0) == 2 && b[0] == 'A');
  CHECK("F_SEAL_SEAL: no more seals", fcntl(m, F_ADD_SEALS, F_SEAL_SEAL) == 0 && fcntl(m, F_ADD_SEALS, F_SEAL_EXEC) < 0 && errno == EPERM);
  close(m);
  m = memfd_create("noexec", MFD_NOEXEC_SEAL);
  CHECK("MFD_NOEXEC_SEAL: mode 0666 and F_SEAL_EXEC; chmod +x refused", fstat(m, &st) == 0 && (st.st_mode & 0777) == 0666 && (fcntl(m, F_GET_SEALS) & F_SEAL_EXEC) && fchmod(m, 0755) < 0 && errno == EPERM);
  close(m);
  char longname[260];
  memset(longname, 'n', sizeof longname); longname[250] = 0;
  CHECK("a name of 250 bytes: EINVAL", memfd_create(longname, 0) < 0 && errno == EINVAL);
  CHECK("unknown flags: EINVAL", memfd_create("x", 0x100) < 0 && errno == EINVAL);
  CHECK("MFD_EXEC with MFD_NOEXEC_SEAL: EINVAL", memfd_create("x", MFD_EXEC | MFD_NOEXEC_SEAL) < 0 && errno == EINVAL);
  int rf = open("/tmp/lt-plain", O_CREAT | O_RDWR, 0644);
  CHECK("F_GET_SEALS on an ordinary file: EINVAL", fcntl(rf, F_GET_SEALS) < 0 && errno == EINVAL);
  close(rf); unlink("/tmp/lt-plain");
}

/* ---------------- rseq ---------------- */
static struct rseq rs, rs2;
static void rseq_checks(void) {
  printf("rseq\n");
  rs.cpu_id = 77;
  CHECK("register", __syscall4(SYS_rseq, &rs, 32, 0, 0x53053053) == 0);
  CHECK("cpu_id and cpu_id_start are 0 (one CPU)", rs.cpu_id == 0 && rs.cpu_id_start == 0);
  CHECK("the same registration again: EBUSY", __syscall4(SYS_rseq, &rs, 32, 0, 0x53053053) == -EBUSY);
  CHECK("another area while registered: EINVAL", __syscall4(SYS_rseq, &rs2, 32, 0, 0x53053053) == -EINVAL);
  CHECK("unregister with the wrong signature: EPERM", __syscall4(SYS_rseq, &rs, 32, RSEQ_FLAG_UNREGISTER, 1) == -EPERM);
  CHECK("unregister", __syscall4(SYS_rseq, &rs, 32, RSEQ_FLAG_UNREGISTER, 0x53053053) == 0 && (int)rs.cpu_id == -1);
  CHECK("unregister again: EINVAL", __syscall4(SYS_rseq, &rs, 32, RSEQ_FLAG_UNREGISTER, 0x53053053) == -EINVAL);
  CHECK("a misaligned area: EINVAL", __syscall4(SYS_rseq, (char *)&rs + 4, 32, 0, 0) == -EINVAL);
  CHECK("a length under 32: EINVAL", __syscall4(SYS_rseq, &rs, 16, 0, 0) == -EINVAL);
  CHECK("an unknown flag: EINVAL", __syscall4(SYS_rseq, &rs, 32, 2, 0) == -EINVAL);
  CHECK("register again after unregistering", __syscall4(SYS_rseq, &rs, 32, 0, 1) == 0);
  int st, pid = child("child-rseq", NULL, NULL, 1);
  waitpid(pid, &st, 0);
  CHECK("a new program starts unregistered and can register", WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/* ---------------- inotify ---------------- */
static int in_read(int fd, struct inotify_event **evs, char *buf, int cap) {
  int n = read(fd, buf, cap), k = 0;
  for (int off = 0; n > 0 && off < n && k < 16; ) {
    struct inotify_event *e = (struct inotify_event *)(buf + off);
    evs[k++] = e;
    off += sizeof *e + e->len;
  }
  return k;
}
static void inotify_checks(void) {
  printf("inotify\n");
  static char buf[4096] __attribute__((aligned(8)));
  struct inotify_event *e[16];
  mkdir("/tmp/lt-dir", 0755);
  int in = inotify_init1(IN_NONBLOCK);
  CHECK("inotify_init1", in >= 0);
  CHECK("unknown flags: EINVAL", inotify_init1(1) < 0 && errno == EINVAL);
  CHECK("a mask with no events: EINVAL", inotify_add_watch(in, "/tmp/lt-dir", 0) < 0 && errno == EINVAL);
  CHECK("a missing path: ENOENT", inotify_add_watch(in, "/tmp/lt-none", IN_ALL_EVENTS) < 0 && errno == ENOENT);
  int wd = inotify_add_watch(in, "/tmp/lt-dir", IN_ALL_EVENTS);
  CHECK("watch a directory", wd > 0);
  CHECK("IN_MASK_CREATE on a watched path: EEXIST", inotify_add_watch(in, "/tmp/lt-dir", IN_CREATE | IN_MASK_CREATE) < 0 && errno == EEXIST);
  CHECK("the same path again: the same watch descriptor", inotify_add_watch(in, "/tmp/lt-dir", IN_ALL_EVENTS) == wd);
  CHECK("no events yet: EAGAIN", read(in, buf, sizeof buf) < 0 && errno == EAGAIN);
  int f = open("/tmp/lt-dir/a", O_CREAT | O_WRONLY, 0644);
  int k = in_read(in, e, buf, sizeof buf);
  CHECK("create: IN_CREATE \"a\", then IN_OPEN \"a\"", k == 2 && e[0]->wd == wd && e[0]->mask == IN_CREATE && !strcmp(e[0]->name, "a") && e[1]->mask == IN_OPEN && e[0]->len % 16 == 0);
  write(f, "x", 1); write(f, "y", 1);
  k = in_read(in, e, buf, sizeof buf);
  CHECK("two writes: one IN_MODIFY (the same event twice in a row is merged)", k == 1 && e[0]->mask == IN_MODIFY && !strcmp(e[0]->name, "a"));
  close(f);
  k = in_read(in, e, buf, sizeof buf);
  CHECK("close after writing: IN_CLOSE_WRITE", k == 1 && e[0]->mask == IN_CLOSE_WRITE);
  f = open("/tmp/lt-dir/a", O_RDONLY);
  read(f, buf + 2048, 1);
  close(f);
  k = in_read(in, e, buf, sizeof buf);
  CHECK("open, read, close: IN_OPEN, IN_ACCESS, IN_CLOSE_NOWRITE", k == 3 && e[0]->mask == IN_OPEN && e[1]->mask == IN_ACCESS && e[2]->mask == IN_CLOSE_NOWRITE);
  chmod("/tmp/lt-dir/a", 0600);
  k = in_read(in, e, buf, sizeof buf);
  CHECK("chmod: IN_ATTRIB", k == 1 && e[0]->mask == IN_ATTRIB);
  rename("/tmp/lt-dir/a", "/tmp/lt-dir/b");
  k = in_read(in, e, buf, sizeof buf);
  CHECK("rename: IN_MOVED_FROM \"a\" and IN_MOVED_TO \"b\" with one cookie", k == 2 && e[0]->mask == IN_MOVED_FROM && !strcmp(e[0]->name, "a") && e[1]->mask == IN_MOVED_TO && !strcmp(e[1]->name, "b") && e[0]->cookie && e[0]->cookie == e[1]->cookie);
  mkdir("/tmp/lt-dir/sub", 0755);
  k = in_read(in, e, buf, sizeof buf);
  CHECK("mkdir: IN_CREATE | IN_ISDIR", k == 1 && e[0]->mask == (IN_CREATE | IN_ISDIR) && !strcmp(e[0]->name, "sub"));
  rmdir("/tmp/lt-dir/sub");
  k = in_read(in, e, buf, sizeof buf);
  CHECK("rmdir: IN_DELETE | IN_ISDIR", k == 1 && e[0]->mask == (IN_DELETE | IN_ISDIR));
  int wf = inotify_add_watch(in, "/tmp/lt-dir/b", IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF);
  CHECK("watch a file too", wf > 0 && wf != wd);
  f = open("/tmp/lt-dir/b", O_WRONLY);
  in_read(in, e, buf, sizeof buf); /* IN_OPEN on the directory */
  write(f, "z", 1);
  close(f);
  k = in_read(in, e, buf, sizeof buf);
  int self = -1, dir = -1;
  for (int i = 0; i < k; i++) { if (e[i]->wd == wf && e[i]->mask == IN_MODIFY && !e[i]->len) self = i; if (e[i]->wd == wd && e[i]->mask == IN_MODIFY && e[i]->len) dir = i; }
  CHECK("a write is reported to the file's watch (no name) and the directory's (with the name)", self >= 0 && dir >= 0);
  unlink("/tmp/lt-dir/b");
  k = in_read(in, e, buf, sizeof buf);
  int del = 0, dself = 0, ign = 0;
  for (int i = 0; i < k; i++) { if (e[i]->wd == wd && e[i]->mask == IN_DELETE) del = 1; if (e[i]->wd == wf && e[i]->mask == IN_DELETE_SELF) dself = 1; if (e[i]->wd == wf && e[i]->mask == IN_IGNORED) ign = 1; }
  CHECK("unlink: IN_DELETE on the directory, IN_DELETE_SELF and IN_IGNORED on the file", del && dself && ign);
  CHECK("that watch is gone: rm_watch gives EINVAL", inotify_rm_watch(in, wf) < 0 && errno == EINVAL);
  int ep = epoll_create1(0);
  ep_add(ep, in, EPOLLIN, 9);
  struct epoll_event ev[2];
  CHECK("in epoll: nothing queued, no event", epoll_wait(ep, ev, 2, 0) == 0);
  close(open("/tmp/lt-dir/c", O_CREAT | O_WRONLY, 0644));
  CHECK("in epoll: an event makes it readable", epoll_wait(ep, ev, 2, 0) == 1 && ev[0].data.u64 == 9);
  int avail = 0;
  CHECK("FIONREAD: bytes queued", ioctl(in, FIONREAD, &avail) == 0 && avail == 3 * (int)(sizeof(struct inotify_event) + 16));
  CHECK("a buffer too small for one event: EINVAL", read(in, buf, 8) < 0 && errno == EINVAL);
  in_read(in, e, buf, sizeof buf);
  CHECK("inotify_rm_watch: IN_IGNORED", inotify_rm_watch(in, wd) == 0 && in_read(in, e, buf, sizeof buf) == 1 && e[0]->mask == IN_IGNORED && e[0]->wd == wd);
  close(open("/tmp/lt-dir/d", O_CREAT | O_WRONLY, 0644));
  CHECK("no events after the watch is removed", read(in, buf, sizeof buf) < 0 && errno == EAGAIN);
  int fw = open("/tmp/lt-dir/c", O_RDONLY);
  CHECK("IN_ONLYDIR on a file: ENOTDIR", inotify_add_watch(in, "/tmp/lt-dir/c", IN_MODIFY | IN_ONLYDIR) < 0 && errno == ENOTDIR);
  close(fw);
  int w1 = inotify_add_watch(in, "/tmp/lt-dir", IN_CREATE | IN_ONESHOT);
  close(open("/tmp/lt-dir/e", O_CREAT | O_WRONLY, 0644));
  close(open("/tmp/lt-dir/f", O_CREAT | O_WRONLY, 0644));
  k = in_read(in, e, buf, sizeof buf);
  CHECK("IN_ONESHOT: one event, then IN_IGNORED", k == 2 && e[0]->wd == w1 && e[0]->mask == IN_CREATE && e[1]->mask == IN_IGNORED);
  { /* the queue is bounded: 16384 events, then one IN_Q_OVERFLOW */
    int q = inotify_init1(IN_NONBLOCK), qf = open("/tmp/lt-dir/q", O_CREAT | O_WRONLY, 0644);
    inotify_add_watch(q, "/tmp/lt-dir/q", IN_MODIFY | IN_ATTRIB);
    for (int i = 0; i < 8300; i++) { write(qf, "x", 1); fchmod(qf, 0600 | (i & 1)); } /* alternating, so nothing merges */
    long total = 0, overflow = 0, last_over = 0;
    static char qb[65536] __attribute__((aligned(8)));
    for (;;) {
      int r = read(q, qb, sizeof qb);
      if (r <= 0) break;
      for (int off = 0; off < r; ) { struct inotify_event *ev = (struct inotify_event *)(qb + off); total++; last_over = ev->mask == IN_Q_OVERFLOW && ev->wd == -1; overflow += last_over; off += sizeof *ev + ev->len; }
    }
    CHECK("16600 events: 16384 kept, then one IN_Q_OVERFLOW (wd -1) last", total == 16385 && overflow == 1 && last_over);
    close(qf); close(q); unlink("/tmp/lt-dir/q");
  }
  char lp[32], tgt[64] = {0};
  snprintf(lp, sizeof lp, "/proc/self/fd/%d", in);
  CHECK("its /proc/self/fd link reads anon_inode:inotify", readlink(lp, tgt, sizeof tgt - 1) > 0 && !strcmp(tgt, "anon_inode:inotify"));
  long h0 = heap_used();
  int wq = inotify_add_watch(in, "/tmp/lt-dir", IN_CREATE);
  for (int i = 0; i < 30; i++) { char p[40]; snprintf(p, sizeof p, "/tmp/lt-dir/g%d", i); close(open(p, O_CREAT | O_WRONLY, 0644)); unlink(p); }
  close(in);
  CHECK("closing the instance frees its watches and queued events", heap_used() <= h0 + 64 && wq > 0);
  close(ep);
  const char *names[] = {"c", "d", "e", "f"};
  for (int i = 0; i < 4; i++) { char p[40]; snprintf(p, sizeof p, "/tmp/lt-dir/%s", names[i]); unlink(p); }
  rmdir("/tmp/lt-dir");
}

/* ---------------- extended attributes and handles ---------------- */
static void xattr_checks(void) {
  printf("xattr\n");
  int f = open("/tmp/lt-x", O_CREAT | O_RDWR, 0644);
  write(f, "data", 4);
  char v[64], list[128];
  CHECK("setxattr user.color", setxattr("/tmp/lt-x", "user.color", "blue", 4, 0) == 0);
  CHECK("getxattr with size 0 gives the size", getxattr("/tmp/lt-x", "user.color", NULL, 0) == 4);
  CHECK("getxattr gives the value", getxattr("/tmp/lt-x", "user.color", v, sizeof v) == 4 && !memcmp(v, "blue", 4));
  CHECK("a buffer too small: ERANGE", getxattr("/tmp/lt-x", "user.color", v, 2) < 0 && errno == ERANGE);
  CHECK("XATTR_CREATE on an existing name: EEXIST", setxattr("/tmp/lt-x", "user.color", "red", 3, XATTR_CREATE) < 0 && errno == EEXIST);
  CHECK("XATTR_REPLACE on a missing name: ENODATA", setxattr("/tmp/lt-x", "user.size", "1", 1, XATTR_REPLACE) < 0 && errno == ENODATA);
  CHECK("replace", setxattr("/tmp/lt-x", "user.color", "red", 3, XATTR_REPLACE) == 0 && getxattr("/tmp/lt-x", "user.color", v, sizeof v) == 3);
  CHECK("fsetxattr on a descriptor", fsetxattr(f, "user.size", "", 0, 0) == 0 && fgetxattr(f, "user.size", v, sizeof v) == 0);
  CHECK("trusted.* as root", setxattr("/tmp/lt-x", "trusted.t", "1", 1, 0) == 0);
  { int st, pid = child("child-xuser", NULL, NULL, 1); waitpid(pid, &st, 0);
    CHECK("as uid 1000: reading trusted.* gives ENODATA, writing it EPERM, and it is not listed", WIFEXITED(st) && WEXITSTATUS(st) == 0); }
  long n = listxattr("/tmp/lt-x", list, sizeof list);
  int seen = 0;
  for (long o = 0; o < n; o += strlen(list + o) + 1) seen += !strcmp(list + o, "user.color") + !strcmp(list + o, "user.size") + !strcmp(list + o, "trusted.t");
  CHECK("listxattr names all three", n == (long)(sizeof "user.color" + sizeof "user.size" + sizeof "trusted.t") && seen == 3);
  CHECK("listxattr with size 0 gives the size", listxattr("/tmp/lt-x", NULL, 0) == n);
  CHECK("listxattr with a short buffer: ERANGE", listxattr("/tmp/lt-x", list, 4) < 0 && errno == ERANGE);
  CHECK("system.* (ACLs): EOPNOTSUPP", setxattr("/tmp/lt-x", "system.posix_acl_access", "x", 1, 0) < 0 && errno == EOPNOTSUPP);
  CHECK("an unknown namespace: EOPNOTSUPP", setxattr("/tmp/lt-x", "other.x", "x", 1, 0) < 0 && errno == EOPNOTSUPP);
  CHECK("an empty name: ERANGE", setxattr("/tmp/lt-x", "", "x", 1, 0) < 0 && errno == ERANGE);
  CHECK("nothing after the prefix (\"user.\"): EINVAL", setxattr("/tmp/lt-x", "user.", "x", 1, 0) < 0 && errno == EINVAL && getxattr("/tmp/lt-x", "user.", v, sizeof v) < 0 && errno == EINVAL);
  static char huge[70000];
  static char v60k[60000];
  int fill = setxattr("/tmp/lt-x", "trusted.a", v60k, sizeof v60k, 0) == 0 && setxattr("/tmp/lt-x", "security.b", v60k, sizeof v60k, 0) == 0;
  CHECK("128 KiB per inode, every namespace together: ENOSPC beyond", fill && setxattr("/tmp/lt-x", "trusted.c", v60k, 20000, 0) < 0 && errno == ENOSPC);
  removexattr("/tmp/lt-x", "trusted.a"); removexattr("/tmp/lt-x", "security.b");
  CHECK("a value over 64 KiB: E2BIG", setxattr("/tmp/lt-x", "user.big", huge, sizeof huge, 0) < 0 && errno == E2BIG);
  CHECK("bad flags: EINVAL", setxattr("/tmp/lt-x", "user.q", "x", 1, 4) < 0 && errno == EINVAL);
  symlink("/tmp/lt-x", "/tmp/lt-xl");
  CHECK("getxattr follows a symbolic link", getxattr("/tmp/lt-xl", "user.color", v, sizeof v) == 3);
  CHECK("lsetxattr user.* on the link itself: EPERM", lsetxattr("/tmp/lt-xl", "user.a", "x", 1, 0) < 0 && errno == EPERM);
  CHECK("lgetxattr on the link: ENODATA", lgetxattr("/tmp/lt-xl", "user.color", v, sizeof v) < 0 && errno == ENODATA);
  unlink("/tmp/lt-xl");
  CHECK("removexattr", removexattr("/tmp/lt-x", "user.color") == 0 && getxattr("/tmp/lt-x", "user.color", v, sizeof v) < 0 && errno == ENODATA);
  CHECK("removing it again: ENODATA", removexattr("/tmp/lt-x", "user.color") < 0 && errno == ENODATA);
  int p[2]; pipe(p);
  CHECK("fgetxattr on a pipe: EOPNOTSUPP", fgetxattr(p[0], "user.x", v, sizeof v) < 0 && errno == EOPNOTSUPP);
  close(p[0]); close(p[1]);
  /* file handles */
  static union { struct file_handle h; unsigned char b[sizeof(struct file_handle) + MAX_HANDLE_SZ]; } fh;
  int mnt = 0;
  fh.h.handle_bytes = 0;
  CHECK("name_to_handle_at with no room: EOVERFLOW and the size needed", name_to_handle_at(AT_FDCWD, "/tmp/lt-x", &fh.h, &mnt, 0) < 0 && errno == EOVERFLOW && fh.h.handle_bytes == 8);
  fh.h.handle_bytes = MAX_HANDLE_SZ;
  CHECK("name_to_handle_at", name_to_handle_at(AT_FDCWD, "/tmp/lt-x", &fh.h, &mnt, 0) == 0 && fh.h.handle_bytes == 8 && mnt == 1);
  int g = open_by_handle_at(AT_FDCWD, &fh.h, O_RDONLY);
  char d[8] = {0};
  CHECK("open_by_handle_at opens that file", g >= 0 && read(g, d, 4) == 4 && !memcmp(d, "data", 4));
  close(g);
  ((unsigned *)fh.h.f_handle)[1] ^= 1; /* the boot number: as if made before a reload */
  CHECK("a handle from another boot: ESTALE", open_by_handle_at(AT_FDCWD, &fh.h, O_RDONLY) < 0 && errno == ESTALE);
  ((unsigned *)fh.h.f_handle)[1] ^= 1;
  fh.h.handle_bytes = MAX_HANDLE_SZ + 1;
  CHECK("a handle size over MAX_HANDLE_SZ: EINVAL", name_to_handle_at(AT_FDCWD, "/tmp/lt-x", &fh.h, &mnt, 0) < 0 && errno == EINVAL);
  fh.h.handle_bytes = MAX_HANDLE_SZ;
  CHECK("/proc has no handles: EOPNOTSUPP", name_to_handle_at(AT_FDCWD, "/proc/self/status", &fh.h, &mnt, 0) < 0 && errno == EOPNOTSUPP);
  name_to_handle_at(AT_FDCWD, "/tmp/lt-x", &fh.h, &mnt, 0);
  close(f);
  long h0 = heap_used();
  unlink("/tmp/lt-x");
  CHECK("after unlink the handle is stale: ESTALE", open_by_handle_at(AT_FDCWD, &fh.h, O_RDONLY) < 0 && errno == ESTALE);
  CHECK("unlinking a file frees its attributes", heap_used() < h0);
}

/* /proc/self/fd names of the anonymous descriptors */
static void name_checks(void) {
  printf("names\n");
  int fds[5] = {eventfd(0, 0), timerfd_create(CLOCK_MONOTONIC, 0), epoll_create1(0), -1, pidfd_open(getpid(), 0)};
  sigset_t m; sigemptyset(&m);
  fds[3] = signalfd(-1, &m, 0);
  const char *want[5] = {"anon_inode:[eventfd]", "anon_inode:[timerfd]", "anon_inode:[eventpoll]", "anon_inode:[signalfd]", "anon_inode:[pidfd]"};
  int good = 0;
  for (int i = 0; i < 5; i++) {
    char lp[32], tgt[64] = {0};
    snprintf(lp, sizeof lp, "/proc/self/fd/%d", fds[i]);
    if (readlink(lp, tgt, sizeof tgt - 1) > 0 && !strcmp(tgt, want[i])) good++;
    else printf("        %s reads \"%s\"\n", lp, tgt);
    close(fds[i]);
  }
  CHECK("eventfd, timerfd, epoll, signalfd and pidfd read as anon_inode:[...]", good == 5);
}

/* kernel memory per object, for docs/syscalls/linux-only.md */
static void mem_report(void) {
  enum { N = 20 };
  int p[N][2], ep = epoll_create1(0), fds[N];
  for (int i = 0; i < N; i++) pipe(p[i]);
  long h0 = heap_used();
  for (int i = 0; i < N; i++) ep_add(ep, p[i][0], EPOLLIN, i);
  long h1 = heap_used();
  printf("epoll: %ld bytes per watched descriptor\n", (h1 - h0) / N);
  close(ep);
  for (int i = 0; i < N; i++) { close(p[i][0]); close(p[i][1]); }
  h0 = heap_used(); ep = epoll_create1(0); h1 = heap_used();
  printf("epoll instance: %ld bytes (with its open file)\n", h1 - h0);
  close(ep);
  h0 = heap_used(); for (int i = 0; i < N; i++) fds[i] = eventfd(0, 0); h1 = heap_used();
  printf("eventfd: %ld bytes each\n", (h1 - h0) / N);
  for (int i = 0; i < N; i++) close(fds[i]);
  h0 = heap_used(); for (int i = 0; i < N; i++) fds[i] = timerfd_create(CLOCK_MONOTONIC, 0); h1 = heap_used();
  printf("timerfd: %ld bytes each\n", (h1 - h0) / N);
  for (int i = 0; i < N; i++) close(fds[i]);
  sigset_t m; sigemptyset(&m);
  h0 = heap_used(); for (int i = 0; i < N; i++) fds[i] = signalfd(-1, &m, 0); h1 = heap_used();
  printf("signalfd: %ld bytes each\n", (h1 - h0) / N);
  for (int i = 0; i < N; i++) close(fds[i]);
  h0 = heap_used(); for (int i = 0; i < N; i++) fds[i] = pidfd_open(getpid(), 0); h1 = heap_used();
  printf("pidfd: %ld bytes each\n", (h1 - h0) / N);
  for (int i = 0; i < N; i++) close(fds[i]);
  h0 = heap_used(); for (int i = 0; i < N; i++) fds[i] = memfd_create("m", 0); h1 = heap_used();
  printf("memfd (empty): %ld bytes each\n", (h1 - h0) / N);
  for (int i = 0; i < N; i++) close(fds[i]);
  int in = inotify_init1(IN_NONBLOCK);
  mkdir("/tmp/lt-m", 0755);
  char path[40];
  for (int i = 0; i < N; i++) { snprintf(path, sizeof path, "/tmp/lt-m/%d", i); close(open(path, O_CREAT | O_WRONLY, 0644)); }
  h0 = heap_used();
  for (int i = 0; i < N; i++) { snprintf(path, sizeof path, "/tmp/lt-m/%d", i); inotify_add_watch(in, path, IN_ATTRIB); }
  h1 = heap_used();
  printf("inotify watch: %ld bytes each\n", (h1 - h0) / N);
  h0 = heap_used();
  for (int i = 0; i < N; i++) { snprintf(path, sizeof path, "/tmp/lt-m/%d", i); chmod(path, 0600 + (i & 1)); }
  h1 = heap_used();
  printf("inotify event without a name: %ld bytes each\n", (h1 - h0) / N);
  close(in);
  int x = open("/tmp/lt-m/0", O_RDWR);
  h0 = heap_used(); fsetxattr(x, "user.a", "1234", 4, 0); h1 = heap_used();
  printf("first extended attribute (name 6, value 4): %ld bytes\n", h1 - h0);
  h0 = heap_used(); fsetxattr(x, "user.b", "1234", 4, 0); h1 = heap_used();
  printf("next one: %ld bytes\n", h1 - h0);
  close(x);
  for (int i = 0; i < N; i++) { snprintf(path, sizeof path, "/tmp/lt-m/%d", i); unlink(path); }
  rmdir("/tmp/lt-m");
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "child-write")) { usleep(atoi(argv[2]) * 1000); write(1, "w", 1); return 0; }
  if (argc > 1 && !strcmp(argv[1], "child-efd")) { usleep(atoi(argv[2]) * 1000); unsigned long long v = 9; write(1, &v, 8); return 0; }
  if (argc > 1 && !strcmp(argv[1], "child-kill")) { usleep(atoi(argv[2]) * 1000); kill(getppid(), atoi(argv[3])); return 0; }
  if (argc > 1 && !strcmp(argv[1], "child-sleep")) { usleep(atoi(argv[2]) * 1000); return 0; }
  if (argc > 1 && !strcmp(argv[1], "child-rseq")) return __syscall4(SYS_rseq, &rs, 32, 0, 5) == 0 && rs.cpu_id == 0 ? 0 : 1;
  if (argc > 1 && !strcmp(argv[1], "child-connect")) {
    struct { unsigned short fam; char path[108]; } addr = {AF_UNIX, ""};
    strncpy(addr.path, argv[2], sizeof addr.path - 1);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(s, (void *)&addr, sizeof addr)) return 2;
    usleep(30000);
    write(s, "hi", 2);
    usleep(30000);
    return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "child-xuser")) {
    if (setresgid(1000, 1000, 1000) || setresuid(1000, 1000, 1000)) return 9;
    char v[8], l[256];
    if (getxattr("/tmp/lt-x", "trusted.t", v, sizeof v) >= 0 || errno != ENODATA) return 1;
    if (setxattr("/tmp/lt-x", "trusted.u", "1", 1, 0) >= 0 || errno != EPERM) return 2;
    long n = listxattr("/tmp/lt-x", l, sizeof l);
    for (long o = 0; o < n; o += strlen(l + o) + 1) if (!strncmp(l + o, "trusted.", 8)) return 3;
    return n >= 0 ? 0 : 4;
  }
  if (argc > 1 && !strcmp(argv[1], "mem")) { mem_report(); return 0; }
  epoll_checks();
  eventfd_checks();
  timerfd_checks();
  signalfd_checks();
  pidfd_checks();
  memfd_checks();
  rseq_checks();
  inotify_checks();
  xattr_checks();
  name_checks();
  printf("linuxtest: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
