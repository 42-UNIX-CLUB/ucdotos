// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: files (copies inside the kernel, select and poll with a signal mask,
 * socket pairs and accept4, the multi-message calls, file hints, close_range, openat2,
 * FIFOs, pipe sizes, owners, FIONREAD/FIONBIO, holes, and the mount calls). */
#include "sp.h"
#ifndef __wasm__
#include <sys/ioctl.h>
#include <sys/socket.h>
#endif
#ifndef O_APPEND
#define O_APPEND 02000
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 04000
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0200000
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 02000000
#endif
#ifndef O_ASYNC
#define O_ASYNC 020000
#endif
#ifndef SEEK_DATA
#define SEEK_DATA 3
#define SEEK_HOLE 4
#endif
#ifndef F_SETOWN
#define F_SETOWN 8
#define F_GETOWN 9
#endif
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#define F_GETPIPE_SZ 1032
#endif
#ifndef FIONREAD
#define FIONREAD 0x541B
#endif
#ifndef FIONBIO
#define FIONBIO 0x5421
#endif
#ifndef AF_UNIX
#define AF_UNIX 1
#endif
#ifndef AF_INET
#define AF_INET 2
#endif
#ifndef SOCK_STREAM
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#endif
#ifndef SOCK_RAW
#define SOCK_RAW 3
#endif
#ifndef SOCK_SEQPACKET
#define SOCK_SEQPACKET 5
#endif
#ifndef SOCK_NONBLOCK
#define SOCK_NONBLOCK O_NONBLOCK
#endif
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC O_CLOEXEC
#endif
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x40
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x4000
#endif
#ifndef SPLICE_F_NONBLOCK
#define SPLICE_F_NONBLOCK 2
#endif
#ifndef POSIX_FADV_NORMAL
#define POSIX_FADV_NORMAL 0
#define POSIX_FADV_SEQUENTIAL 2
#define POSIX_FADV_WILLNEED 3
#define POSIX_FADV_DONTNEED 4
#endif
#ifndef SYNC_FILE_RANGE_WRITE
#define SYNC_FILE_RANGE_WRITE 2
#endif
#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC 4
#endif
#ifndef RESOLVE_NO_SYMLINKS
#define RESOLVE_NO_SYMLINKS 0x04
#define RESOLVE_BENEATH 0x08
#endif
#ifndef POLLIN
#define POLLIN 1
#define POLLOUT 4
#endif
#ifndef POLLNVAL
#define POLLNVAL 0x20
#endif
#ifndef S_IFIFO
#define S_IFIFO 0010000
#endif
#ifndef S_IFCHR
#define S_IFCHR 0020000
#endif
#ifndef MNT_DETACH
#define MNT_DETACH 2
#endif

/* kernel structures with Linux's layout (natural alignment gives the 64-bit one) */
struct sp_open_how { unsigned long long flags, mode, resolve; };
struct sp_iovec { void *base; unsigned long len; };
struct sp_pollfd { int fd; short events, revents; };
struct sp_sigdata { void *ss; unsigned long len; }; /* pselect6's sixth argument */
struct sp_msghdr {
  void *name;
  unsigned int namelen;
  struct sp_iovec *iov;
  unsigned long iovlen;
  void *control;
  unsigned long controllen;
  int flags;
};
struct sp_mmsghdr { struct sp_msghdr hdr; unsigned int len; };
struct sp_sockaddr_un { unsigned short family; char path[108]; };
#define SP_SIGSET 8 /* the kernel's sigset size on both */
#define SIGBIT(s) (1ULL << ((s) - 1))

/* ---- small helpers ---- */
static long mkpipe(int p[2]) { return sc(SYS_pipe2, p, 0); }
static long openf(const char *name, int flags) { return sc(SYS_openat, AT_FDCWD, name, flags, 0644); }
static long mkfile_fd(const char *name, const char *data, int flags) {
  if (sp_mkfile(name, data) < 0) return -EIO;
  return openf(name, flags);
}
static long pos(long fd) { return sc(SYS_lseek, fd, 0, SEEK_CUR); }
/* a read that never waits, whatever the descriptor's flags: a case must not hang when the
 * call before it did not deliver */
static long read_nb(long fd, void *b, long n) {
  long fl = sc(SYS_fcntl, fd, F_GETFL);
  if (fl >= 0 && !(fl & O_NONBLOCK)) sc(SYS_fcntl, fd, F_SETFL, fl | O_NONBLOCK);
  long r = sc(SYS_read, fd, b, n);
  if (fl >= 0 && !(fl & O_NONBLOCK)) sc(SYS_fcntl, fd, F_SETFL, fl);
  return r;
}
/* a read that is about non-blocking mode: done only when the flag is really set */
static void T_read_nonblock(const char *key, long fd) {
  char b[8];
  long fl = sc(SYS_fcntl, fd, F_GETFL);
  if (fl < 0 || !(fl & O_NONBLOCK)) { T_str(key, "flag_not_set"); return; }
  T_ret(key, sc(SYS_read, fd, b, sizeof b));
}
static int readis(long fd, const char *want) {
  char b[64];
  long n = (long)strlen(want);
  long r = read_nb(fd, b, sizeof b);
  return r == n && !memcmp(b, want, n);
}
static int fileis(const char *name, const char *want) {
  long fd = openf(name, O_RDONLY);
  if (fd < 0) return 0;
  int ok = readis(fd, want);
  sc(SYS_close, fd);
  return ok;
}
static long getfl(long fd) { return sc(SYS_fcntl, fd, F_GETFL); }
static long getfd(long fd) { return sc(SYS_fcntl, fd, F_GETFD); }
static void fdset(unsigned char *s, int fd) { s[fd / 8] |= (unsigned char)(1 << (fd % 8)); }
static int fdisset(const unsigned char *s, int fd) { return (s[fd / 8] >> (fd % 8)) & 1; }
static long long ts_ns(const struct timespec *t) { return (long long)t->tv_sec * 1000000000LL + t->tv_nsec; }
static volatile int got_usr1;
static void on_usr1(int s) { (void)s; got_usr1++; }
/* a SIGUSR1 left pending would kill the run once the driver resets the handler and the
 * mask: ignoring it discards it */
static void drop_usr1(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = SIG_IGN;
  sigaction(SIGUSR1, &sa, 0);
}
static void catch_usr1(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_usr1;
  sigaction(SIGUSR1, &sa, 0);
  got_usr1 = 0;
}

/* ---- sendfile ---- */
static void sendfile_to_pipe(void) {
  long fd = mkfile_fd("src", "hello world", O_RDONLY);
  int p[2];
  mkpipe(p);
  T_ret("ret", sc(SYS_sendfile, p[1], fd, 0, 11));
  T_bool("data", readis(p[0], "hello world"));
  T_ret("pos_moved", pos(fd));
}
static void sendfile_offset(void) {
  long in = mkfile_fd("src", "hello world", O_RDONLY);
  long out = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  long long off = 6;
  T_ret("ret", sc(SYS_sendfile, out, in, &off, 5));
  T_val("off_now", off);
  T_ret("in_pos_kept", pos(in));
  T_ret("out_pos", pos(out));
  T_bool("data", fileis("dst", "world"));
  off = 100;
  T_ret("past_end", sc(SYS_sendfile, out, in, &off, 5));
  T_val("off_past_end", off);
}
static void sendfile_errors(void) {
  long in = mkfile_fd("src", "hello world", O_RDONLY);
  long app = openf("app", O_WRONLY | O_CREAT | O_APPEND);
  long out = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  long long off = 0;
  T_ret("append_dest", sc(SYS_sendfile, app, in, &off, 5));
  T_ret("bad_in", sc(SYS_sendfile, out, 200, 0, 5));
  T_ret("bad_out", sc(SYS_sendfile, 200, in, 0, 5));
  T_ret("count_zero", sc(SYS_sendfile, out, in, 0, 0));
  T_ret("in_pos", pos(in));
  T_ret("in_writeonly", sc(SYS_sendfile, out, out, 0, 5));
  T_ret("bad_offptr", sc(SYS_sendfile, out, in, SP_BADPTR, 5));
}

