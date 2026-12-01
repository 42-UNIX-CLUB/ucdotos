// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: Linux-only interfaces (epoll, eventfd, signalfd, timerfd, inotify,
 * extended attributes, memfd and seals, rseq, pidfds, file handles, io_uring_setup). */
#include "sp.h"
#include <spawn.h>
#ifndef __wasm__
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <sys/inotify.h>
#include <sys/xattr.h>
#include <sys/mman.h>
#include <poll.h>
#endif
#ifndef EPOLL_CTL_ADD
#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3
#endif
#ifndef EPOLLIN
#define EPOLLIN 0x001
#define EPOLLOUT 0x004
#define EPOLLHUP 0x010
#endif
#ifndef EPOLLEXCLUSIVE
#define EPOLLEXCLUSIVE (1u << 28)
#endif
#ifndef EPOLLONESHOT
#define EPOLLONESHOT (1u << 30)
#define EPOLLET (1u << 31)
#endif
#ifndef EPOLL_CLOEXEC
#define EPOLL_CLOEXEC O_CLOEXEC
#endif
#ifndef FD_CLOEXEC
#define FD_CLOEXEC 1
#endif
#ifndef EFD_SEMAPHORE
#define EFD_SEMAPHORE 1
#endif
#ifndef SFD_NONBLOCK
#define SFD_NONBLOCK O_NONBLOCK
#endif
#ifndef TFD_TIMER_ABSTIME
#define TFD_TIMER_ABSTIME 1
#endif
#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME 7
#endif
#ifndef CLOCK_REALTIME_ALARM
#define CLOCK_REALTIME_ALARM 8
#endif
#ifndef IN_MODIFY
#define IN_MODIFY 0x2
#define IN_MOVED_FROM 0x40
#define IN_MOVED_TO 0x80
#define IN_CREATE 0x100
#define IN_DELETE 0x200
#define IN_IGNORED 0x8000
#define IN_ISDIR 0x40000000
#endif
#ifndef IN_ONLYDIR
#define IN_ONLYDIR 0x01000000
#endif
#ifndef IN_MASK_CREATE
#define IN_MASK_CREATE 0x10000000
#endif
#ifndef IN_NONBLOCK
#define IN_NONBLOCK O_NONBLOCK
#endif
#ifndef XATTR_CREATE
#define XATTR_CREATE 1
#define XATTR_REPLACE 2
#endif
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 1
#define MFD_ALLOW_SEALING 2
#endif
#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x1
#define F_SEAL_SHRINK 0x2
#define F_SEAL_GROW 0x4
#define F_SEAL_WRITE 0x8
#endif
#define SP_SEAL_EXEC 0x20 /* added by the host's vm.memfd_noexec setting: masked out */
#ifndef POLLIN
#define POLLIN 0x001
#define POLLHUP 0x010
#endif
#ifndef SIG_BLOCK
#define SIG_BLOCK 0
#endif
#ifndef SI_USER
#define SI_USER 0
#endif
#ifndef CLD_EXITED
#define CLD_EXITED 1
#endif

/* epoll_event: packed on x86-64 (12 bytes), natural alignment elsewhere (16 bytes) */
#ifdef __x86_64__
struct sp_epev { unsigned events; unsigned long long data; } __attribute__((packed));
#else
struct sp_epev { unsigned events; unsigned pad; unsigned long long data; };
#endif
struct sp_pollfd { int fd; short events, revents; };
struct sp_its { struct timespec interval, value; };
struct sp_sfdinfo { /* struct signalfd_siginfo, 128 bytes */
  unsigned signo; int err, code; unsigned pid, uid; int fd;
  unsigned tid, band, overrun, trapno; int status, sint;
  unsigned long long ptr, utime, stime, addr;
  unsigned char rest[48];
};
struct sp_fh { unsigned bytes; int type; unsigned char h[128]; };

static long ep_add(long ep, long fd, unsigned ev, unsigned long long data) {
  struct sp_epev e;
  memset(&e, 0, sizeof e);
  e.events = ev; e.data = data;
  return sc(SYS_epoll_ctl, ep, EPOLL_CTL_ADD, fd, &e);
}
static long ep_mod(long ep, long fd, unsigned ev, unsigned long long data) {
  struct sp_epev e;
  memset(&e, 0, sizeof e);
  e.events = ev; e.data = data;
  return sc(SYS_epoll_ctl, ep, EPOLL_CTL_MOD, fd, &e);
}
static long ep_wait(long ep, struct sp_epev *e, int max, int ms) { return sc(SYS_epoll_pwait, ep, e, max, ms, 0, 8); }
/* wait until fd is readable, at most ms milliseconds: 1 ready, 0 timeout */
static long wait_in(long fd, int ms) {
  struct sp_pollfd p = {(int)fd, POLLIN, 0};
  struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
  return sc(SYS_ppoll, &p, 1, &ts, 0, 8);
}
static void sleep_ms(int ms) { struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&ts, 0); }
static long mkpipe(int p[2]) { return sc(SYS_pipe2, p, 0); }
/* a signal left pending (when signalfd failed) must not kill the program when the driver
 * unblocks it: catch it with a handler that does nothing, unblock it here, let it arrive */
static void sp_nop(int s) { (void)s; }
static void sig_drain(unsigned long long m) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = sp_nop;
  for (int s = 1; s < 64; s++) if (m & (1ULL << (s - 1))) sigaction(s, &sa, 0);
  sc(SYS_rt_sigprocmask, 1 /* SIG_UNBLOCK */, &m, 0, 8);
  sc(SYS_getpid);
}

/* ---- epoll_create1 ---- */
static void epoll_create1_basic(void) {
  long ep = sc(SYS_epoll_create1, 0);
  T_ok("plain", ep);
  T_ret("plain_cloexec", sc(SYS_fcntl, ep, F_GETFD));
  long ep2 = sc(SYS_epoll_create1, EPOLL_CLOEXEC);
  T_ok("cloexec", ep2);
  T_ret("cloexec_flag", sc(SYS_fcntl, ep2, F_GETFD));
  T_ret("bad_flags", sc(SYS_epoll_create1, 1));
}

/* ---- epoll_ctl ---- */
static void epoll_ctl_ops(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  T_ret("add", ep_add(ep, p[0], EPOLLIN, 1));
  T_ret("add_again", ep_add(ep, p[0], EPOLLIN, 1));
  T_ret("mod", ep_mod(ep, p[0], EPOLLIN | EPOLLOUT, 2));
  T_ret("del", sc(SYS_epoll_ctl, ep, EPOLL_CTL_DEL, p[0], 0));
  T_ret("del_again", sc(SYS_epoll_ctl, ep, EPOLL_CTL_DEL, p[0], 0));
  T_ret("mod_missing", ep_mod(ep, p[0], EPOLLIN, 1));
  struct sp_epev e;
  memset(&e, 0, sizeof e);
  e.events = EPOLLIN;
  T_ret("bad_op", sc(SYS_epoll_ctl, ep, 9, p[0], &e));
  T_ret("bad_event_ptr", sc(SYS_epoll_ctl, ep, EPOLL_CTL_ADD, p[0], SP_BADPTR));
}
static void epoll_ctl_targets(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0), ep2 = sc(SYS_epoll_create1, 0);
  sp_mkfile("f", "x");
  long f = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  T_ret("regular_file", ep_add(ep, f, EPOLLIN, 0));
  T_ret("itself", ep_add(ep, ep, EPOLLIN, 0));
  T_ret("bad_fd", ep_add(ep, 200, EPOLLIN, 0));
  T_ret("not_epoll", ep_add(p[0], p[1], EPOLLIN, 0));
  T_ret("nest", ep_add(ep, ep2, EPOLLIN, 0));
  T_ret("loop", ep_add(ep2, ep, EPOLLIN, 0));
}
static void epoll_ctl_exclusive(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  T_ret("add_exclusive", ep_add(ep, p[0], EPOLLIN | EPOLLEXCLUSIVE, 0));
  T_ret("mod_exclusive", ep_mod(ep, p[0], EPOLLIN | EPOLLEXCLUSIVE, 0));
  T_ret("mod_on_exclusive", ep_mod(ep, p[0], EPOLLIN, 0));
  T_ret("exclusive_oneshot", ep_add(ep, p[1], EPOLLOUT | EPOLLEXCLUSIVE | EPOLLONESHOT, 0));
}

/* ---- epoll_pwait ---- */
static void epoll_pwait_level(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  ep_add(ep, p[0], EPOLLIN, 42);
  struct sp_epev e[4];
  T_ret("empty", ep_wait(ep, e, 4, 0));
  sc(SYS_write, p[1], "ab", 2);
  memset(e, 0, sizeof e);
  T_ret("ready", ep_wait(ep, e, 4, 0));
  T_val("events", e[0].events);
  T_bool("data", e[0].data == 42);
  T_ret("again", ep_wait(ep, e, 4, 0));
  ep_add(ep, p[1], EPOLLOUT, 7);
  T_ret("both", ep_wait(ep, e, 4, 0));
  T_ret("max_one", ep_wait(ep, e, 1, 0));
}
static void epoll_pwait_edge(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  ep_add(ep, p[0], EPOLLIN | EPOLLET, 5);
  struct sp_epev e[4];
  sc(SYS_write, p[1], "a", 1);
  memset(e, 0, sizeof e);
  T_ret("first", ep_wait(ep, e, 4, 0));
  T_val("events", e[0].events);
  T_ret("second", ep_wait(ep, e, 4, 0));
  sc(SYS_write, p[1], "b", 1);
  T_ret("after_write", ep_wait(ep, e, 4, 0));
}
static void epoll_pwait_oneshot(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  ep_add(ep, p[0], EPOLLIN | EPOLLONESHOT, 9);
  struct sp_epev e[4];
  sc(SYS_write, p[1], "a", 1);
  T_ret("first", ep_wait(ep, e, 4, 0));
  T_ret("disabled", ep_wait(ep, e, 4, 0));
  T_ret("add_again", ep_add(ep, p[0], EPOLLIN, 9));
  T_ret("rearm", ep_mod(ep, p[0], EPOLLIN | EPOLLONESHOT, 10));
  memset(e, 0, sizeof e);
  T_ret("after_rearm", ep_wait(ep, e, 4, 0));
  T_bool("new_data", e[0].data == 10);
}
static void epoll_pwait_hup(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  ep_add(ep, p[0], EPOLLIN, 1);
  sc(SYS_close, p[1]);
  struct sp_epev e[4];
  memset(e, 0, sizeof e);
  T_ret("ret", ep_wait(ep, e, 4, 0));
  T_val("events", e[0].events);
}
static void epoll_pwait_errors(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  struct sp_epev e[4];
  T_ret("max_zero", ep_wait(ep, e, 0, 0));
  T_ret("max_negative", ep_wait(ep, e, -1, 0));
  T_ret("bad_fd", ep_wait(200, e, 4, 0));
  T_ret("not_epoll", ep_wait(p[0], e, 4, 0));
  T_ret("timeout_10ms", ep_wait(ep, e, 4, 10));
  unsigned long long m = 0;
  T_ret("bad_sigsetsize", sc(SYS_epoll_pwait, ep, e, 4, 0, &m, 4));
  ep_add(ep, p[0], EPOLLIN, 1);
  sc(SYS_write, p[1], "a", 1);
  T_ret("bad_events_ptr", ep_wait(ep, SP_BADPTR, 4, 0));
}

/* ---- epoll_pwait2 ---- */
static void epoll_pwait2_basic(void) {
  int p[2];
  mkpipe(p);
  long ep = sc(SYS_epoll_create1, 0);
  ep_add(ep, p[0], EPOLLIN, 3);
  struct sp_epev e[4];
  struct timespec z = {0, 0}, t10 = {0, 10000000}, bad = {0, 1000000000};
  T_ret("zero", sc(SYS_epoll_pwait2, ep, e, 4, &z, 0, 8));
  T_ret("ten_ms", sc(SYS_epoll_pwait2, ep, e, 4, &t10, 0, 8));
  T_ret("bad_nsec", sc(SYS_epoll_pwait2, ep, e, 4, &bad, 0, 8));
  T_ret("max_zero", sc(SYS_epoll_pwait2, ep, e, 0, &z, 0, 8));
  sc(SYS_write, p[1], "a", 1);
  memset(e, 0, sizeof e);
  T_ret("ready_no_timeout", sc(SYS_epoll_pwait2, ep, e, 4, 0, 0, 8));
  T_bool("data", e[0].data == 3);
}

/* ---- eventfd2 ---- */
static void eventfd2_counter(void) {
  long fd = sc(SYS_eventfd2, 3, O_NONBLOCK);
  T_ok("create", fd);
  unsigned long long v = 4;
  T_ret("write", sc(SYS_write, fd, &v, 8));
  v = 0;
  T_ret("read", sc(SYS_read, fd, &v, 8));
  T_val("sum", (long long)v);
  T_ret("empty", sc(SYS_read, fd, &v, 8));
  v = 0xfffffffffffffffeULL;
  T_ret("fill", sc(SYS_write, fd, &v, 8));
  v = 1;
  T_ret("overflow", sc(SYS_write, fd, &v, 8));
}
static void eventfd2_semaphore(void) {
  long fd = sc(SYS_eventfd2, 2, EFD_SEMAPHORE | O_NONBLOCK);
  T_ok("create", fd);
  unsigned long long a = 0, b = 0, c = 0;
  T_ret("r1", sc(SYS_read, fd, &a, 8));
  T_ret("r2", sc(SYS_read, fd, &b, 8));
  T_ret("r3", sc(SYS_read, fd, &c, 8));
  T_val("v1", (long long)a);
  T_val("v2", (long long)b);
}
static void eventfd2_errors(void) {
  T_ret("bad_flags", sc(SYS_eventfd2, 0, 0x10));
  long fd = sc(SYS_eventfd2, 0, 0);
  unsigned long long v = 0xffffffffffffffffULL;
  T_ret("write_max", sc(SYS_write, fd, &v, 8));
  T_ret("read_short", sc(SYS_read, fd, &v, 4));
  T_ret("write_short", sc(SYS_write, fd, &v, 4));
  T_ret("cloexec", sc(SYS_fcntl, sc(SYS_eventfd2, 0, O_CLOEXEC), F_GETFD));
}