/* ---- copy_file_range ---- */
static void cfr_basic(void) {
  long in = mkfile_fd("src", "abcdefgh", O_RDONLY);
  long out = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  T_ret("ret", sc(SYS_copy_file_range, in, 0, out, 0, 8, 0));
  T_ret("in_pos", pos(in));
  T_ret("out_pos", pos(out));
  T_bool("data", fileis("dst", "abcdefgh"));
  T_ret("at_eof", sc(SYS_copy_file_range, in, 0, out, 0, 8, 0));
  T_ret("len_zero", sc(SYS_copy_file_range, in, 0, out, 0, 0, 0));
}
static void cfr_offsets(void) {
  long in = mkfile_fd("src", "abcdefgh", O_RDONLY);
  long out = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  long long oi = 2, oo = 0;
  T_ret("ret", sc(SYS_copy_file_range, in, &oi, out, &oo, 3, 0));
  T_val("off_in", oi);
  T_val("off_out", oo);
  T_ret("in_pos_kept", pos(in));
  T_ret("out_pos_kept", pos(out));
  T_bool("data", fileis("dst", "cde"));
}
static void cfr_errors(void) {
  long fd = mkfile_fd("src", "abcdefgh", O_RDWR);
  long out = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  long long a = 0, b = 2;
  T_ret("overlap", sc(SYS_copy_file_range, fd, &a, fd, &b, 4, 0));
  T_ret("flags", sc(SYS_copy_file_range, fd, 0, out, 0, 4, 1));
  long dir = openf(".", O_RDONLY | O_DIRECTORY);
  T_ret("dir_in", sc(SYS_copy_file_range, dir, 0, out, 0, 4, 0));
  T_ret("bad_fd", sc(SYS_copy_file_range, 200, 0, out, 0, 4, 0));
  int p[2];
  mkpipe(p);
  T_ret("pipe_out", sc(SYS_copy_file_range, fd, 0, p[1], 0, 4, 0));
}

/* ---- splice ---- */
static void splice_file_to_pipe(void) {
  long fd = mkfile_fd("src", "0123456789", O_RDONLY);
  int p[2];
  mkpipe(p);
  long long off = 2;
  T_ret("ret", sc(SYS_splice, fd, &off, p[1], 0, 4, 0));
  T_bool("data", readis(p[0], "2345"));
  T_val("off_now", off);
  T_ret("pos_kept", pos(fd));
  T_ret("no_off", sc(SYS_splice, fd, 0, p[1], 0, 3, 0));
  T_ret("pos_moved", pos(fd));
  T_ret("len_zero", sc(SYS_splice, fd, 0, p[1], 0, 0, 0));
}
static void splice_pipe_to_file(void) {
  long fd = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  int p[2];
  mkpipe(p);
  sc(SYS_write, p[1], "abc", 3);
  T_ret("ret", sc(SYS_splice, p[0], 0, fd, 0, 3, 0));
  T_ret("pos", pos(fd));
  T_bool("data", fileis("dst", "abc"));
  sc(SYS_write, p[1], "xy", 2);
  long long off = 10;
  T_ret("with_off", sc(SYS_splice, p[0], 0, fd, &off, 2, 0));
  T_val("off_now", off);
  T_ret("pos_kept", pos(fd));
}
static void splice_errors(void) {
  long in = mkfile_fd("src", "0123456789", O_RDONLY);
  long out = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  int p[2];
  mkpipe(p);
  long long off = 0;
  T_ret("no_pipe", sc(SYS_splice, in, 0, out, 0, 4, 0));
  sc(SYS_write, p[1], "abc", 3);
  T_ret("off_on_pipe", sc(SYS_splice, p[0], &off, out, 0, 3, 0));
  T_ret("bad_flags", sc(SYS_splice, in, 0, p[1], 0, 4, 0x100));
  T_ret("bad_fd", sc(SYS_splice, 200, 0, p[1], 0, 4, 0));
}
static void splice_nonblock(void) {
  long out = openf("dst", O_WRONLY | O_CREAT | O_TRUNC);
  int p[2];
  mkpipe(p);
  T_ret("empty_pipe", sc(SYS_splice, p[0], 0, out, 0, 4, SPLICE_F_NONBLOCK));
  sc(SYS_close, p[1]);
  T_ret("no_writer", sc(SYS_splice, p[0], 0, out, 0, 4, SPLICE_F_NONBLOCK));
}

/* ---- tee ---- */
static void tee_basic(void) {
  int a[2], b[2];
  mkpipe(a);
  mkpipe(b);
  sc(SYS_write, a[1], "hello", 5);
  T_ret("ret", sc(SYS_tee, a[0], b[1], 5, 0));
  T_bool("copy", readis(b[0], "hello"));
  T_bool("left_in_first", readis(a[0], "hello"));
  sc(SYS_write, a[1], "abcdef", 6);
  T_ret("partial", sc(SYS_tee, a[0], b[1], 2, 0));
  T_bool("partial_copy", readis(b[0], "ab"));
}
static void tee_errors(void) {
  int a[2], b[2];
  mkpipe(a);
  mkpipe(b);
  long fd = mkfile_fd("src", "data", O_RDONLY);
  sc(SYS_write, a[1], "hello", 5);
  T_ret("same_pipe", sc(SYS_tee, a[0], a[1], 5, 0));
  T_ret("file_in", sc(SYS_tee, fd, b[1], 5, 0));
  T_ret("wrong_ends", sc(SYS_tee, a[1], b[0], 5, 0));
  T_ret("bad_flags", sc(SYS_tee, a[0], b[1], 5, 0x100));
  int c[2];
  mkpipe(c);
  T_ret("empty_nonblock", sc(SYS_tee, c[0], b[1], 5, SPLICE_F_NONBLOCK));
}

/* ---- vmsplice ---- */
static void vmsplice_basic(void) {
  int p[2];
  mkpipe(p);
  char m1[] = "hel", m2[] = "lo";
  struct sp_iovec iov[2] = {{m1, 3}, {m2, 2}};
  T_ret("ret", sc(SYS_vmsplice, p[1], iov, 2, 0));
  T_bool("data", readis(p[0], "hello"));
  T_ret("nr_zero", sc(SYS_vmsplice, p[1], iov, 0, 0));
}
static void vmsplice_read_end(void) {
  int p[2];
  mkpipe(p);
  sc(SYS_write, p[1], "abc", 3);
  char buf[8] = {0};
  struct sp_iovec iov = {buf, sizeof buf};
  T_ret("ret", sc(SYS_vmsplice, p[0], &iov, 1, 0));
  T_bool("data", !memcmp(buf, "abc", 3));
}
static void vmsplice_errors(void) {
  int p[2];
  mkpipe(p);
  long fd = mkfile_fd("src", "data", O_RDWR);
  char m[] = "x";
  struct sp_iovec iov = {m, 1};
  T_ret("not_pipe", sc(SYS_vmsplice, fd, &iov, 1, 0));
  T_ret("bad_flags", sc(SYS_vmsplice, p[1], &iov, 1, 0x100));
  T_ret("bad_fd", sc(SYS_vmsplice, 200, &iov, 1, 0));
}

/* ---- pselect6 ---- */
static void pselect_ready(void) {
  int p[2];
  mkpipe(p);
  sc(SYS_write, p[1], "x", 1);
  unsigned char rs[128] __attribute__((aligned(8))), ws[128] __attribute__((aligned(8)));
  memset(rs, 0, sizeof rs);
  memset(ws, 0, sizeof ws);
  fdset(rs, p[0]);
  fdset(ws, p[1]);
  struct timespec ts = {5, 0};
  int n = (p[0] > p[1] ? p[0] : p[1]) + 1;
  T_ret("ret", sc(SYS_pselect6, n, rs, ws, 0, &ts, 0));
  T_bool("read_set", fdisset(rs, p[0]));
  T_bool("write_set", fdisset(ws, p[1]));
  T_bool("left_le_5s", ts_ns(&ts) <= 5000000000LL);
  T_bool("left_gt_4s", ts_ns(&ts) > 4000000000LL);
  T_note("time left %lld ns", ts_ns(&ts));
  struct timespec z = {0, 0};
  memset(rs, 0, sizeof rs);
  fdset(rs, p[1]);
  T_ret("write_end_not_readable", sc(SYS_pselect6, n, rs, 0, 0, &z, 0));
}
static void pselect_timeout(void) {
  int p[2];
  mkpipe(p);
  unsigned char rs[128] __attribute__((aligned(8)));
  memset(rs, 0, sizeof rs);
  fdset(rs, p[0]);
  struct timespec ts = {0, 20000000};
  T_ret("ret", sc(SYS_pselect6, p[0] + 1, rs, 0, 0, &ts, 0));
  T_bool("bit_cleared", !fdisset(rs, p[0]));
  T_bool("left_zero", ts.tv_sec == 0 && ts.tv_nsec == 0);
  T_ret("no_fds", sc(SYS_pselect6, 0, 0, 0, 0, &ts, 0));
}
static void pselect_errors(void) {
  unsigned char rs[128] __attribute__((aligned(8)));
  memset(rs, 0, sizeof rs);
  long cl = sc(SYS_dup, 0); /* a closed descriptor inside the table */
  sc(SYS_close, cl);
  fdset(rs, (int)cl);
  struct timespec ts = {0, 0};
  T_ret("bad_fd", sc(SYS_pselect6, cl + 1, rs, 0, 0, &ts, 0));
  memset(rs, 0, sizeof rs);
  T_ret("negative_n", sc(SYS_pselect6, -1, rs, 0, 0, &ts, 0));
  struct timespec bad = {0, 2000000000L};
  T_ret("bad_nsec", sc(SYS_pselect6, 1, rs, 0, 0, &bad, 0));
  T_ret("bad_set_ptr", sc(SYS_pselect6, 1, SP_BADPTR, 0, 0, &ts, 0));
  unsigned long long m = 0;
  struct sp_sigdata sd = {&m, 4};
  T_ret("bad_sigsetsize", sc(SYS_pselect6, 1, rs, 0, 0, &ts, &sd));
}
static void pselect_sigmask(void) {
  catch_usr1();
  unsigned long long blk = SIGBIT(SIGUSR1), none = 0, pend = 0, cur = 0;
  sc(SYS_rt_sigprocmask, SIG_BLOCK, &blk, 0, SP_SIGSET);
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  int p[2];
  mkpipe(p);
  unsigned char rs[128] __attribute__((aligned(8)));
  memset(rs, 0, sizeof rs);
  fdset(rs, p[0]);
  struct timespec ts = {0, 20000000};
  struct sp_sigdata sd = {&blk, SP_SIGSET};
  T_ret("ret_blocked", sc(SYS_pselect6, p[0] + 1, rs, 0, 0, &ts, &sd));
  sc(SYS_getpid);
  T_val("handler_ran", got_usr1);
  sc(SYS_rt_sigpending, &pend, SP_SIGSET);
  T_bool("still_pending", (pend & blk) != 0);
  memset(rs, 0, sizeof rs);
  fdset(rs, p[0]);
  struct timespec ts2 = {1, 0};
  sd.ss = &none;
  T_ret("ret_unblocked", sc(SYS_pselect6, p[0] + 1, rs, 0, 0, &ts2, &sd));
  sc(SYS_getpid);
  T_val("handler_ran_after", got_usr1);
  sc(SYS_rt_sigprocmask, SIG_BLOCK, 0, &cur, SP_SIGSET);
  T_bool("mask_restored", (cur & blk) != 0);
  drop_usr1();
}

/* ---- ppoll ---- */
static void ppoll_ready(void) {
  int p[2];
  mkpipe(p);
  sc(SYS_write, p[1], "x", 1);
  struct sp_pollfd f[3] = {{p[0], POLLIN, -1}, {p[1], POLLOUT, -1}, {-1, POLLIN, -1}};
  struct timespec ts = {5, 0};
  T_ret("ret", sc(SYS_ppoll, f, 3, &ts, 0, SP_SIGSET));
  T_val("rev0", f[0].revents);
  T_val("rev1", f[1].revents);
  T_val("rev_negative_fd", f[2].revents);
  T_bool("left_le_5s", ts_ns(&ts) <= 5000000000LL);
  T_bool("left_gt_4s", ts_ns(&ts) > 4000000000LL);
  T_note("time left %lld ns", ts_ns(&ts));
}
static void ppoll_timeout(void) {
  int p[2];
  mkpipe(p);
  struct sp_pollfd f = {p[0], POLLIN, -1};
  struct timespec ts = {0, 20000000};
  T_ret("ret", sc(SYS_ppoll, &f, 1, &ts, 0, SP_SIGSET));
  T_val("revents", f.revents);
  T_bool("left_zero", ts.tv_sec == 0 && ts.tv_nsec == 0);
  sc(SYS_close, p[1]);
  struct timespec z = {0, 0};
  T_ret("hup", sc(SYS_ppoll, &f, 1, &z, 0, SP_SIGSET));
  T_val("hup_revents", f.revents);
}
static void ppoll_errors(void) {
  struct sp_pollfd f = {200, POLLIN, -1};
  struct timespec ts = {0, 0};
  T_ret("closed_fd", sc(SYS_ppoll, &f, 1, &ts, 0, SP_SIGSET));
  T_bool("nval", f.revents == POLLNVAL);
  T_ret("bad_ptr", sc(SYS_ppoll, SP_BADPTR, 1, &ts, 0, SP_SIGSET));
  T_ret("huge_nfds", sc(SYS_ppoll, &f, 0x7fffffffL, &ts, 0, SP_SIGSET));
  struct timespec bad = {0, 2000000000L};
  f.fd = 0;
  T_ret("bad_nsec", sc(SYS_ppoll, &f, 1, &bad, 0, SP_SIGSET));
  unsigned long long m = 0;
  T_ret("bad_sigsetsize", sc(SYS_ppoll, &f, 1, &ts, &m, 4));
}
static void ppoll_sigmask(void) {
  catch_usr1();
  unsigned long long blk = SIGBIT(SIGUSR1), none = 0, pend = 0, cur = 0;
  sc(SYS_rt_sigprocmask, SIG_BLOCK, &blk, 0, SP_SIGSET);
  sc(SYS_kill, sc(SYS_getpid), SIGUSR1);
  int p[2];
  mkpipe(p);
  struct sp_pollfd f = {p[0], POLLIN, 0};
  struct timespec ts = {0, 20000000};
  T_ret("ret_blocked", sc(SYS_ppoll, &f, 1, &ts, &blk, SP_SIGSET));
  sc(SYS_getpid);
  T_val("handler_ran", got_usr1);
  sc(SYS_rt_sigpending, &pend, SP_SIGSET);
  T_bool("still_pending", (pend & blk) != 0);
  struct timespec ts2 = {1, 0};
  T_ret("ret_unblocked", sc(SYS_ppoll, &f, 1, &ts2, &none, SP_SIGSET));
  sc(SYS_getpid);
  T_val("handler_ran_after", got_usr1);
  sc(SYS_rt_sigprocmask, SIG_BLOCK, 0, &cur, SP_SIGSET);
  T_bool("mask_restored", (cur & blk) != 0);
  drop_usr1();
}