/* ---- signalfd4 ---- */
static void signalfd4_usr1(void) {
  unsigned long long m = 1ULL << (SIGUSR1 - 1);
  sc(SYS_rt_sigprocmask, SIG_BLOCK, &m, 0, 8);
  long fd = sc(SYS_signalfd4, -1, &m, 8, SFD_NONBLOCK);
  T_ok("create", fd);
  struct sp_sfdinfo si;
  T_ret("empty", sc(SYS_read, fd, &si, sizeof si));
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  memset(&si, 0, sizeof si);
  T_ret("read", sc(SYS_read, fd, &si, sizeof si));
  T_val("signo", si.signo);
  T_val("code", si.code);
  T_bool("pid", si.pid == (unsigned)sc(SYS_getpid));
  T_bool("uid", si.uid == (unsigned)sc(SYS_getuid));
  T_ret("consumed", sc(SYS_read, fd, &si, sizeof si));
  T_ret("short_buffer", sc(SYS_read, fd, &si, 64));
  sig_drain(m);
}
static void signalfd4_update(void) {
  unsigned long long m1 = 1ULL << (SIGUSR1 - 1), m2 = 1ULL << (SIGUSR2 - 1), both = m1 | m2;
  sc(SYS_rt_sigprocmask, SIG_BLOCK, &both, 0, 8);
  long fd = sc(SYS_signalfd4, -1, &m1, 8, SFD_NONBLOCK);
  T_ok("create", fd);
  T_bool("same_fd", sc(SYS_signalfd4, fd, &m2, 8, 0) == fd);
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  struct sp_sfdinfo si;
  T_ret("old_signal", sc(SYS_read, fd, &si, sizeof si));
  sc(SYS_kill, sc(SYS_getpid), SIGUSR2);
  memset(&si, 0, sizeof si);
  T_ret("new_signal", sc(SYS_read, fd, &si, sizeof si));
  T_val("signo", si.signo);
  /* take the pending SIGUSR1 so the driver can unblock it */
  long fd1 = sc(SYS_signalfd4, -1, &m1, 8, SFD_NONBLOCK);
  memset(&si, 0, sizeof si);
  T_ret("take_pending", sc(SYS_read, fd1, &si, sizeof si));
  T_val("pending_signo", si.signo);
  sig_drain(both);
}
static void signalfd4_errors(void) {
  unsigned long long m = 1ULL << (SIGUSR1 - 1);
  int p[2];
  mkpipe(p);
  T_ret("bad_flags", sc(SYS_signalfd4, -1, &m, 8, 1));
  T_ret("bad_size", sc(SYS_signalfd4, -1, &m, 4, 0));
  T_ret("not_signalfd", sc(SYS_signalfd4, p[0], &m, 8, 0));
  T_ret("bad_fd", sc(SYS_signalfd4, 200, &m, 8, 0));
  T_ret("bad_mask_ptr", sc(SYS_signalfd4, -1, SP_BADPTR, 8, 0));
}
static void signalfd4_sigchld(void) {
  unsigned long long m = 1ULL << (SIGCHLD - 1);
  sc(SYS_rt_sigprocmask, SIG_BLOCK, &m, 0, 8);
  long fd = sc(SYS_signalfd4, -1, &m, 8, SFD_NONBLOCK);
  T_ok("create", fd);
  long pid = sp_child("exit", "7");
  T_ret("ready", wait_in(fd, 2000));
  struct sp_sfdinfo si;
  memset(&si, 0, sizeof si);
  T_ret("read", sc(SYS_read, fd, &si, sizeof si));
  T_val("signo", si.signo);
  T_val("code", si.code);
  T_val("status", si.status);
  T_bool("pid", si.pid == (unsigned long)pid);
  sp_reap(pid, 0);
}

/* ---- timerfd ---- */
static void timerfd_create_basic(void) {
  T_ok("monotonic", sc(SYS_timerfd_create, CLOCK_MONOTONIC, 0));
  T_ok("realtime", sc(SYS_timerfd_create, CLOCK_REALTIME, O_NONBLOCK | O_CLOEXEC));
  T_ok("boottime", sc(SYS_timerfd_create, CLOCK_BOOTTIME, 0));
  T_ret("bad_clock", sc(SYS_timerfd_create, 99, 0));
  T_ret("cputime_clock", sc(SYS_timerfd_create, CLOCK_PROCESS_CPUTIME_ID, 0));
  T_ret("bad_flags", sc(SYS_timerfd_create, CLOCK_MONOTONIC, 1));
  T_ret("alarm_unprivileged", sc(SYS_timerfd_create, CLOCK_REALTIME_ALARM, 0));
}
static void timerfd_settime_relative(void) {
  long fd = sc(SYS_timerfd_create, CLOCK_MONOTONIC, O_NONBLOCK);
  unsigned long long n = 0;
  struct sp_its it;
  memset(&it, 0, sizeof it);
  it.value.tv_nsec = 5000000;
  T_ret("set", sc(SYS_timerfd_settime, fd, 0, &it, 0));
  T_ret("read_early", sc(SYS_read, fd, &n, 8));
  T_ret("ready", wait_in(fd, 1000));
  T_ret("read", sc(SYS_read, fd, &n, 8));
  T_bool("expired", n >= 1);
  T_ret("read_again", sc(SYS_read, fd, &n, 4));
}
static void timerfd_settime_interval(void) {
  long fd = sc(SYS_timerfd_create, CLOCK_MONOTONIC, O_NONBLOCK);
  struct sp_its it;
  memset(&it, 0, sizeof it);
  it.value.tv_nsec = 2000000;
  it.interval.tv_nsec = 2000000;
  T_ret("set", sc(SYS_timerfd_settime, fd, 0, &it, 0));
  sleep_ms(40);
  unsigned long long n = 0;
  T_ret("read", sc(SYS_read, fd, &n, 8));
  T_bool("several", n >= 5);
}
static void timerfd_settime_abstime(void) {
  long fd = sc(SYS_timerfd_create, CLOCK_MONOTONIC, O_NONBLOCK);
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  struct sp_its it;
  memset(&it, 0, sizeof it);
  it.value.tv_sec = now.tv_sec > 1 ? now.tv_sec - 1 : 0;
  it.value.tv_nsec = 1;
  T_ret("set_past", sc(SYS_timerfd_settime, fd, TFD_TIMER_ABSTIME, &it, 0));
  T_ret("ready", wait_in(fd, 200));
  unsigned long long n = 0;
  T_ret("read", sc(SYS_read, fd, &n, 8));
  T_val("count", (long long)n);
}
static void timerfd_settime_errors(void) {
  long fd = sc(SYS_timerfd_create, CLOCK_MONOTONIC, 0);
  int p[2];
  mkpipe(p);
  struct sp_its it;
  memset(&it, 0, sizeof it);
  it.value.tv_sec = 1;
  T_ret("bad_flags", sc(SYS_timerfd_settime, fd, 0x10, &it, 0));
  T_ret("not_timerfd", sc(SYS_timerfd_settime, p[0], 0, &it, 0));
  T_ret("bad_fd", sc(SYS_timerfd_settime, 200, 0, &it, 0));
  it.value.tv_nsec = 1000000000;
  T_ret("bad_nsec", sc(SYS_timerfd_settime, fd, 0, &it, 0));
  it.value.tv_nsec = -1;
  T_ret("negative_nsec", sc(SYS_timerfd_settime, fd, 0, &it, 0));
  T_ret("bad_ptr", sc(SYS_timerfd_settime, fd, 0, SP_BADPTR, 0));
}
static void timerfd_gettime_basic(void) {
  long fd = sc(SYS_timerfd_create, CLOCK_MONOTONIC, O_NONBLOCK);
  struct sp_its g;
  memset(&g, 0xff, sizeof g);
  T_ret("disarmed", sc(SYS_timerfd_gettime, fd, &g));
  T_bool("zeros", !g.value.tv_sec && !g.value.tv_nsec && !g.interval.tv_sec && !g.interval.tv_nsec);
  unsigned long long n = 0;
  T_ret("read_disarmed", sc(SYS_read, fd, &n, 8));
  struct sp_its it, old;
  memset(&it, 0, sizeof it);
  it.value.tv_sec = 10;
  it.interval.tv_sec = 3;
  sc(SYS_timerfd_settime, fd, 0, &it, 0);
  memset(&g, 0, sizeof g);
  T_ret("armed", sc(SYS_timerfd_gettime, fd, &g));
  T_bool("interval", g.interval.tv_sec == 3 && g.interval.tv_nsec == 0);
  T_bool("remaining", g.value.tv_sec == 9 || (g.value.tv_sec == 10 && g.value.tv_nsec == 0));
  memset(&it, 0, sizeof it);
  memset(&old, 0, sizeof old);
  T_ret("disarm", sc(SYS_timerfd_settime, fd, 0, &it, &old));
  T_bool("old_value", old.interval.tv_sec == 3 && (old.value.tv_sec == 9 || old.value.tv_sec == 10));
  memset(&g, 0xff, sizeof g);
  sc(SYS_timerfd_gettime, fd, &g);
  T_bool("zeros_after", !g.value.tv_sec && !g.value.tv_nsec && !g.interval.tv_sec && !g.interval.tv_nsec);
  int p[2];
  mkpipe(p);
  T_ret("not_timerfd", sc(SYS_timerfd_gettime, p[0], &g));
  T_ret("bad_fd", sc(SYS_timerfd_gettime, 200, &g));
}