/* ---- socketpair ---- */
static void sp_stream(void) {
  int sv[2] = {-1, -1};
  T_ret("ret", sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, sv));
  T_ret("write01", sc(SYS_write, sv[0], "ping", 4));
  T_bool("read1", readis(sv[1], "ping"));
  T_ret("write10", sc(SYS_write, sv[1], "pong", 4));
  T_bool("read0", readis(sv[0], "pong"));
  sc(SYS_close, sv[1]);
  char b[4];
  T_ret("eof", read_nb(sv[0], b, sizeof b));
}
static void sp_dgram(void) {
  int sv[2] = {-1, -1};
  T_ret("ret", sc(SYS_socketpair, AF_UNIX, SOCK_DGRAM, 0, sv));
  sc(SYS_write, sv[0], "abc", 3);
  sc(SYS_write, sv[0], "de", 2);
  char b[16];
  T_ret("first", read_nb(sv[1], b, sizeof b));
  T_ret("second", read_nb(sv[1], b, sizeof b));
}
static void sp_seqpacket(void) {
  int sv[2] = {-1, -1};
  T_ret("ret", sc(SYS_socketpair, AF_UNIX, SOCK_SEQPACKET, 0, sv));
  sc(SYS_write, sv[0], "abc", 3);
  sc(SYS_write, sv[0], "de", 2);
  char b[16];
  T_ret("first", read_nb(sv[1], b, sizeof b));
  T_ret("second", read_nb(sv[1], b, sizeof b));
}
static void sp_flags(void) {
  int sv[2] = {-1, -1};
  T_ret("ret", sc(SYS_socketpair, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sv));
  T_bool("cloexec0", (getfd(sv[0]) & FD_CLOEXEC) != 0);
  T_bool("cloexec1", (getfd(sv[1]) & FD_CLOEXEC) != 0);
  T_bool("nonblock0", (getfl(sv[0]) & O_NONBLOCK) != 0);
  T_bool("nonblock1", (getfl(sv[1]) & O_NONBLOCK) != 0);
  T_read_nonblock("empty_read", sv[0]);
  int pv[2] = {-1, -1};
  sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, pv);
  T_bool("plain_no_cloexec", (getfd(pv[0]) & FD_CLOEXEC) == 0);
  T_bool("plain_blocking", (getfl(pv[0]) & O_NONBLOCK) == 0);
}
static void sp_errors(void) {
  int sv[2];
  T_ret("inet", sc(SYS_socketpair, AF_INET, SOCK_STREAM, 0, sv));
  T_ret("bad_type", sc(SYS_socketpair, AF_UNIX, 99, 0, sv));
  T_ret("bad_family", sc(SYS_socketpair, 99, SOCK_STREAM, 0, sv));
  T_ret("bad_protocol", sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 2, sv));
  T_ret("raw_is_dgram", sc(SYS_socketpair, AF_UNIX, SOCK_RAW, 0, sv));
  T_ret("packet", sc(SYS_socketpair, AF_UNIX, 10, 0, sv));
  T_ret("bad_flag_bit", sc(SYS_socketpair, AF_UNIX, SOCK_STREAM | 0x100000, 0, sv));
  T_ret("bad_ptr", sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, SP_BADPTR));
}

/* ---- accept4 ---- */
static long listener(int extra) {
  long s = sc(SYS_socket, AF_UNIX, SOCK_STREAM | extra, 0);
  if (s < 0) return s;
  struct sp_sockaddr_un a;
  memset(&a, 0, sizeof a);
  a.family = AF_UNIX;
  strcpy(a.path, "sock");
  long r = sc(SYS_bind, s, &a, 2 + 5);
  if (r < 0) return r;
  r = sc(SYS_listen, s, 4);
  return r < 0 ? r : s;
}
static long dial(void) {
  long c = sc(SYS_socket, AF_UNIX, SOCK_STREAM, 0);
  if (c < 0) return c;
  struct sp_sockaddr_un a;
  memset(&a, 0, sizeof a);
  a.family = AF_UNIX;
  strcpy(a.path, "sock");
  long r = sc(SYS_connect, c, &a, 2 + 5);
  return r < 0 ? r : c;
}
static void accept4_basic(void) {
  long ls = listener(0);
  long c = dial();
  long a = ls >= 0 && c >= 0 ? sc(SYS_accept4, ls, 0, 0, SOCK_CLOEXEC) : -EIO;
  T_ok("ret", a);
  T_ok("listen", ls);
  T_ok("connect", c);
  T_bool("cloexec", (getfd(a) & FD_CLOEXEC) != 0);
  T_bool("blocking", (getfl(a) & O_NONBLOCK) == 0);
  sc(SYS_write, c, "hey", 3);
  T_bool("data", readis(a, "hey"));
}
static void accept4_addr(void) {
  long ls = listener(0);
  long c = dial();
  struct sp_sockaddr_un sa;
  memset(&sa, 0x55, sizeof sa);
  unsigned int len = sizeof sa;
  long a = ls >= 0 && c >= 0 ? sc(SYS_accept4, ls, &sa, &len, SOCK_NONBLOCK) : -EIO;
  T_ok("ret", a);
  T_val("addrlen", len);
  T_val("family", sa.family);
  T_bool("nonblock", (getfl(a) & O_NONBLOCK) != 0);
  T_bool("no_cloexec", (getfd(a) & FD_CLOEXEC) == 0);
}
static void accept4_errors(void) {
  long ls = listener(SOCK_NONBLOCK);
  T_ret("empty_nonblock", ls >= 0 && (getfl(ls) & O_NONBLOCK) ? sc(SYS_accept4, ls, 0, 0, 0) : -EIO);
  T_ret("bad_flags", sc(SYS_accept4, ls, 0, 0, 1));
  int p[2];
  mkpipe(p);
  T_ret("not_socket", sc(SYS_accept4, p[0], 0, 0, 0));
  T_ret("bad_fd", sc(SYS_accept4, 200, 0, 0, 0));
  long s = sc(SYS_socket, AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
  T_ret("not_listening", sc(SYS_accept4, s, 0, 0, 0));
}

/* ---- sendmmsg / recvmmsg (a stream pair: what UC.OS has; message sizes match the buffers) ---- */
static void mmsg_basic(void) {
  int sv[2] = {-1, -1};
  sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, sv);
  char m1[] = "a", m2[] = "bb", m3[] = "ccc";
  struct sp_iovec iv[3] = {{m1, 1}, {m2, 2}, {m3, 3}};
  struct sp_mmsghdr mm[4];
  memset(mm, 0, sizeof mm);
  for (int i = 0; i < 3; i++) { mm[i].hdr.iov = &iv[i]; mm[i].hdr.iovlen = 1; }
  T_ret("sent", sc(SYS_sendmmsg, sv[0], mm, 3, 0));
  T_val("len0", mm[0].len);
  T_val("len1", mm[1].len);
  T_val("len2", mm[2].len);
  char r1[1], r2[2], r3[3], r4[4];
  struct sp_iovec rv[4] = {{r1, 1}, {r2, 2}, {r3, 3}, {r4, 4}};
  struct sp_mmsghdr rm[4];
  memset(rm, 0, sizeof rm);
  for (int i = 0; i < 4; i++) { rm[i].hdr.iov = &rv[i]; rm[i].hdr.iovlen = 1; rm[i].len = 99; }
  T_ret("received", sc(SYS_recvmmsg, sv[1], rm, 4, MSG_DONTWAIT, 0));
  T_val("rlen0", rm[0].len);
  T_val("rlen1", rm[1].len);
  T_val("rlen2", rm[2].len);
  T_bool("data", r1[0] == 'a' && !memcmp(r2, "bb", 2) && !memcmp(r3, "ccc", 3));
}
static void recvmmsg_basic(void) {
  int sv[2] = {-1, -1};
  sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, sv);
  sc(SYS_write, sv[0], "xyyzzz", 6);
  char r1[1], r2[2], r3[3], r4[4];
  struct sp_iovec rv[4] = {{r1, 1}, {r2, 2}, {r3, 3}, {r4, 4}};
  struct sp_mmsghdr rm[4];
  memset(rm, 0, sizeof rm);
  for (int i = 0; i < 4; i++) { rm[i].hdr.iov = &rv[i]; rm[i].hdr.iovlen = 1; rm[i].len = 99; }
  T_ret("ret", sc(SYS_recvmmsg, sv[1], rm, 4, MSG_DONTWAIT, 0));
  T_val("len0", rm[0].len);
  T_val("len1", rm[1].len);
  T_val("len2", rm[2].len);
  T_val("len3_untouched", rm[3].len);
  T_bool("data", r1[0] == 'x' && !memcmp(r2, "yy", 2) && !memcmp(r3, "zzz", 3));
  T_ret("vlen0", sc(SYS_recvmmsg, sv[1], rm, 0, MSG_DONTWAIT, 0));
}
static void mmsg_init(struct sp_mmsghdr *mm, struct sp_iovec *iv, char *b) {
  iv->base = b;
  iv->len = 4;
  memset(mm, 0, sizeof *mm);
  mm->hdr.iov = iv;
  mm->hdr.iovlen = 1;
}
static void sendmmsg_errors(void) {
  int sv[2] = {-1, -1};
  sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, sv);
  char b[4] = {'a', 'b', 'c', 'd'};
  struct sp_iovec iv;
  struct sp_mmsghdr mm;
  mmsg_init(&mm, &iv, b);
  int p[2];
  mkpipe(p);
  T_ret("not_socket", sc(SYS_sendmmsg, p[1], &mm, 1, 0));
  T_ret("vlen0", sc(SYS_sendmmsg, sv[0], &mm, 0, 0));
  T_ret("bad_fd", sc(SYS_sendmmsg, 200, &mm, 1, 0));
  sc(SYS_close, sv[1]);
  T_ret("peer_gone", sc(SYS_sendmmsg, sv[0], &mm, 1, MSG_NOSIGNAL));
}
static void recvmmsg_errors(void) {
  int sv[2] = {-1, -1};
  sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, sv);
  char b[4];
  struct sp_iovec iv;
  struct sp_mmsghdr mm;
  mmsg_init(&mm, &iv, b);
  T_ret("empty", sc(SYS_recvmmsg, sv[1], &mm, 1, MSG_DONTWAIT, 0));
  int p[2];
  mkpipe(p);
  T_ret("not_socket", sc(SYS_recvmmsg, p[0], &mm, 1, 0, 0));
  T_ret("bad_fd", sc(SYS_recvmmsg, 200, &mm, 1, 0, 0));
  sc(SYS_close, sv[0]);
  T_ret("eof", sc(SYS_recvmmsg, sv[1], &mm, 1, MSG_DONTWAIT, 0));
}

/* ---- fadvise64, readahead, sync_file_range ---- */
static void fadvise_basic(void) {
  long fd = mkfile_fd("f", "hello world", O_RDONLY);
  T_ret("normal", sc(SYS_fadvise64, fd, 0, 0, POSIX_FADV_NORMAL));
  T_ret("sequential", sc(SYS_fadvise64, fd, 0, 100, POSIX_FADV_SEQUENTIAL));
  T_ret("willneed", sc(SYS_fadvise64, fd, 0, 100, POSIX_FADV_WILLNEED));
  T_ret("dontneed", sc(SYS_fadvise64, fd, 0, 0, POSIX_FADV_DONTNEED));
  T_ret("pos_kept", pos(fd));
}
static void fadvise_errors(void) {
  long fd = mkfile_fd("f", "hello world", O_RDONLY);
  T_ret("bad_advice", sc(SYS_fadvise64, fd, 0, 0, 99));
  int p[2];
  mkpipe(p);
  T_ret("pipe", sc(SYS_fadvise64, p[0], 0, 0, POSIX_FADV_NORMAL));
  T_ret("bad_fd", sc(SYS_fadvise64, 200, 0, 0, POSIX_FADV_NORMAL));
}
static void readahead_basic(void) {
  long fd = mkfile_fd("f", "hello world", O_RDONLY);
  T_ret("ret", sc(SYS_readahead, fd, 0, 4096));
  T_ret("pos_kept", pos(fd));
  int p[2];
  mkpipe(p);
  T_ret("pipe", sc(SYS_readahead, p[0], 0, 4096));
  long wo = openf("f", O_WRONLY);
  T_ret("write_only", sc(SYS_readahead, wo, 0, 4096));
  T_ret("bad_fd", sc(SYS_readahead, 200, 0, 4096));
}
static void sfr_basic(void) {
  long fd = mkfile_fd("f", "hello world", O_RDWR);
  T_ret("ret", sc(SYS_sync_file_range, fd, 0, 0, SYNC_FILE_RANGE_WRITE));
  T_ret("no_flags", sc(SYS_sync_file_range, fd, 0, 11, 0));
  T_ret("bad_flags", sc(SYS_sync_file_range, fd, 0, 0, 8));
  T_ret("negative_off", sc(SYS_sync_file_range, fd, -1, 0, 0));
  int p[2];
  mkpipe(p);
  T_ret("pipe", sc(SYS_sync_file_range, p[1], 0, 0, 0));
  T_ret("bad_fd", sc(SYS_sync_file_range, 200, 0, 0, 0));
}

/* ---- close_range (descriptors below 64: UC.OS has 64 per process) ---- */
static void close_range_basic(void) {
  sc(SYS_fcntl, 0, F_DUPFD, 40);
  sc(SYS_fcntl, 0, F_DUPFD, 41);
  sc(SYS_fcntl, 0, F_DUPFD, 42);
  T_ret("ret", sc(SYS_close_range, 40, 41, 0));
  T_ret("fd40", getfd(40));
  T_ret("fd41", getfd(41));
  T_ret("fd42", getfd(42));
  T_ret("empty_range", sc(SYS_close_range, 60, 62, 0));
  T_ret("to_max", sc(SYS_close_range, 42, 0xffffffffUL, 0));
  T_ret("fd42_after", getfd(42));
}
static void close_range_cloexec(void) {
  sc(SYS_fcntl, 0, F_DUPFD, 50);
  sc(SYS_fcntl, 0, F_DUPFD, 51);
  T_ret("ret", sc(SYS_close_range, 50, 50, CLOSE_RANGE_CLOEXEC));
  T_ret("fd50", getfd(50));
  T_ret("fd51", getfd(51));
}
static void close_range_errors(void) {
  T_ret("first_gt_last", sc(SYS_close_range, 10, 5, 0));
  T_ret("bad_flags", sc(SYS_close_range, 40, 41, 1));
}