/* ---- inotify ---- */
struct sp_inev { int wd; unsigned mask, cookie, len; char name[64]; };
/* read every queued event (non-blocking fd): count, or -errno */
static int in_read(long fd, struct sp_inev *ev, int max) {
  static unsigned char buf[4096] __attribute__((aligned(8)));
  long n = sc(SYS_read, fd, buf, sizeof buf);
  if (n < 0) return (int)n;
  int k = 0;
  for (long off = 0; off + 16 <= n && k < max; k++) {
    unsigned hdr[4];
    memcpy(hdr, buf + off, 16);
    ev[k].wd = (int)hdr[0]; ev[k].mask = hdr[1]; ev[k].cookie = hdr[2]; ev[k].len = hdr[3];
    memset(ev[k].name, 0, sizeof ev[k].name);
    if (hdr[3]) memcpy(ev[k].name, buf + off + 16, hdr[3] < 63 ? hdr[3] : 63);
    off += 16 + hdr[3];
  }
  return k;
}
static void inotify_init1_basic(void) {
  long fd = sc(SYS_inotify_init1, 0);
  T_ok("plain", fd);
  long nb = sc(SYS_inotify_init1, IN_NONBLOCK | O_CLOEXEC);
  T_ok("nonblock", nb);
  T_ret("cloexec", sc(SYS_fcntl, nb, F_GETFD));
  unsigned char b[64];
  T_ret("read_empty", sc(SYS_read, nb, b, sizeof b));
  T_ret("bad_flags", sc(SYS_inotify_init1, 1));
}
static void inotify_add_watch_create(void) {
  long fd = sc(SYS_inotify_init1, IN_NONBLOCK);
  long wd = sc(SYS_inotify_add_watch, fd, ".", IN_CREATE | IN_DELETE);
  T_ok("add", wd);
  T_bool("same_wd_again", sc(SYS_inotify_add_watch, fd, ".", IN_CREATE | IN_DELETE) == wd);
  sp_mkfile("newfile", "x");
  struct sp_inev ev[8];
  T_ret("events", in_read(fd, ev, 8));
  T_bool("wd", ev[0].wd == wd);
  T_val("mask", ev[0].mask);
  T_str("name", ev[0].name);
  T_bool("len_ok", ev[0].len >= 8 && ev[0].len % 4 == 0);
  sc(SYS_mkdirat, AT_FDCWD, "sub", 0755);
  T_ret("dir_events", in_read(fd, ev, 8));
  T_val("dir_mask", ev[0].mask);
  sc(SYS_unlinkat, AT_FDCWD, "newfile", 0);
  T_ret("del_events", in_read(fd, ev, 8));
  T_val("del_mask", ev[0].mask);
  T_str("del_name", ev[0].name);
}
static void inotify_add_watch_modify(void) {
  sp_mkfile("f", "");
  long fd = sc(SYS_inotify_init1, IN_NONBLOCK);
  long wd = sc(SYS_inotify_add_watch, fd, "f", IN_MODIFY);
  T_ok("add", wd);
  long w = sc(SYS_openat, AT_FDCWD, "f", O_WRONLY);
  sc(SYS_write, w, "abc", 3);
  struct sp_inev ev[8];
  T_ret("events", in_read(fd, ev, 8));
  T_bool("wd", ev[0].wd == wd);
  T_val("mask", ev[0].mask);
  T_val("len", ev[0].len);
}
static void inotify_add_watch_move(void) {
  sp_mkfile("a", "x");
  long fd = sc(SYS_inotify_init1, IN_NONBLOCK);
  T_ok("add", sc(SYS_inotify_add_watch, fd, ".", IN_MOVED_FROM | IN_MOVED_TO));
  T_ret("rename", sc(SYS_renameat, AT_FDCWD, "a", AT_FDCWD, "b"));
  struct sp_inev ev[8];
  T_ret("events", in_read(fd, ev, 8));
  T_val("mask0", ev[0].mask);
  T_str("name0", ev[0].name);
  T_val("mask1", ev[1].mask);
  T_str("name1", ev[1].name);
  T_bool("cookie_shared", ev[0].cookie == ev[1].cookie && ev[0].cookie != 0);
}
static void inotify_add_watch_errors(void) {
  long fd = sc(SYS_inotify_init1, 0);
  int p[2];
  mkpipe(p);
  sp_mkfile("f", "x");
  T_ret("missing", sc(SYS_inotify_add_watch, fd, "nope", IN_CREATE));
  T_ret("zero_mask", sc(SYS_inotify_add_watch, fd, ".", 0));
  T_ret("bad_fd", sc(SYS_inotify_add_watch, 200, ".", IN_CREATE));
  T_ret("not_inotify", sc(SYS_inotify_add_watch, p[0], ".", IN_CREATE));
  T_ret("onlydir_file", sc(SYS_inotify_add_watch, fd, "f", IN_MODIFY | IN_ONLYDIR));
  T_ok("first", sc(SYS_inotify_add_watch, fd, "f", IN_MODIFY));
  T_ret("mask_create_existing", sc(SYS_inotify_add_watch, fd, "f", IN_MODIFY | IN_MASK_CREATE));
}
static void inotify_rm_watch_basic(void) {
  long fd = sc(SYS_inotify_init1, IN_NONBLOCK);
  long wd = sc(SYS_inotify_add_watch, fd, ".", IN_CREATE);
  T_ret("rm", sc(SYS_inotify_rm_watch, fd, wd));
  struct sp_inev ev[8];
  memset(ev, 0, sizeof ev);
  T_ret("events", in_read(fd, ev, 8));
  T_bool("wd", ev[0].wd == wd);
  T_val("mask", ev[0].mask);
  sp_mkfile("after", "x");
  T_ret("no_more", in_read(fd, ev, 8));
  T_ret("rm_again", sc(SYS_inotify_rm_watch, fd, wd));
  T_ret("bad_wd", sc(SYS_inotify_rm_watch, fd, 9999));
  T_ret("bad_fd", sc(SYS_inotify_rm_watch, 200, wd));
}