/* ---- openat2 ---- */
static void openat2_basic(void) {
  sp_mkfile("f", "abc");
  struct sp_open_how h = {O_RDONLY, 0, 0};
  long fd = sc(SYS_openat2, AT_FDCWD, "f", &h, sizeof h);
  T_ok("ret", fd);
  T_bool("data", readis(fd, "abc"));
  struct sp_open_how c = {O_WRONLY | O_CREAT | O_EXCL, 0600, 0};
  long g = sc(SYS_openat2, AT_FDCWD, "g", &c, sizeof c);
  T_ok("create", g);
  struct stat st;
  memset(&st, 0, sizeof st);
  sc(SYS_fstat, g, &st);
  T_val("mode", st.st_mode & 07777);
  T_ret("exists", sc(SYS_openat2, AT_FDCWD, "g", &c, sizeof c));
  struct sp_open_how x = {O_RDONLY | O_CLOEXEC, 0, 0};
  long e = sc(SYS_openat2, AT_FDCWD, "f", &x, sizeof x);
  T_bool("cloexec", (getfd(e) & FD_CLOEXEC) != 0);
}
static void openat2_size(void) {
  sp_mkfile("f", "abc");
  unsigned long long big[5] = {O_RDONLY, 0, 0, 0, 0};
  T_ret("too_small", sc(SYS_openat2, AT_FDCWD, "f", big, 16));
  T_ok("larger_zero_tail", sc(SYS_openat2, AT_FDCWD, "f", big, sizeof big));
  big[4] = 1;
  T_ret("larger_nonzero_tail", sc(SYS_openat2, AT_FDCWD, "f", big, sizeof big));
  T_ret("bad_ptr", sc(SYS_openat2, AT_FDCWD, "f", SP_BADPTR, 24));
}
static void openat2_flags(void) {
  sp_mkfile("f", "abc");
  struct sp_open_how h = {O_RDONLY, 0, 0x1000};
  T_ret("unknown_resolve", sc(SYS_openat2, AT_FDCWD, "f", &h, sizeof h));
  struct sp_open_how m = {O_RDONLY, 0644, 0};
  T_ret("mode_without_creat", sc(SYS_openat2, AT_FDCWD, "f", &m, sizeof m));
  struct sp_open_how u = {O_RDONLY | (1ULL << 40), 0, 0};
  T_ret("unknown_flag", sc(SYS_openat2, AT_FDCWD, "f", &u, sizeof u));
  struct sp_open_how b = {O_WRONLY | O_CREAT, 010000, 0};
  T_ret("mode_too_big", sc(SYS_openat2, AT_FDCWD, "n", &b, sizeof b));
}
static void openat2_resolve(void) {
  sp_mkfile("f", "abc");
  sc(SYS_mkdirat, AT_FDCWD, "d", 0755);
  sp_mkfile("d/in", "in");
  sc(SYS_symlinkat, "f", AT_FDCWD, "ln");
  long d = openf("d", O_RDONLY | O_DIRECTORY);
  struct sp_open_how h = {O_RDONLY, 0, RESOLVE_BENEATH};
  T_ret("beneath_dotdot", sc(SYS_openat2, d, "../f", &h, sizeof h));
  T_ok("beneath_inside", sc(SYS_openat2, d, "in", &h, sizeof h));
  T_ret("beneath_absolute", sc(SYS_openat2, d, "/", &h, sizeof h));
  struct sp_open_how s = {O_RDONLY, 0, RESOLVE_NO_SYMLINKS};
  T_ret("no_symlinks", sc(SYS_openat2, AT_FDCWD, "ln", &s, sizeof s));
  T_ok("no_symlinks_plain", sc(SYS_openat2, AT_FDCWD, "f", &s, sizeof s));
  struct sp_open_how p = {O_RDONLY, 0, 0};
  T_ok("symlink_followed", sc(SYS_openat2, AT_FDCWD, "ln", &p, sizeof p));
}

/* ---- FIFOs ---- */
static void fifo_basic(void) {
  T_ret("mknod", sc(SYS_mknodat, AT_FDCWD, "fifo", S_IFIFO | 0644, 0));
  struct stat st;
  memset(&st, 0, sizeof st);
  sc(SYS_newfstatat, AT_FDCWD, "fifo", &st, 0);
  T_bool("is_fifo", S_ISFIFO(st.st_mode));
  T_val("perm", st.st_mode & 0777);
  T_ret("exists", sc(SYS_mknodat, AT_FDCWD, "fifo", S_IFIFO | 0644, 0));
  T_ret("chardev", sc(SYS_mknodat, AT_FDCWD, "cdev", S_IFCHR | 0644, 0x0103));
  T_ret("regular", sc(SYS_mknodat, AT_FDCWD, "reg", S_IFREG | 0644, 0));
}
static void fifo_open(void) {
  T_ret("mknod", sc(SYS_mknodat, AT_FDCWD, "fifo", S_IFIFO | 0644, 0));
  T_ret("writer_alone", openf("fifo", O_WRONLY | O_NONBLOCK));
  long r = openf("fifo", O_RDONLY | O_NONBLOCK);
  T_ok("reader", r);
  long w = openf("fifo", O_WRONLY | O_NONBLOCK);
  T_ok("writer", w);
  char b[8];
  T_read_nonblock("empty_read", r);
  T_ret("write", sc(SYS_write, w, "abc", 3));
  T_bool("data", readis(r, "abc"));
  T_ret("lseek", sc(SYS_lseek, r, 0, SEEK_SET));
  sc(SYS_close, w);
  T_ret("eof", read_nb(r, b, sizeof b));
  long rw = openf("fifo", O_RDWR | O_NONBLOCK);
  T_ok("rdwr", rw);
}

/* ---- pipe sizes (fcntl F_GETPIPE_SZ / F_SETPIPE_SZ) ---- */
static void pipe_sz(void) {
  int p[2];
  mkpipe(p);
  long g = sc(SYS_fcntl, p[0], F_GETPIPE_SZ);
  T_ok("get", g);
  T_bool("ge_4096", g >= 4096);
  long s = sc(SYS_fcntl, p[1], F_SETPIPE_SZ, 65536);
  T_ok("set_64k", s);
  T_bool("set_ge_64k", s >= 65536);
  T_bool("get_ge_64k", sc(SYS_fcntl, p[0], F_GETPIPE_SZ) >= 65536);
  T_ret("too_big", sc(SYS_fcntl, p[0], F_SETPIPE_SZ, 16 << 20));
  long fd = mkfile_fd("f", "x", O_RDONLY);
  T_ret("not_pipe", sc(SYS_fcntl, fd, F_GETPIPE_SZ));
}
static void pipe_sz_busy(void) {
  int p[2];
  sc(SYS_pipe2, p, O_NONBLOCK); /* the write must not wait if the pipe is smaller */
  static char buf[8192];
  memset(buf, 'x', sizeof buf);
  T_ret("write", sc(SYS_write, p[1], buf, sizeof buf));
  T_ret("shrink_busy", sc(SYS_fcntl, p[0], F_SETPIPE_SZ, 4096));
  char rb[8192];
  read_nb(p[0], rb, sizeof rb);
  T_ret("shrink_empty", sc(SYS_fcntl, p[0], F_SETPIPE_SZ, 4096));
  T_ret("get_after", sc(SYS_fcntl, p[0], F_GETPIPE_SZ));
}