/* ---- extended attributes ---- */
static void setxattr_basic(void) {
  sp_mkfile("f", "x");
  long r = sc(SYS_setxattr, "f", "user.a", "hello", 5, 0);
  T_ret("set", r);
  if (r == -EOPNOTSUPP) T_note("setxattr: the case directory has no user xattrs");
  T_ret("create_existing", sc(SYS_setxattr, "f", "user.a", "x", 1, XATTR_CREATE));
  T_ret("replace_missing", sc(SYS_setxattr, "f", "user.b", "x", 1, XATTR_REPLACE));
  T_ret("replace", sc(SYS_setxattr, "f", "user.a", "hi", 2, XATTR_REPLACE));
  T_ret("create_new", sc(SYS_setxattr, "f", "user.b", "", 0, XATTR_CREATE));
  T_ret("bad_flags", sc(SYS_setxattr, "f", "user.c", "x", 1, 4));
}
static void setxattr_names(void) {
  sp_mkfile("f", "x");
  char longname[300];
  memcpy(longname, "user.", 5);
  memset(longname + 5, 'n', 260);
  longname[265] = 0;
  T_ret("no_prefix", sc(SYS_setxattr, "f", "plain", "x", 1, 0));
  T_ret("unknown_ns", sc(SYS_setxattr, "f", "foo.a", "x", 1, 0));
  T_ret("empty_user", sc(SYS_setxattr, "f", "user.", "x", 1, 0));
  T_ret("trusted", sc(SYS_setxattr, "f", "trusted.a", "x", 1, 0));
  T_ret("name_too_long", sc(SYS_setxattr, "f", longname, "x", 1, 0));
  T_ret("missing_file", sc(SYS_setxattr, "nope", "user.a", "x", 1, 0));
  static char big[65537];
  T_ret("value_too_big", sc(SYS_setxattr, "f", "user.a", big, sizeof big, 0));
}
static void getxattr_basic(void) {
  sp_mkfile("f", "x");
  sc(SYS_setxattr, "f", "user.a", "hello", 5, 0);
  char b[64];
  memset(b, 0, sizeof b);
  T_ret("size_query", sc(SYS_getxattr, "f", "user.a", 0, 0));
  T_ret("get", sc(SYS_getxattr, "f", "user.a", b, sizeof b));
  T_str("value", b);
  T_ret("too_small", sc(SYS_getxattr, "f", "user.a", b, 2));
  T_ret("missing", sc(SYS_getxattr, "f", "user.zz", b, sizeof b));
  T_ret("trusted", sc(SYS_getxattr, "f", "trusted.a", b, sizeof b));
  T_ret("no_prefix", sc(SYS_getxattr, "f", "plain", b, sizeof b));
  T_ret("missing_file", sc(SYS_getxattr, "nope", "user.a", b, sizeof b));
}
static void listxattr_basic(void) {
  sp_mkfile("f", "x");
  char b[256];
  T_ret("empty", sc(SYS_listxattr, "f", b, sizeof b));
  sc(SYS_setxattr, "f", "user.a", "1", 1, 0);
  sc(SYS_setxattr, "f", "user.bb", "2", 1, 0);
  T_ret("size_query", sc(SYS_listxattr, "f", 0, 0));
  memset(b, 0, sizeof b);
  long n = sc(SYS_listxattr, "f", b, sizeof b);
  T_ret("list", n);
  int a = 0, bb = 0;
  for (long i = 0; i < n; i += (long)strlen(b + i) + 1) { if (!strcmp(b + i, "user.a")) a = 1; if (!strcmp(b + i, "user.bb")) bb = 1; }
  T_bool("both_names", a && bb);
  T_ret("too_small", sc(SYS_listxattr, "f", b, 4));
  T_ret("missing_file", sc(SYS_listxattr, "nope", b, sizeof b));
}
static void removexattr_basic(void) {
  sp_mkfile("f", "x");
  sc(SYS_setxattr, "f", "user.a", "1", 1, 0);
  char b[16];
  T_ret("remove", sc(SYS_removexattr, "f", "user.a"));
  T_ret("get_after", sc(SYS_getxattr, "f", "user.a", b, sizeof b));
  T_ret("remove_again", sc(SYS_removexattr, "f", "user.a"));
  T_ret("no_prefix", sc(SYS_removexattr, "f", "plain"));
}
static void lxattr_setup(void) {
  sp_mkfile("f", "x");
  sc(SYS_setxattr, "f", "user.a", "hello", 5, 0);
  sc(SYS_symlinkat, "f", AT_FDCWD, "l");
}
static void lsetxattr_basic(void) {
  lxattr_setup();
  T_ret("on_link", sc(SYS_lsetxattr, "l", "user.x", "x", 1, 0));
  T_ret("on_file", sc(SYS_lsetxattr, "f", "user.x", "x", 1, 0));
  T_ret("follow_set", sc(SYS_setxattr, "l", "user.y", "y", 1, 0));
}
static void lgetxattr_basic(void) {
  lxattr_setup();
  char b[16];
  T_ret("on_link", sc(SYS_lgetxattr, "l", "user.a", b, sizeof b));
  T_ret("follow_get", sc(SYS_getxattr, "l", "user.a", b, sizeof b));
  T_ret("on_file", sc(SYS_lgetxattr, "f", "user.a", b, sizeof b));
}
static void llistxattr_basic(void) {
  lxattr_setup();
  char b[64];
  T_ret("on_link", sc(SYS_llistxattr, "l", b, sizeof b));
  T_ret("follow_list", sc(SYS_listxattr, "l", b, sizeof b));
}
static void lremovexattr_basic(void) {
  lxattr_setup();
  T_ret("on_link", sc(SYS_lremovexattr, "l", "user.a"));
  T_ret("on_file", sc(SYS_lremovexattr, "f", "user.a"));
}
static void fsetxattr_basic(void) {
  sp_mkfile("f", "x");
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  T_ret("set", sc(SYS_fsetxattr, fd, "user.a", "abc", 3, 0));
  T_ret("create_existing", sc(SYS_fsetxattr, fd, "user.a", "abc", 3, XATTR_CREATE));
  T_ret("bad_fd", sc(SYS_fsetxattr, 200, "user.a", "abc", 3, 0));
  char b[16];
  T_ret("seen_by_path", sc(SYS_getxattr, "f", "user.a", b, sizeof b));
}
static void fgetxattr_basic(void) {
  sp_mkfile("f", "x");
  sc(SYS_setxattr, "f", "user.a", "abc", 3, 0);
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  char b[16];
  memset(b, 0, sizeof b);
  T_ret("get", sc(SYS_fgetxattr, fd, "user.a", b, sizeof b));
  T_str("value", b);
  T_ret("missing", sc(SYS_fgetxattr, fd, "user.b", b, sizeof b));
  T_ret("bad_fd", sc(SYS_fgetxattr, 200, "user.a", b, sizeof b));
}
static void flistxattr_basic(void) {
  sp_mkfile("f", "x");
  sc(SYS_setxattr, "f", "user.a", "abc", 3, 0);
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  char b[64];
  T_ret("list", sc(SYS_flistxattr, fd, b, sizeof b));
  T_ret("bad_fd", sc(SYS_flistxattr, 200, b, sizeof b));
}
static void fremovexattr_basic(void) {
  sp_mkfile("f", "x");
  sc(SYS_setxattr, "f", "user.a", "abc", 3, 0);
  long fd = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  T_ret("remove", sc(SYS_fremovexattr, fd, "user.a"));
  T_ret("again", sc(SYS_fremovexattr, fd, "user.a"));
  T_ret("bad_fd", sc(SYS_fremovexattr, 200, "user.a"));
}