/* ---- F_SETOWN / F_GETOWN, O_ASYNC ---- */
static void fcntl_owner(void) {
  int p[2];
  mkpipe(p);
  long me = sc(SYS_getpid);
  T_ret("set_self", sc(SYS_fcntl, p[0], F_SETOWN, me));
  T_bool("get_is_self", sc(SYS_fcntl, p[0], F_GETOWN) == me);
  long pg = sc(SYS_getpgid, 0);
  T_ret("set_group", sc(SYS_fcntl, p[0], F_SETOWN, -pg));
  T_bool("get_is_group", sc(SYS_fcntl, p[0], F_GETOWN) == -pg);
  T_ret("set_zero", sc(SYS_fcntl, p[0], F_SETOWN, 0));
  T_ret("get_zero", sc(SYS_fcntl, p[0], F_GETOWN));
  T_ret("set_missing", sc(SYS_fcntl, p[0], F_SETOWN, 999999));
  T_ret("bad_fd", sc(SYS_fcntl, 200, F_GETOWN));
}
static void fcntl_async(void) {
  int p[2];
  mkpipe(p);
  long fl = getfl(p[0]);
  T_ret("set", sc(SYS_fcntl, p[0], F_SETFL, fl | O_ASYNC));
  T_bool("async_on", (getfl(p[0]) & O_ASYNC) != 0);
  T_ret("clear", sc(SYS_fcntl, p[0], F_SETFL, fl));
  T_bool("async_off", (getfl(p[0]) & O_ASYNC) == 0);
}

/* ---- ioctl FIONREAD / FIONBIO ---- */
static void ioctl_fionread(void) {
  int p[2];
  mkpipe(p);
  sc(SYS_write, p[1], "abcde", 5);
  int n = -1;
  T_ret("ret", sc(SYS_ioctl, p[0], FIONREAD, &n));
  T_val("pipe_bytes", n);
  long fd = mkfile_fd("f", "0123456789", O_RDONLY);
  sc(SYS_lseek, fd, 3, SEEK_SET);
  n = -1;
  T_ret("file", sc(SYS_ioctl, fd, FIONREAD, &n));
  T_val("file_left", n);
  int sv[2] = {-1, -1};
  sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, sv);
  sc(SYS_write, sv[0], "xyz", 3);
  n = -1;
  T_ret("socket", sc(SYS_ioctl, sv[1], FIONREAD, &n));
  T_val("socket_bytes", n);
  T_ret("unknown_request", sc(SYS_ioctl, p[0], 0x5499, &n));
}
static void ioctl_fionbio(void) {
  int p[2];
  mkpipe(p);
  int on = 1, off = 0;
  T_ret("ret", sc(SYS_ioctl, p[0], FIONBIO, &on));
  T_bool("nonblock_on", (getfl(p[0]) & O_NONBLOCK) != 0);
  T_read_nonblock("empty_read", p[0]);
  T_ret("off", sc(SYS_ioctl, p[0], FIONBIO, &off));
  T_bool("nonblock_off", (getfl(p[0]) & O_NONBLOCK) == 0);
}

/* ---- holes: SEEK_DATA / SEEK_HOLE (only what every file system must answer) ---- */
static void lseek_holes(void) {
  long fd = openf("sparse", O_RDWR | O_CREAT | O_TRUNC);
  const long M = 1L << 20;
  T_ret("pwrite", sc(SYS_pwrite64, fd, "x", 1, M));
  struct stat st;
  memset(&st, 0, sizeof st);
  sc(SYS_fstat, fd, &st);
  T_val("size", (long long)st.st_size);
  long d = sc(SYS_lseek, fd, 0, SEEK_DATA);
  T_ok("data0", d);
  T_bool("data0_in_range", d >= 0 && d <= M);
  long h = sc(SYS_lseek, fd, 0, SEEK_HOLE);
  T_ok("hole0", h);
  T_bool("hole0_in_range", h >= 0 && h <= M + 1);
  T_ret("data_last", sc(SYS_lseek, fd, M, SEEK_DATA));
  T_ret("hole_last", sc(SYS_lseek, fd, M, SEEK_HOLE));
  T_ret("data_eof", sc(SYS_lseek, fd, M + 1, SEEK_DATA));
  T_ret("hole_eof", sc(SYS_lseek, fd, M + 1, SEEK_HOLE));
  T_ret("data_past", sc(SYS_lseek, fd, M + 100, SEEK_DATA));
}
static void lseek_holes_small(void) {
  long fd = mkfile_fd("f", "hello", O_RDONLY);
  T_ret("data0", sc(SYS_lseek, fd, 0, SEEK_DATA));
  long h = sc(SYS_lseek, fd, 0, SEEK_HOLE);
  T_ok("hole0", h);
  T_bool("hole0_in_range", h > 0 && h <= 5);
  int p[2];
  mkpipe(p);
  T_ret("pipe", sc(SYS_lseek, p[0], 0, SEEK_DATA));
  T_ret("bad_whence", sc(SYS_lseek, fd, 0, 7));
  /* SEEK_DATA from a negative offset: tmpfs gives ENXIO, btrfs gives 0. It depends on the
   * host's file system, so it is noted and not compared. */
  long neg = sc(SYS_lseek, fd, -1, SEEK_DATA);
  T_note("lseek_holes/small: SEEK_DATA from -1 gives %s", neg < 0 ? errname((int)-neg) : "0");
}

/* ---- mount, umount2, pivot_root: privileged ---- */
static void mount_eperm(void) {
  sc(SYS_mkdirat, AT_FDCWD, "m", 0755);
  T_ret("ret", sc(SYS_mount, "none", "m", "tmpfs", 0, 0));
}
static void umount2_eperm(void) {
  T_ret("ret", sc(SYS_umount2, ".", 0));
  T_ret("detach", sc(SYS_umount2, ".", MNT_DETACH));
  T_ret("bad_flags", sc(SYS_umount2, ".", 0x100));
}
static void pivot_root_eperm(void) {
  T_ret("ret", sc(SYS_pivot_root, ".", "."));
}

const struct tcase cases_files[] = {
  {"sendfile", "to_pipe", sendfile_to_pipe},
  {"sendfile", "offset", sendfile_offset},
  {"sendfile", "errors", sendfile_errors},
  {"copy_file_range", "basic", cfr_basic},
  {"copy_file_range", "offsets", cfr_offsets},
  {"copy_file_range", "errors", cfr_errors},
  {"splice", "file_to_pipe", splice_file_to_pipe},
  {"splice", "pipe_to_file", splice_pipe_to_file},
  {"splice", "errors", splice_errors},
  {"splice", "nonblock", splice_nonblock},
  {"tee", "basic", tee_basic},
  {"tee", "errors", tee_errors},
  {"vmsplice", "basic", vmsplice_basic},
  {"vmsplice", "read_end", vmsplice_read_end},
  {"vmsplice", "errors", vmsplice_errors},
  {"pselect6", "ready", pselect_ready},
  {"pselect6", "timeout", pselect_timeout},
  {"pselect6", "errors", pselect_errors},
  {"pselect6", "sigmask", pselect_sigmask},
  {"ppoll", "ready", ppoll_ready},
  {"ppoll", "timeout", ppoll_timeout},
  {"ppoll", "errors", ppoll_errors},
  {"ppoll", "sigmask", ppoll_sigmask},
  {"socketpair", "stream", sp_stream},
  {"socketpair", "dgram", sp_dgram},
  {"socketpair", "seqpacket", sp_seqpacket},
  {"socketpair", "flags", sp_flags},
  {"socketpair", "errors", sp_errors},
  {"accept4", "basic", accept4_basic},
  {"accept4", "addr", accept4_addr},
  {"accept4", "errors", accept4_errors},
  {"sendmmsg", "stream", mmsg_basic},
  {"sendmmsg", "errors", sendmmsg_errors},
  {"recvmmsg", "stream", recvmmsg_basic},
  {"recvmmsg", "errors", recvmmsg_errors},
  {"fadvise64", "basic", fadvise_basic},
  {"fadvise64", "errors", fadvise_errors},
  {"readahead", "basic", readahead_basic},
  {"sync_file_range", "basic", sfr_basic},
  {"close_range", "basic", close_range_basic},
  {"close_range", "cloexec", close_range_cloexec},
  {"close_range", "errors", close_range_errors},
  {"openat2", "basic", openat2_basic},
  {"openat2", "size", openat2_size},
  {"openat2", "flags", openat2_flags},
  {"openat2", "resolve", openat2_resolve},
  {"fifo", "mknodat", fifo_basic},
  {"fifo", "open", fifo_open},
  {"fcntl_pipe_sz", "basic", pipe_sz},
  {"fcntl_pipe_sz", "busy", pipe_sz_busy},
  {"fcntl_owner", "setown", fcntl_owner},
  {"fcntl_owner", "async", fcntl_async},
  {"ioctl_fio", "fionread", ioctl_fionread},
  {"ioctl_fio", "fionbio", ioctl_fionbio},
  {"lseek_holes", "sparse", lseek_holes},
  {"lseek_holes", "small", lseek_holes_small},
  {"mount", "eperm", mount_eperm},
  {"umount2", "eperm", umount2_eperm},
  {"pivot_root", "eperm", pivot_root_eperm},
  {0, 0, 0},
};