/* ---- memfd_create ---- */
static void memfd_create_basic(void) {
  long fd = sc(SYS_memfd_create, "spmem", 0);
  T_ok("create", fd);
  T_ret("write", sc(SYS_write, fd, "hello", 5));
  char b[8];
  memset(b, 0, sizeof b);
  T_ret("pread", sc(SYS_pread64, fd, b, 5, 0));
  T_str("data", b);
  char path[32], link[128];
  snprintf(path, sizeof path, "/proc/self/fd/%ld", fd);
  long n = sc(SYS_readlinkat, AT_FDCWD, path, link, sizeof link - 1);
  link[n > 0 ? n : 0] = 0;
  T_str("link", link);
  T_ret("cloexec", sc(SYS_fcntl, sc(SYS_memfd_create, "c", MFD_CLOEXEC), F_GETFD));
  T_ret("no_sealing_seals", sc(SYS_fcntl, fd, F_GET_SEALS));
  T_ret("no_sealing_add", sc(SYS_fcntl, fd, F_ADD_SEALS, F_SEAL_WRITE));
}
static void memfd_create_seals(void) {
  long fd = sc(SYS_memfd_create, "seal", MFD_ALLOW_SEALING);
  T_ok("create", fd);
  long s = sc(SYS_fcntl, fd, F_GET_SEALS);
  T_ret("initial", s < 0 ? s : s & ~SP_SEAL_EXEC);
  sc(SYS_write, fd, "abc", 3);
  T_ret("add_write", sc(SYS_fcntl, fd, F_ADD_SEALS, F_SEAL_WRITE));
  s = sc(SYS_fcntl, fd, F_GET_SEALS);
  T_ret("after_add", s < 0 ? s : s & ~SP_SEAL_EXEC);
  T_ret("write_sealed", sc(SYS_write, fd, "x", 1));
  T_ret("grow_ok", sc(SYS_ftruncate, fd, 100));
  T_ret("add_shrink_seal", sc(SYS_fcntl, fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_SEAL));
  T_ret("shrink_sealed", sc(SYS_ftruncate, fd, 10));
  T_ret("add_after_seal", sc(SYS_fcntl, fd, F_ADD_SEALS, F_SEAL_GROW));
}
static void memfd_create_errors(void) {
  char name[260];
  memset(name, 'a', sizeof name);
  name[249] = 0;
  T_ok("name_249", sc(SYS_memfd_create, name, 0));
  name[249] = 'a'; name[250] = 0;
  T_ret("name_250", sc(SYS_memfd_create, name, 0));
  T_ret("bad_flags", sc(SYS_memfd_create, "x", 0x1000));
  T_ret("bad_name_ptr", sc(SYS_memfd_create, SP_BADPTR, 0));
}