/* ---- benchmarks ---- */
static long bf = -1, bf2 = -1;
static int bp[2] = {-1, -1};
static char b4k[4096];
static int bsetup_file(void) {
  memset(b4k, 'q', sizeof b4k);
  bf = openf("bsrc", O_RDWR | O_CREAT | O_TRUNC);
  if (bf < 0 || sc(SYS_write, bf, b4k, sizeof b4k) != (long)sizeof b4k) return -1;
  bf2 = openf("bdst", O_RDWR | O_CREAT | O_TRUNC);
  return bf2 < 0 || mkpipe(bp) < 0 ? -1 : 0;
}
static int bsetup_pipe(void) {
  if (mkpipe(bp) < 0) return -1;
  return sc(SYS_write, bp[1], "abcde", 5) == 5 ? 0 : -1;
}
static void bdone(void) {
  if (bf >= 0) sc(SYS_close, bf);
  if (bf2 >= 0) sc(SYS_close, bf2);
  if (bp[0] >= 0) sc(SYS_close, bp[0]);
  if (bp[1] >= 0) sc(SYS_close, bp[1]);
  bf = bf2 = bp[0] = bp[1] = -1;
  sc(SYS_unlinkat, AT_FDCWD, "bsrc", 0);
  sc(SYS_unlinkat, AT_FDCWD, "bdst", 0);
}
SP_BATCH static int b_sendfile(long n) {
  static char rb[4096];
  for (long i = 0; i < n; i++) {
    long long off = 0;
    if (sc(SYS_sendfile, bp[1], bf, &off, 4096) != 4096) return -1;
    if (sc(SYS_read, bp[0], rb, sizeof rb) != 4096) return -1;
  }
  return 0;
}
SP_BATCH static int b_cfr(long n) {
  for (long i = 0; i < n; i++) {
    long long oi = 0, oo = 0;
    if (sc(SYS_copy_file_range, bf, &oi, bf2, &oo, 4096, 0) != 4096) return -1;
  }
  return 0;
}
SP_BATCH static int b_splice(long n) {
  static char rb[4096];
  for (long i = 0; i < n; i++) {
    long long off = 0;
    if (sc(SYS_splice, bf, &off, bp[1], 0, 4096, 0) != 4096) return -1;
    if (sc(SYS_read, bp[0], rb, sizeof rb) != 4096) return -1;
  }
  return 0;
}
SP_BATCH static int b_vmsplice(long n) {
  static char rb[4096];
  struct sp_iovec iov = {b4k, sizeof b4k};
  for (long i = 0; i < n; i++) {
    if (sc(SYS_vmsplice, bp[1], &iov, 1, 0) != 4096) return -1;
    if (sc(SYS_read, bp[0], rb, sizeof rb) != 4096) return -1;
  }
  return 0;
}
SP_BATCH static int b_pselect(long n) {
  unsigned char rs[128] __attribute__((aligned(8)));
  for (long i = 0; i < n; i++) {
    struct timespec z = {0, 0};
    memset(rs, 0, 16);
    fdset(rs, bp[0]);
    if (sc(SYS_pselect6, bp[0] + 1, rs, 0, 0, &z, 0) != 1) return -1;
  }
  return 0;
}
SP_BATCH static int b_ppoll(long n) {
  struct sp_pollfd f = {bp[0], POLLIN, 0};
  for (long i = 0; i < n; i++) {
    struct timespec z = {0, 0};
    if (sc(SYS_ppoll, &f, 1, &z, 0, SP_SIGSET) != 1) return -1;
  }
  return 0;
}
SP_BATCH static int b_close_range(long n) { for (long i = 0; i < n; i++) if (sc(SYS_close_range, 60, 62, 0)) return -1; return 0; }
SP_BATCH static int b_openat2(long n) {
  struct sp_open_how h = {O_RDONLY, 0, 0};
  for (long i = 0; i < n; i++) {
    long fd = sc(SYS_openat2, AT_FDCWD, "bsrc", &h, sizeof h);
    if (fd < 0) return -1;
    sc(SYS_close, fd);
  }
  return 0;
}
SP_BATCH static int b_socketpair(long n) {
  int sv[2];
  for (long i = 0; i < n; i++) {
    if (sc(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, sv)) return -1;
    sc(SYS_close, sv[0]);
    sc(SYS_close, sv[1]);
  }
  return 0;
}
SP_BATCH static int b_fadvise(long n) { for (long i = 0; i < n; i++) if (sc(SYS_fadvise64, bf, 0, 0, POSIX_FADV_NORMAL)) return -1; return 0; }
SP_BATCH static int b_pipesz(long n) { for (long i = 0; i < n; i++) if (sc(SYS_fcntl, bp[0], F_GETPIPE_SZ) < 4096) return -1; return 0; }
SP_BATCH static int b_fionread(long n) {
  int v;
  for (long i = 0; i < n; i++) if (sc(SYS_ioctl, bp[0], FIONREAD, &v) || v != 5) return -1;
  return 0;
}
const struct tbench bench_files[] = {
  {"sendfile", "sendfile 4 KiB file to pipe + read", bsetup_file, b_sendfile, bdone},
  {"copy_file_range", "copy_file_range 4 KiB", bsetup_file, b_cfr, bdone},
  {"splice", "splice 4 KiB file to pipe + read", bsetup_file, b_splice, bdone},
  {"vmsplice", "vmsplice 4 KiB + read", bsetup_file, b_vmsplice, bdone},
  {"pselect6", "pselect6 one ready fd, zero timeout", bsetup_pipe, b_pselect, bdone},
  {"ppoll", "ppoll one ready fd, zero timeout", bsetup_pipe, b_ppoll, bdone},
  {"close_range", "close_range empty range", 0, b_close_range, 0},
  {"openat2", "openat2 + close", bsetup_file, b_openat2, bdone},
  {"socketpair", "socketpair + 2 close", 0, b_socketpair, 0},
  {"fadvise64", "fadvise64 NORMAL", bsetup_file, b_fadvise, bdone},
  {"fcntl_pipe_sz", "fcntl F_GETPIPE_SZ", bsetup_pipe, b_pipesz, bdone},
  {"ioctl_fio", "ioctl FIONREAD on a pipe", bsetup_pipe, b_fionread, bdone},
  {0, 0, 0, 0, 0},
};
const struct tchild children_files[] = {{0, 0}};