/* ---- rseq ---- */
#define SP_RSEQ_SIG 0x53053053
struct sp_rseq { unsigned cpu_id_start, cpu_id; unsigned long long cs; unsigned flags, pad[3]; } __attribute__((aligned(32)));
static struct sp_rseq rseq_area, rseq_other;
static void rseq_errors(void) {
  /* glibc registered its own area in the native process; these fail the same way either way */
  T_ret("bad_flags", sc(SYS_rseq, &rseq_area, 32, 0x80, SP_RSEQ_SIG));
  T_ret("bad_len", sc(SYS_rseq, &rseq_area, 7, 0, SP_RSEQ_SIG));
  T_ret("unregister_unknown", sc(SYS_rseq, &rseq_area, 32, 1, SP_RSEQ_SIG));
}
static int child_rseq(const char *out) {
  char buf[512];
  int len = 0;
#define RS(k, v) len += snprintf(buf + len, sizeof buf - len, "%s%s=%s", len ? " " : "", k, (v) < 0 ? errname((int)-(v)) : "0")
  struct sp_rseq *rs = &rseq_area;
  RS("bad_len", sc(SYS_rseq, rs, 16, 0, SP_RSEQ_SIG));
  RS("misaligned", sc(SYS_rseq, (char *)rs + 4, 32, 0, SP_RSEQ_SIG));
  RS("bad_ptr", sc(SYS_rseq, SP_BADPTR, 32, 0, SP_RSEQ_SIG));
  RS("unregister_none", sc(SYS_rseq, rs, 32, 1, SP_RSEQ_SIG));
  rs->cpu_id = 0xffffffffu;
  RS("register", sc(SYS_rseq, rs, 32, 0, SP_RSEQ_SIG));
  sc(SYS_getpid);
  len += snprintf(buf + len, sizeof buf - len, " cpu_id_set=%s", rs->cpu_id != 0xffffffffu ? "yes" : "no");
  RS("again", sc(SYS_rseq, rs, 32, 0, SP_RSEQ_SIG));
  RS("wrong_sig", sc(SYS_rseq, rs, 32, 0, SP_RSEQ_SIG + 1));
  RS("other_len", sc(SYS_rseq, rs, 64, 0, SP_RSEQ_SIG));
  RS("other_area", sc(SYS_rseq, &rseq_other, 32, 0, SP_RSEQ_SIG));
  RS("unregister_wrong_sig", sc(SYS_rseq, rs, 32, 1, SP_RSEQ_SIG + 1));
  RS("unregister", sc(SYS_rseq, rs, 32, 1, SP_RSEQ_SIG));
  RS("unregister_again", sc(SYS_rseq, rs, 32, 1, SP_RSEQ_SIG));
#undef RS
  long fd = sc(SYS_openat, AT_FDCWD, out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return 1;
  sc(SYS_write, fd, buf, len);
  sc(SYS_close, fd);
  return 0;
}
static void rseq_register(void) {
  /* a child without glibc's own registration (the tunable means nothing to UC.OS) */
  char cwd[512], out[600];
  if (!getcwd(cwd, sizeof cwd)) cwd[0] = 0;
  snprintf(out, sizeof out, "%s/rseq.out", cwd);
  char *argv[] = {(char *)sp_self(), "--child", "lx_rseq", out, 0};
  char *envp[] = {"GLIBC_TUNABLES=glibc.pthread.rseq=0", 0};
  pid_t pid;
  int e = posix_spawn(&pid, sp_self(), 0, 0, argv, envp);
  if (e) { T_ret("spawn", -e); return; }
  int st = -1;
  sp_reap(pid, &st);
  char buf[512];
  long fd = sc(SYS_openat, AT_FDCWD, out, O_RDONLY);
  long n = fd < 0 ? 0 : sc(SYS_read, fd, buf, sizeof buf - 1);
  buf[n > 0 ? n : 0] = 0;
  for (char *p = buf, *sp; p && *p; p = sp ? sp + 1 : 0) {
    sp = strchr(p, ' ');
    if (sp) *sp = 0;
    char *eq = strchr(p, '=');
    if (!eq) continue;
    *eq = 0;
    T_str(p, eq + 1);
  }
  T_val("child_status", st);
}

/* ---- pidfd_open, pidfd_send_signal, pidfd_getfd ---- */
static void pidfd_open_child(void) {
  long pid = sp_child("sleep", "300");
  long pfd = sc(SYS_pidfd_open, pid, 0);
  T_ok("open", pfd);
  T_ret("cloexec", sc(SYS_fcntl, pfd, F_GETFD));
  T_ret("running", wait_in(pfd, 0));
  sc(SYS_kill, pid, SIGKILL);
  T_ret("exited", wait_in(pfd, 2000));
  sp_reap(pid, 0);
  T_ok("nonblock", sc(SYS_pidfd_open, sc(SYS_getpid), O_NONBLOCK));
}
static void pidfd_open_errors(void) {
  T_ret("missing", sc(SYS_pidfd_open, 999999, 0));
  T_ret("bad_flags", sc(SYS_pidfd_open, sc(SYS_getpid), 1));
  T_ret("zero", sc(SYS_pidfd_open, 0, 0));
  T_ret("negative", sc(SYS_pidfd_open, -1, 0));
}
static void pidfd_send_signal_term(void) {
  long pid = sp_child("pause", 0);
  long pfd = sc(SYS_pidfd_open, pid, 0);
  T_ok("open", pfd);
  T_ret("probe", sc(SYS_pidfd_send_signal, pfd, 0, 0, 0));
  T_ret("bad_flags", sc(SYS_pidfd_send_signal, pfd, SIGTERM, 0, 0x10));
  T_ret("bad_signal", sc(SYS_pidfd_send_signal, pfd, 99, 0, 0));
  long t = sc(SYS_pidfd_send_signal, pfd, SIGTERM, 0, 0);
  T_ret("term", t);
  if (t < 0) sc(SYS_kill, pid, SIGKILL);
  int st = 0;
  T_bool("reaped", sp_reap(pid, &st) == pid);
  T_val("termsig", WIFSIGNALED(st) ? WTERMSIG(st) : -1);
  T_ret("after_reap", sc(SYS_pidfd_send_signal, pfd, SIGTERM, 0, 0));
}
static void pidfd_send_signal_errors(void) {
  sp_mkfile("f", "x");
  long f = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  T_ret("not_pidfd", sc(SYS_pidfd_send_signal, f, 0, 0, 0));
  T_ret("bad_fd", sc(SYS_pidfd_send_signal, 200, 0, 0, 0));
}
static void pidfd_getfd_self(void) {
  sp_mkfile("f", "abcdef");
  long f = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  long pfd = sc(SYS_pidfd_open, sc(SYS_getpid), 0);
  long g = sc(SYS_pidfd_getfd, pfd, f, 0);
  T_ok("getfd", g);
  T_bool("new_fd", g != f);
  T_ret("cloexec", sc(SYS_fcntl, g, F_GETFD));
  sc(SYS_lseek, f, 3, SEEK_SET);
  T_ret("shared_offset", sc(SYS_lseek, g, 0, SEEK_CUR));
  char c = 0;
  sc(SYS_read, g, &c, 1);
  T_val("read_char", c);
  T_ret("offset_back", sc(SYS_lseek, f, 0, SEEK_CUR));
}
static void pidfd_getfd_errors(void) {
  sp_mkfile("f", "x");
  long f = sc(SYS_openat, AT_FDCWD, "f", O_RDONLY);
  long pfd = sc(SYS_pidfd_open, sc(SYS_getpid), 0);
  T_ret("bad_flags", sc(SYS_pidfd_getfd, pfd, f, 1));
  T_ret("bad_target", sc(SYS_pidfd_getfd, pfd, 200, 0));
  T_ret("not_pidfd", sc(SYS_pidfd_getfd, f, f, 0));
  T_ret("bad_fd", sc(SYS_pidfd_getfd, 200, f, 0));
}

/* ---- name_to_handle_at, open_by_handle_at ---- */
static void name_to_handle_at_basic(void) {
  sp_mkfile("f", "x");
  struct sp_fh fh;
  int mnt = 0;
  memset(&fh, 0, sizeof fh);
  T_ret("size_query", sc(SYS_name_to_handle_at, AT_FDCWD, "f", &fh, &mnt, 0));
  T_bool("size_filled", fh.bytes > 0 && fh.bytes <= 128);
  fh.bytes = 128;
  T_ret("get", sc(SYS_name_to_handle_at, AT_FDCWD, "f", &fh, &mnt, 0));
  T_ret("missing", sc(SYS_name_to_handle_at, AT_FDCWD, "nope", &fh, &mnt, 0));
  fh.bytes = 128;
  T_ret("bad_flags", sc(SYS_name_to_handle_at, AT_FDCWD, "f", &fh, &mnt, 0x7));
  fh.bytes = 200000;
  T_ret("huge_size", sc(SYS_name_to_handle_at, AT_FDCWD, "f", &fh, &mnt, 0));
}
static void open_by_handle_at_unprivileged(void) {
  sp_mkfile("f", "x");
  struct sp_fh fh;
  int mnt = 0;
  memset(&fh, 0, sizeof fh);
  fh.bytes = 128;
  T_ret("handle", sc(SYS_name_to_handle_at, AT_FDCWD, "f", &fh, &mnt, 0));
  T_ret("open", sc(SYS_open_by_handle_at, AT_FDCWD, &fh, O_RDONLY));
}

/* ---- io_uring_setup (errors only: whether it works depends on kernel.io_uring_disabled) ---- */
static void io_uring_setup_errors(void) {
  unsigned p[30];
  memset(p, 0, sizeof p);
  T_ret("zero_entries", sc(SYS_io_uring_setup, 0, p));
  memset(p, 0, sizeof p);
  p[2] = 0x80000000u; /* flags */
  T_ret("bad_flags", sc(SYS_io_uring_setup, 4, p));
  memset(p, 0, sizeof p);
  p[7] = 1; /* resv[0] */
  T_ret("resv_set", sc(SYS_io_uring_setup, 4, p));
  T_ret("bad_params_ptr", sc(SYS_io_uring_setup, 4, SP_BADPTR));
}

const struct tcase cases_linuxonly[] = {
  {"epoll_create1", "basic", epoll_create1_basic},
  {"epoll_ctl", "ops", epoll_ctl_ops},
  {"epoll_ctl", "targets", epoll_ctl_targets},
  {"epoll_ctl", "exclusive", epoll_ctl_exclusive},
  {"epoll_pwait", "level", epoll_pwait_level},
  {"epoll_pwait", "edge", epoll_pwait_edge},
  {"epoll_pwait", "oneshot", epoll_pwait_oneshot},
  {"epoll_pwait", "hup", epoll_pwait_hup},
  {"epoll_pwait", "errors", epoll_pwait_errors},
  {"epoll_pwait2", "basic", epoll_pwait2_basic},
  {"eventfd2", "counter", eventfd2_counter},
  {"eventfd2", "semaphore", eventfd2_semaphore},
  {"eventfd2", "errors", eventfd2_errors},
  {"signalfd4", "usr1", signalfd4_usr1},
  {"signalfd4", "update", signalfd4_update},
  {"signalfd4", "errors", signalfd4_errors},
  {"signalfd4_sigchld", "child_exit", signalfd4_sigchld},
  {"timerfd_create", "basic", timerfd_create_basic},
  {"timerfd_settime", "relative", timerfd_settime_relative},
  {"timerfd_settime", "interval", timerfd_settime_interval},
  {"timerfd_settime", "abstime", timerfd_settime_abstime},
  {"timerfd_settime", "errors", timerfd_settime_errors},
  {"timerfd_gettime", "basic", timerfd_gettime_basic},
  {"inotify_init1", "basic", inotify_init1_basic},
  {"inotify_add_watch", "create", inotify_add_watch_create},
  {"inotify_add_watch", "modify", inotify_add_watch_modify},
  {"inotify_add_watch", "move", inotify_add_watch_move},
  {"inotify_add_watch", "errors", inotify_add_watch_errors},
  {"inotify_rm_watch", "basic", inotify_rm_watch_basic},
  {"setxattr", "basic", setxattr_basic},
  {"setxattr", "names", setxattr_names},
  {"getxattr", "basic", getxattr_basic},
  {"listxattr", "basic", listxattr_basic},
  {"removexattr", "basic", removexattr_basic},
  {"lsetxattr", "basic", lsetxattr_basic},
  {"lgetxattr", "basic", lgetxattr_basic},
  {"llistxattr", "basic", llistxattr_basic},
  {"lremovexattr", "basic", lremovexattr_basic},
  {"fsetxattr", "basic", fsetxattr_basic},
  {"fgetxattr", "basic", fgetxattr_basic},
  {"flistxattr", "basic", flistxattr_basic},
  {"fremovexattr", "basic", fremovexattr_basic},
  {"memfd_create", "basic", memfd_create_basic},
  {"memfd_create", "seals", memfd_create_seals},
  {"memfd_create", "errors", memfd_create_errors},
  {"rseq", "errors", rseq_errors},
  {"rseq", "register", rseq_register},
  {"pidfd_open", "child", pidfd_open_child},
  {"pidfd_open", "errors", pidfd_open_errors},
  {"pidfd_send_signal", "term", pidfd_send_signal_term},
  {"pidfd_send_signal", "errors", pidfd_send_signal_errors},
  {"pidfd_getfd", "self", pidfd_getfd_self},
  {"pidfd_getfd", "errors", pidfd_getfd_errors},
  {"name_to_handle_at", "basic", name_to_handle_at_basic},
  {"open_by_handle_at", "unprivileged", open_by_handle_at_unprivileged},
  {"io_uring_setup", "errors", io_uring_setup_errors},
  {0, 0, 0},
};

/* ---- benchmarks ---- */
static int bp[2] = {-1, -1};
static long bep = -1, bfd = -1;
static int bs_epoll_ready(void) {
  if (mkpipe(bp) < 0) return -1;
  bep = sc(SYS_epoll_create1, 0);
  sc(SYS_write, bp[1], "a", 1);
  return bep < 0 || ep_add(bep, bp[0], EPOLLIN, 1) < 0;
}
static int bs_epoll_empty(void) {
  if (mkpipe(bp) < 0) return -1;
  bep = sc(SYS_epoll_create1, 0);
  return bep < 0 || ep_add(bep, bp[0], EPOLLIN, 1) < 0;
}
static void bd_close(void) {
  if (bp[0] >= 0) { sc(SYS_close, bp[0]); sc(SYS_close, bp[1]); }
  if (bep >= 0) sc(SYS_close, bep);
  if (bfd >= 0) sc(SYS_close, bfd);
  bp[0] = bp[1] = -1; bep = bfd = -1;
}
SP_BATCH static int b_epoll_ready(long n) { struct sp_epev e[2]; for (long i = 0; i < n; i++) if (ep_wait(bep, e, 2, 0) != 1) return -1; return 0; }
SP_BATCH static int b_epoll_empty(long n) { struct sp_epev e[2]; for (long i = 0; i < n; i++) if (ep_wait(bep, e, 2, 0) != 0) return -1; return 0; }
SP_BATCH static int b_epoll_mod(long n) { for (long i = 0; i < n; i++) if (ep_mod(bep, bp[0], (i & 1) ? EPOLLIN : EPOLLIN | EPOLLET, i)) return -1; return 0; }
static int bs_eventfd(void) { bfd = sc(SYS_eventfd2, 0, 0); return bfd < 0; }
SP_BATCH static int b_eventfd(long n) {
  unsigned long long v = 1;
  for (long i = 0; i < n; i++) { if (sc(SYS_write, bfd, &v, 8) != 8 || sc(SYS_read, bfd, &v, 8) != 8) return -1; }
  return 0;
}
static int bs_timerfd(void) {
  bfd = sc(SYS_timerfd_create, CLOCK_MONOTONIC, 0);
  struct sp_its it;
  memset(&it, 0, sizeof it);
  it.value.tv_sec = 1000;
  return bfd < 0 || sc(SYS_timerfd_settime, bfd, 0, &it, 0) < 0;
}
SP_BATCH static int b_timerfd_gettime(long n) { struct sp_its g; for (long i = 0; i < n; i++) if (sc(SYS_timerfd_gettime, bfd, &g)) return -1; return 0; }
SP_BATCH static int b_memfd(long n) {
  for (long i = 0; i < n; i++) { long fd = sc(SYS_memfd_create, "b", 0); if (fd < 0) return -1; sc(SYS_close, fd); }
  return 0;
}
static int bs_xattr(void) { return sp_mkfile("bx", "x") || sc(SYS_setxattr, "bx", "user.a", "abc", 3, 0) < 0; }
static void bd_xattr(void) { sc(SYS_unlinkat, AT_FDCWD, "bx", 0); }
SP_BATCH static int b_getxattr(long n) { char b[8]; for (long i = 0; i < n; i++) if (sc(SYS_getxattr, "bx", "user.a", b, sizeof b) != 3) return -1; return 0; }
SP_BATCH static int b_pidfd(long n) {
  long self = sc(SYS_getpid);
  for (long i = 0; i < n; i++) { long fd = sc(SYS_pidfd_open, self, 0); if (fd < 0) return -1; sc(SYS_close, fd); }
  return 0;
}
const struct tbench bench_linuxonly[] = {
  {"epoll_pwait", "epoll_pwait one ready fd", bs_epoll_ready, b_epoll_ready, bd_close},
  {"epoll_pwait", "epoll_pwait timeout 0, nothing ready", bs_epoll_empty, b_epoll_empty, bd_close},
  {"epoll_ctl", "epoll_ctl MOD", bs_epoll_empty, b_epoll_mod, bd_close},
  {"eventfd2", "eventfd write+read", bs_eventfd, b_eventfd, bd_close},
  {"timerfd_gettime", "timerfd_gettime armed", bs_timerfd, b_timerfd_gettime, bd_close},
  {"memfd_create", "memfd_create+close", 0, b_memfd, 0},
  {"getxattr", "getxattr user.a", bs_xattr, b_getxattr, bd_xattr},
  {"pidfd_open", "pidfd_open+close self", 0, b_pidfd, 0},
  {0, 0, 0, 0, 0},
};
const struct tchild children_linuxonly[] = {{"lx_rseq", child_rseq}, {0, 0}};
