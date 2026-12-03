// SPDX-License-Identifier: GPL-2.0-or-later
/* Self-test of the file calls in kernel/fileio.c and their neighbours: sendfile,
 * copy_file_range, splice, tee, vmsplice, select and pselect, close_range, the advice
 * calls, socketpair, accept4, sendmmsg and recvmmsg, openat2, named FIFOs, pipe sizes,
 * the shared ioctl requests, pseudo-terminal functions, glob and nftw.
 *   node tools/run.mjs --build=B --init=/bin/fiotest
 *   node tools/run.mjs --build=B --init=/bin/fiotest --args=bench   (bytes per second) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <signal.h>
#include <glob.h>
#include <ftw.h>
#include <termios.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/sendfile.h>

static int fails, checks;
#define CHECK(name, cond) do { checks++; errno = 0; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)
#define D "/tmp/fiotest"
static char buf[1 << 16], buf2[1 << 16];

static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
static void put(const char *p, const char *s) { int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644); write(fd, s, strlen(s)); close(fd); }
static int get(const char *p, char *b, int cap) { int fd = open(p, O_RDONLY); if (fd < 0) return -1; int n = read(fd, b, cap); close(fd); if (n >= 0 && n < cap) b[n] = 0; return n; }
static long fsize(const char *p) { struct stat st; return stat(p, &st) ? -1 : st.st_size; }
static int readable_now(int fd) { struct pollfd p = {fd, POLLIN, 0}; return poll(&p, 1, 0) == 1 && (p.revents & POLLIN); }
static unsigned char pat(unsigned i) { return (unsigned char)(i * 7 + (i >> 9) * 13 + 1); }
static void make_big(const char *p, long n) {
  int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  for (long i = 0; i < n; i += sizeof buf) {
    long k = n - i < (long)sizeof buf ? n - i : (long)sizeof buf;
    for (long j = 0; j < k; j++) buf[j] = pat(i + j);
    write(fd, buf, k);
  }
  close(fd);
}
static int same_big(const char *p, long n) {
  int fd = open(p, O_RDONLY);
  if (fd < 0) return 0;
  long at = 0, r;
  while ((r = read(fd, buf, sizeof buf)) > 0) { for (long j = 0; j < r; j++) if ((unsigned char)buf[j] != pat(at + j)) { close(fd); return 0; } at += r; }
  close(fd);
  return at == n;
}

/* ---- children ---- */
static void on_alrm(int s) { (void)s; }
static int child(int argc, char **argv) {
  const char *m = argv[1] + 6;
  if (!strcmp(m, "fifo-w") && argc > 2) { /* open for writing (waits for a reader), write, exit */
    int fd = open(argv[2], O_WRONLY);
    if (fd < 0) return 2;
    write(fd, "hi", 2);
    close(fd);
    return 0;
  }
  if (!strcmp(m, "fifo-late-w") && argc > 2) { /* wait a little, then open for writing */
    usleep(80000);
    int fd = open(argv[2], O_WRONLY);
    if (fd < 0) return 2;
    write(fd, "late", 4);
    close(fd);
    return 0;
  }
  if (!strcmp(m, "fifo-eintr") && argc > 2) { /* a reader's wait ends with EINTR; then it stays alive */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alrm;
    sigaction(SIGALRM, &sa, 0); /* no SA_RESTART */
    struct itimerval it = {{0, 0}, {0, 60000}};
    setitimer(ITIMER_REAL, &it, 0);
    int fd = open(argv[2], O_RDONLY);
    int e = errno;
    usleep(300000);
    return fd == -1 && e == EINTR ? 0 : 1;
  }
  return 99;
}
static pid_t spawn_c(const char *mode, const char *arg) {
  char name[48];
  snprintf(name, sizeof name, "child-%s", mode);
  char *av[] = {"fiotest", name, (char *)arg, 0};
  return spawn("/bin/fiotest", av, 0, 0);
}
static int wait_code(pid_t p) { int st; return waitpid(p, &st, 0) == p && WIFEXITED(st) ? WEXITSTATUS(st) : -1; }

/* ---- sendfile, copy_file_range ---- */
static void copies(void) {
  char b[64];
  put(D "/src", "hello, world");
  int in = open(D "/src", O_RDONLY), out = open(D "/dst", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  off_t off = 7;
  CHECK("sendfile with an offset: copies from it, moves it, not the file position",
        sendfile(out, in, &off, 100) == 5 && off == 12 && lseek(in, 0, SEEK_CUR) == 0 && get(D "/dst", b, sizeof b) == 5 && !strcmp(b, "world"));
  CHECK("sendfile without an offset moves the file position", sendfile(out, in, 0, 5) == 5 && lseek(in, 0, SEEK_CUR) == 5 && get(D "/dst", b, sizeof b) == 10 && !strcmp(b, "worldhello"));
  off = 100;
  CHECK("sendfile past the end -> 0", sendfile(out, in, &off, 10) == 0 && off == 100);
  int app = open(D "/dst", O_WRONLY | O_APPEND);
  CHECK("sendfile to an O_APPEND file -> EINVAL", sendfile(app, in, 0, 1) == -1 && errno == EINVAL);
  close(app);
  CHECK("sendfile from a write-only file -> EBADF", sendfile(in, out, 0, 1) == -1 && errno == EBADF);
  CHECK("sendfile with a closed descriptor -> EBADF", sendfile(out, 60, 0, 1) == -1 && errno == EBADF);
  int p[2];
  pipe(p);
  off = 0;
  CHECK("sendfile from a file into a pipe", sendfile(p[1], in, &off, 12) == 12 && read(p[0], b, sizeof b) == 12 && !memcmp(b, "hello, world", 12));
  write(p[1], "piped", 5);
  close(out);
  out = open(D "/dst2", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  CHECK("sendfile from a pipe into a file", sendfile(out, p[0], 0, 100) == 5 && get(D "/dst2", b, sizeof b) == 5 && !strcmp(b, "piped"));
  off = 0;
  CHECK("sendfile from a pipe with an offset -> ESPIPE", sendfile(out, p[0], &off, 1) == -1 && errno == ESPIPE);
  close(out); close(in); close(p[0]); close(p[1]);
  /* a file sent into itself while it grows */
  put(D "/self", "abc");
  int s = open(D "/self", O_RDWR);
  lseek(s, 0, SEEK_END);
  off = 0;
  CHECK("sendfile of a file into itself, growing it", sendfile(s, s, &off, 3) == 3 && get(D "/self", b, sizeof b) == 6 && !strcmp(b, "abcabc"));
  close(s);

  put(D "/a", "0123456789");
  in = open(D "/a", O_RDONLY); out = open(D "/b", O_RDWR | O_CREAT | O_TRUNC, 0644);
  loff_t oi = 2, oo = 3;
  CHECK("copy_file_range with both offsets", copy_file_range(in, &oi, out, &oo, 4, 0) == 4 && oi == 6 && oo == 7 && fsize(D "/b") == 7 &&
        pread(out, b, 8, 0) == 7 && !memcmp(b, "\0\0\0" "2345", 7));
  CHECK("copy_file_range without offsets uses and moves both positions",
        lseek(in, 1, SEEK_SET) == 1 && lseek(out, 0, SEEK_SET) == 0 && copy_file_range(in, 0, out, 0, 3, 0) == 3 && lseek(in, 0, SEEK_CUR) == 4 && lseek(out, 0, SEEK_CUR) == 3);
  oi = 50;
  CHECK("copy_file_range past the end -> 0", copy_file_range(in, &oi, out, 0, 4, 0) == 0);
  CHECK("copy_file_range with flags -> EINVAL", copy_file_range(in, 0, out, 0, 4, 1) == -1 && errno == EINVAL);
  oi = 0; oo = 2;
  int rw = open(D "/a", O_RDWR);
  CHECK("copy_file_range of overlapping ranges of one file -> EINVAL", copy_file_range(rw, &oi, rw, &oo, 4, 0) == -1 && errno == EINVAL);
  oi = 0; oo = 6;
  CHECK("copy_file_range inside one file, ranges apart", copy_file_range(rw, &oi, rw, &oo, 4, 0) == 4 && get(D "/a", b, sizeof b) == 10 && !strcmp(b, "0123450123"));
  close(rw);
  int dfd = open(D, O_RDONLY | O_DIRECTORY);
  CHECK("copy_file_range from a directory -> EISDIR", copy_file_range(dfd, 0, out, 0, 4, 0) == -1 && errno == EISDIR);
  close(dfd);
  pipe(p);
  CHECK("copy_file_range to a pipe -> EINVAL", copy_file_range(in, 0, p[1], 0, 4, 0) == -1 && errno == EINVAL);
  close(p[0]); close(p[1]);
  app = open(D "/b", O_WRONLY | O_APPEND);
  CHECK("copy_file_range to an O_APPEND file -> EBADF", copy_file_range(in, 0, app, 0, 4, 0) == -1 && errno == EBADF);
  close(app); close(in); close(out);
  /* 3 MiB, in pieces the caller loops over */
  make_big(D "/big", 3 << 20);
  in = open(D "/big", O_RDONLY); out = open(D "/big2", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  long tot = 0, r;
  while ((r = copy_file_range(in, 0, out, 0, 1 << 20, 0)) > 0) tot += r;
  close(in); close(out);
  CHECK("copy_file_range of 3 MiB, byte for byte", tot == 3 << 20 && same_big(D "/big2", 3 << 20));
}

/* ---- splice, tee, vmsplice ---- */
static void splices(void) {
  char b[64];
  int p[2], q[2];
  pipe(p); pipe(q);
  put(D "/s", "abcdefgh");
  int f = open(D "/s", O_RDONLY);
  loff_t o = 2;
  CHECK("splice a file into a pipe, at an offset", splice(f, &o, p[1], 0, 3, 0) == 3 && o == 5 && read(p[0], b, sizeof b) == 3 && !memcmp(b, "cde", 3));
  CHECK("splice a file into a pipe, at the file position", splice(f, 0, p[1], 0, 2, 0) == 2 && lseek(f, 0, SEEK_CUR) == 2 && read(p[0], b, 2) == 2 && !memcmp(b, "ab", 2));
  int out = open(D "/s2", O_RDWR | O_CREAT | O_TRUNC, 0644);
  write(p[1], "XYZ", 3);
  o = 4;
  CHECK("splice a pipe into a file, at an offset", splice(p[0], 0, out, &o, 10, 0) == 3 && o == 7 && fsize(D "/s2") == 7);
  write(p[1], "12345", 5);
  CHECK("splice a pipe into another pipe", splice(p[0], 0, q[1], 0, 3, 0) == 3 && read(q[0], b, sizeof b) == 3 && !memcmp(b, "123", 3) && read(p[0], b, 8) == 2);
  CHECK("splice with an offset on the pipe side -> ESPIPE", splice(p[0], &o, out, 0, 1, 0) == -1 && errno == ESPIPE);
  CHECK("splice with no pipe -> EINVAL", splice(f, 0, out, 0, 1, 0) == -1 && errno == EINVAL);
  CHECK("splice from a pipe into itself -> EINVAL", splice(p[0], 0, p[1], 0, 1, 0) == -1 && errno == EINVAL);
  CHECK("splice from an empty pipe with SPLICE_F_NONBLOCK -> EAGAIN", splice(p[0], 0, out, 0, 1, SPLICE_F_NONBLOCK) == -1 && errno == EAGAIN);
  int sv[2];
  socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
  write(p[1], "sock", 4);
  CHECK("splice a pipe into a socket, and a socket into a pipe",
        splice(p[0], 0, sv[0], 0, 4, 0) == 4 && splice(sv[1], 0, q[1], 0, 64, 0) == 4 && read(q[0], b, sizeof b) == 4 && !memcmp(b, "sock", 4));
  write(sv[0], "fromsock", 8);
  CHECK("sendfile from a socket into a pipe", sendfile(q[1], sv[1], 0, 64) == 8 && read(q[0], b, sizeof b) == 8 && !memcmp(b, "fromsock", 8));
  write(sv[0], "tofile", 6);
  int sf = open(D "/fromsock", O_RDWR | O_CREAT | O_TRUNC, 0644);
  CHECK("sendfile from a socket into a file", sendfile(sf, sv[1], 0, 64) == 6 && fsize(D "/fromsock") == 6);
  close(sf);
  close(sv[0]); close(sv[1]);
  write(p[1], "tee!", 4);
  CHECK("tee copies and leaves the bytes", tee(p[0], q[1], 64, 0) == 4 && read(q[0], b, sizeof b) == 4 && read(p[0], b + 4, sizeof b) == 4 && !memcmp(b, "tee!tee!", 8));
  CHECK("tee from a file -> EINVAL", tee(f, q[1], 4, 0) == -1 && errno == EINVAL);
  CHECK("tee from an empty pipe with SPLICE_F_NONBLOCK -> EAGAIN", tee(p[0], q[1], 4, SPLICE_F_NONBLOCK) == -1 && errno == EAGAIN);
  struct iovec v[2] = {{"vm", 2}, {"splice", 6}};
  CHECK("vmsplice into a pipe", vmsplice(p[1], v, 2, 0) == 8 && read(p[0], b, sizeof b) == 8 && !memcmp(b, "vmsplice", 8));
  write(p[1], "back", 4);
  char x[2], y[2];
  struct iovec w[2] = {{x, 2}, {y, 2}};
  CHECK("vmsplice out of a pipe", vmsplice(p[0], w, 2, 0) == 4 && !memcmp(x, "ba", 2) && !memcmp(y, "ck", 2));
  CHECK("vmsplice on a file -> EBADF", vmsplice(f, v, 1, 0) == -1 && errno == EBADF);
  close(p[1]);
  CHECK("splice from a pipe with no writer -> 0", splice(p[0], 0, out, 0, 4, 0) == 0);
  close(p[0]); close(q[0]); close(q[1]); close(f); close(out);
}

/* ---- select, pselect ---- */
static volatile int got_usr1;
static void on_usr1(int s) { (void)s; got_usr1++; }
static void selects(void) {
  int p[2];
  pipe(p);
  fd_set r, w;
  struct timeval tv = {0, 0};
  FD_ZERO(&r); FD_SET(p[0], &r);
  CHECK("select on an empty pipe with a zero timeout -> 0", select(p[0] + 1, &r, 0, 0, &tv) == 0 && !FD_ISSET(p[0], &r));
  write(p[1], "x", 1);
  FD_ZERO(&r); FD_SET(p[0], &r); FD_ZERO(&w); FD_SET(p[1], &w);
  CHECK("select: readable and writable", select(p[1] + 1, &r, &w, 0, 0) == 2 && FD_ISSET(p[0], &r) && FD_ISSET(p[1], &w));
  FD_ZERO(&r); FD_SET(p[0], &r);
  tv.tv_sec = 5; tv.tv_usec = 0;
  CHECK("select ready at once writes back (almost) the whole timeout", select(p[0] + 1, &r, 0, 0, &tv) == 1 && tv.tv_sec >= 4);
  read(p[0], buf, 1);
  int hi = dup2(p[0], 40);
  FD_ZERO(&r); FD_SET(40, &r);
  tv.tv_sec = 0; tv.tv_usec = 30000;
  double t0 = now_ms();
  int n = select(41, &r, 0, 0, &tv);
  double t1 = now_ms();
  CHECK("select on descriptor 40 waits out its timeout and writes back 0 left", hi == 40 && n == 0 && t1 - t0 >= 25 && tv.tv_sec == 0 && tv.tv_usec == 0);
  write(p[1], "y", 1);
  FD_ZERO(&r); FD_SET(40, &r);
  CHECK("select sees descriptor 40 readable", select(41, &r, 0, 0, 0) == 1 && FD_ISSET(40, &r));
  close(40);
  FD_ZERO(&r); FD_SET(40, &r);
  CHECK("select on a closed descriptor -> EBADF", select(41, &r, 0, 0, 0) == -1 && errno == EBADF);
  CHECK("select with nfds over 1024 -> EINVAL", select(2000, 0, 0, 0, &tv) == -1 && errno == EINVAL);
  /* pselect's mask: SIGUSR1 blocked and pending; pselect opens it for the wait only */
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_usr1;
  sigaction(SIGUSR1, &sa, 0);
  sigset_t blk, old, now, none;
  sigemptyset(&blk); sigaddset(&blk, SIGUSR1); sigemptyset(&none);
  sigprocmask(SIG_BLOCK, &blk, &old);
  kill(getpid(), SIGUSR1);
  struct timespec ts = {2, 0};
  t0 = now_ms();
  FD_ZERO(&r); FD_SET(p[0], &r);
  fcntl(p[0], F_SETFL, O_NONBLOCK);
  read(p[0], buf, 8); /* empty it: nothing is ready */
  fcntl(p[0], F_SETFL, 0);
  n = pselect(p[0] + 1, &r, 0, 0, &ts, &none);
  int e = errno;
  sigprocmask(SIG_BLOCK, 0, &now);
  CHECK("pselect with a mask: the pending signal runs, EINTR at once, the old mask is back",
        n == -1 && e == EINTR && got_usr1 == 1 && now_ms() - t0 < 1000 && sigismember(&now, SIGUSR1));
  sigprocmask(SIG_SETMASK, &old, 0);
  write(p[1], "z", 1);
  FD_ZERO(&r); FD_SET(p[0], &r);
  CHECK("pselect without a mask", pselect(p[0] + 1, &r, 0, 0, &ts, 0) == 1 && FD_ISSET(p[0], &r));
  close(p[0]); close(p[1]);
}

/* ---- close_range, advice ---- */
static void descriptors(void) {
  int a = open(D "/s", O_RDONLY), b = dup(a), c = dup(a);
  CHECK("close_range with CLOSE_RANGE_CLOEXEC marks without closing", close_range(b, c, CLOSE_RANGE_CLOEXEC) == 0 && fcntl(b, F_GETFD) == FD_CLOEXEC && fcntl(c, F_GETFD) == FD_CLOEXEC);
  CHECK("close_range closes the range and nothing else", close_range(b, c, 0) == 0 && fcntl(b, F_GETFD) == -1 && fcntl(c, F_GETFD) == -1 && fcntl(a, F_GETFD) == 0);
  CHECK("close_range past the table is fine", close_range(60, ~0u, 0) == 0);
  CHECK("close_range with first > last -> EINVAL", close_range(5, 4, 0) == -1 && errno == EINVAL);
  CHECK("close_range with unknown flags -> EINVAL", close_range(60, 61, 1) == -1 && errno == EINVAL);
  int d = dup(a);
  CHECK("F_DUPFD_QUERY: same open file 1, another 0", fcntl(a, F_DUPFD_QUERY, d) == 1 && fcntl(a, F_DUPFD_QUERY, 0) == 0);
  close(d);
  int p[2];
  pipe(p);
  CHECK("posix_fadvise on a file -> 0, on a pipe -> ESPIPE, bad advice -> EINVAL",
        posix_fadvise(a, 0, 0, POSIX_FADV_SEQUENTIAL) == 0 && posix_fadvise(p[0], 0, 0, 0) == ESPIPE && posix_fadvise(a, 0, 0, 9) == EINVAL);
  CHECK("readahead on a file -> 0, on a pipe -> EINVAL", readahead(a, 0, 100) == 0 && readahead(p[0], 0, 1) == -1 && errno == EINVAL);
  int wf = open(D "/s", O_RDWR);
  CHECK("sync_file_range -> 0; bad flags -> EINVAL; a pipe -> ESPIPE",
        sync_file_range(wf, 0, 0, SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER) == 0 && sync_file_range(wf, 0, 0, 8) == -1 && errno == EINVAL &&
        sync_file_range(p[1], 0, 0, 0) == -1 && errno == ESPIPE);
  close(wf);
  /* the requests every file answers */
  int on = 1;
  CHECK("FIONBIO sets O_NONBLOCK", ioctl(p[0], FIONBIO, &on) == 0 && (fcntl(p[0], F_GETFL) & O_NONBLOCK) && read(p[0], buf, 1) == -1 && errno == EAGAIN);
  CHECK("FIOCLEX and FIONCLEX", ioctl(p[0], FIOCLEX) == 0 && fcntl(p[0], F_GETFD) == FD_CLOEXEC && ioctl(p[0], FIONCLEX) == 0 && fcntl(p[0], F_GETFD) == 0);
  write(p[1], "12345", 5);
  int n = -1;
  CHECK("FIONREAD on a pipe", ioctl(p[0], FIONREAD, &n) == 0 && n == 5);
  lseek(a, 3, SEEK_SET);
  CHECK("FIONREAD on a regular file: from the offset to the end", ioctl(a, FIONREAD, &n) == 0 && n == (int)fsize(D "/s") - 3);
  int nul = open("/dev/null", O_RDWR);
  CHECK("isatty(/dev/null) is 0 with ENOTTY", isatty(nul) == 0 && errno == ENOTTY);
  close(nul);
  CHECK("SEEK_DATA and SEEK_HOLE: data to the end, the hole at the end, ENXIO past it",
        lseek(a, 2, SEEK_DATA) == 2 && lseek(a, 0, SEEK_HOLE) == fsize(D "/s") && lseek(a, 100, SEEK_DATA) == -1 && errno == ENXIO);
  CHECK("umount2 with unknown flags -> EINVAL; mount as root -> ENOSYS (no mount table yet)",
        __syscall6(SYS_umount2, (long)"/tmp", 0x100, 0, 0, 0, 0) == -EINVAL && __syscall6(SYS_mount, (long)"none", (long)"/tmp", (long)"tmpfs", 0, 0, 0) == -ENOSYS);
  close(a); close(p[0]); close(p[1]);
}

/* ---- pipes: sizes, PIPE_BUF ---- */
static void pipes(void) {
  int p[2];
  pipe2(p, O_NONBLOCK);
  CHECK("F_GETPIPE_SZ is 65536", fcntl(p[0], F_GETPIPE_SZ) == 65536);
  CHECK("F_SETPIPE_SZ rounds up to a power of two", fcntl(p[0], F_SETPIPE_SZ, 100000) == 131072 && fcntl(p[1], F_GETPIPE_SZ) == 131072);
  CHECK("F_SETPIPE_SZ to 1 gives one page", fcntl(p[0], F_SETPIPE_SZ, 1) == 4096);
  int f = open(D "/s", O_RDONLY);
  CHECK("F_GETPIPE_SZ on a file -> EBADF", fcntl(f, F_GETPIPE_SZ) == -1 && errno == EBADF);
  close(f);
  memset(buf, 'q', 4096);
  CHECK("a pipe of 4096 takes 4000 bytes", write(p[1], buf, 4000) == 4000);
  CHECK("a write of 200 (at most PIPE_BUF) with 96 bytes of room waits whole: EAGAIN", write(p[1], buf, 200) == -1 && errno == EAGAIN);
  CHECK("a write of 50 fits", write(p[1], buf, 50) == 50);
  CHECK("growing keeps what is queued and makes room", fcntl(p[1], F_SETPIPE_SZ, 65536) == 65536 && write(p[1], buf, 4096) == 4096);
  CHECK("shrinking below what is queued -> EBUSY", fcntl(p[0], F_SETPIPE_SZ, 4096) == -1 && errno == EBUSY);
  CHECK("everything queued comes out", read(p[0], buf, sizeof buf) == 8146);
  write(p[1], "keep", 4);
  CHECK("growing keeps what is queued", fcntl(p[1], F_SETPIPE_SZ, 1 << 20) == 1 << 20 && read(p[0], buf, 10) == 4 && !memcmp(buf, "keep", 4));
  close(p[0]); close(p[1]);
}

/* ---- socketpair, accept4, sendmmsg, recvmmsg ---- */
static void sockets(void) {
  int sv[2];
  char b[16];
  CHECK("socketpair: both ways", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && write(sv[0], "ping", 4) == 4 && read(sv[1], b, 16) == 4 && write(sv[1], "pong", 4) == 4 && read(sv[0], b, 16) == 4 && !memcmp(b, "pong", 4));
  int n;
  write(sv[0], "abc", 3);
  CHECK("FIONREAD on a socket", ioctl(sv[1], FIONREAD, &n) == 0 && n == 3);
  read(sv[1], b, 16);
  close(sv[0]);
  CHECK("socketpair: the other end closed -> end of file", read(sv[1], b, 16) == 0);
  close(sv[1]);
  CHECK("socketpair with SOCK_NONBLOCK and SOCK_CLOEXEC", socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sv) == 0 &&
        read(sv[0], b, 1) == -1 && errno == EAGAIN && fcntl(sv[1], F_GETFD) == FD_CLOEXEC);
  /* sendmmsg and recvmmsg */
  struct iovec iv[3] = {{"one", 3}, {"two", 3}, {"six", 3}};
  struct mmsghdr m[3];
  memset(m, 0, sizeof m);
  for (int i = 0; i < 3; i++) { m[i].msg_hdr.msg_iov = &iv[i]; m[i].msg_hdr.msg_iovlen = 1; }
  CHECK("sendmmsg sends three messages and sets each msg_len", sendmmsg(sv[0], m, 3, 0) == 3 && m[0].msg_len == 3 && m[2].msg_len == 3);
  char r1[4], r2[5];
  struct iovec ov[2] = {{r1, 4}, {r2, 5}};
  struct mmsghdr in[2];
  memset(in, 0, sizeof in);
  for (int i = 0; i < 2; i++) { in[i].msg_hdr.msg_iov = &ov[i]; in[i].msg_hdr.msg_iovlen = 1; }
  CHECK("recvmmsg fills two buffers from the stream", recvmmsg(sv[1], in, 2, 0, 0) == 2 && in[0].msg_len == 4 && in[1].msg_len == 5 && !memcmp(r1, "onet", 4) && !memcmp(r2, "wosix", 5));
  CHECK("recvmmsg on an empty socket with MSG_DONTWAIT -> EAGAIN", recvmmsg(sv[1], in, 2, MSG_DONTWAIT, 0) == -1 && errno == EAGAIN);
  close(sv[0]); close(sv[1]);
  CHECK("socketpair(AF_INET) -> EOPNOTSUPP; SOCK_DGRAM -> EINVAL (not built)",
        socketpair(AF_INET, SOCK_STREAM, 0, sv) == -1 && errno == EOPNOTSUPP && socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == -1 && errno == EINVAL);
  CHECK("socketpair with family 99 -> EAFNOSUPPORT; type 10 -> ESOCKTNOSUPPORT",
        socketpair(99, SOCK_STREAM, 0, sv) == -1 && errno == EAFNOSUPPORT && socketpair(AF_UNIX, 10, 0, sv) == -1 && errno == 94);
  socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
  close(sv[0]);
  struct pollfd rp = {sv[1], POLLIN | 0x2000, 0};
  CHECK("POLLRDHUP when the peer is gone", poll(&rp, 1, 0) == 1 && (rp.revents & 0x2000));
  close(sv[1]);
  CHECK("accept4 on a closed descriptor -> EBADF", accept4(200, 0, 0, 0) == -1 && errno == EBADF);
  /* accept4 */
  int l = socket(AF_UNIX, SOCK_STREAM, 0);
  struct { unsigned short fam; char path[108]; } a = {AF_UNIX, D "/sock"};
  unlink(D "/sock");
  bind(l, (struct sockaddr *)&a, sizeof a);
  listen(l, 4);
  int c = socket(AF_UNIX, SOCK_STREAM, 0);
  connect(c, (struct sockaddr *)&a, sizeof a);
  int s = accept4(l, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC);
  CHECK("accept4 with SOCK_NONBLOCK and SOCK_CLOEXEC", s >= 0 && (fcntl(s, F_GETFL) & O_NONBLOCK) && fcntl(s, F_GETFD) == FD_CLOEXEC && read(s, b, 1) == -1 && errno == EAGAIN);
  CHECK("accept4 with unknown flags -> EINVAL", accept4(l, 0, 0, 1) == -1 && errno == EINVAL);
  close(s); close(c); close(l);
}

/* ---- openat2 ---- */
static long oa2(int dfd, const char *p, unsigned long long flags, unsigned long long mode, unsigned long long res, unsigned size) {
  struct { struct open_how h; unsigned char pad[16]; } x;
  memset(&x, 0, sizeof x);
  x.h.flags = flags; x.h.mode = mode; x.h.resolve = res;
  long r = __syscall6(SYS_openat2, dfd, (long)p, (long)&x, size, 0, 0);
  if (r < 0) { errno = (int)-r; return -1; }
  return r;
}
static long oa2pad(int dfd, const char *p) { /* a bigger struct whose extra bytes are not zero */
  struct { struct open_how h; unsigned char pad[8]; } x;
  memset(&x, 0, sizeof x);
  x.pad[3] = 1;
  long r = __syscall6(SYS_openat2, dfd, (long)p, (long)&x, sizeof x, 0, 0);
  if (r < 0) { errno = (int)-r; return -1; }
  return r;
}
static void openat2s(void) {
  mkdir(D "/o", 0755); mkdir(D "/o/sub", 0755);
  put(D "/o/file", "f"); put(D "/outside", "x");
  symlink("file", D "/o/link");
  symlink("/tmp", D "/o/abs");
  int d = open(D "/o", O_RDONLY | O_DIRECTORY);
  long fd;
  CHECK("openat2 opens a file", (fd = oa2(d, "file", O_RDONLY, 0, 0, 24)) >= 0 && close(fd) == 0);
  CHECK("openat2 with a size below 24 -> EINVAL", oa2(d, "file", O_RDONLY, 0, 0, 16) == -1 && errno == EINVAL);
  CHECK("openat2 with a bigger struct, zero tail, works", (fd = oa2(d, "file", O_RDONLY, 0, 0, 40)) >= 0 && close(fd) == 0);
  CHECK("openat2 with a non-zero tail -> E2BIG", oa2pad(d, "file") == -1 && errno == E2BIG);
  CHECK("openat2 with an unknown flag -> EINVAL", oa2(d, "file", O_RDONLY | (1ull << 40), 0, 0, 24) == -1 && errno == EINVAL);
  CHECK("openat2 with a mode but no O_CREAT -> EINVAL", oa2(d, "file", O_RDONLY, 0644, 0, 24) == -1 && errno == EINVAL);
  CHECK("openat2 O_PATH with O_TRUNC -> EINVAL", oa2(d, "file", O_PATH | O_TRUNC, 0, 0, 24) == -1 && errno == EINVAL);
  CHECK("openat2 with unknown resolve bits -> EINVAL", oa2(d, "file", O_RDONLY, 0, 0x100, 24) == -1 && errno == EINVAL);
  CHECK("openat2 BENEATH and IN_ROOT together -> EINVAL", oa2(d, "file", O_RDONLY, 0, RESOLVE_BENEATH | RESOLVE_IN_ROOT, 24) == -1 && errno == EINVAL);
  CHECK("openat2 RESOLVE_CACHED with O_CREAT -> EAGAIN", oa2(d, "new", O_RDWR | O_CREAT, 0600, RESOLVE_CACHED, 24) == -1 && errno == EAGAIN);
  CHECK("openat2 O_CREAT applies the mode", (fd = oa2(d, "made", O_RDWR | O_CREAT, 0640, 0, 24)) >= 0 && close(fd) == 0);
  CHECK("openat2 RESOLVE_NO_SYMLINKS meets a link -> ELOOP", oa2(d, "link", O_RDONLY, 0, RESOLVE_NO_SYMLINKS, 24) == -1 && errno == ELOOP);
  CHECK("openat2 follows a link without it", (fd = oa2(d, "link", O_RDONLY, 0, 0, 24)) >= 0 && close(fd) == 0);
  CHECK("openat2 RESOLVE_BENEATH: sub/../file stays inside", (fd = oa2(d, "sub/../file", O_RDONLY, 0, RESOLVE_BENEATH, 24)) >= 0 && close(fd) == 0);
  CHECK("openat2 RESOLVE_BENEATH: ../outside -> EXDEV", oa2(d, "../outside", O_RDONLY, 0, RESOLVE_BENEATH, 24) == -1 && errno == EXDEV);
  CHECK("openat2 RESOLVE_BENEATH: an absolute path -> EXDEV", oa2(d, D "/o/file", O_RDONLY, 0, RESOLVE_BENEATH, 24) == -1 && errno == EXDEV);
  CHECK("openat2 RESOLVE_BENEATH: a link to an absolute path -> EXDEV", oa2(d, "abs", O_RDONLY | O_DIRECTORY, 0, RESOLVE_BENEATH, 24) == -1 && errno == EXDEV);
  CHECK("openat2 RESOLVE_IN_ROOT: /file is the directory's file", (fd = oa2(d, "/file", O_RDONLY, 0, RESOLVE_IN_ROOT, 24)) >= 0 && read(fd, buf, 4) == 1 && buf[0] == 'f' && close(fd) == 0);
  CHECK("openat2 RESOLVE_IN_ROOT: ../../file cannot climb out", (fd = oa2(d, "../../file", O_RDONLY, 0, RESOLVE_IN_ROOT, 24)) >= 0 && close(fd) == 0);
  int fd0 = open(D "/o/file", O_RDONLY);
  char mp[64];
  snprintf(mp, sizeof mp, "/proc/self/fd/%d", fd0);
  CHECK("openat2 RESOLVE_NO_MAGICLINKS on /proc/self/fd/N -> ELOOP", oa2(AT_FDCWD, mp, O_RDONLY, 0, RESOLVE_NO_MAGICLINKS, 24) == -1 && errno == ELOOP);
  CHECK("openat2 on /proc/self/fd/N without it works", (fd = oa2(AT_FDCWD, mp, O_RDONLY, 0, 0, 24)) >= 0 && close(fd) == 0);
  close(fd0);
  int root = open("/", O_RDONLY | O_DIRECTORY);
  CHECK("openat2 RESOLVE_NO_XDEV into /proc -> EXDEV", oa2(root, "proc/self/status", O_RDONLY, 0, RESOLVE_NO_XDEV, 24) == -1 && errno == EXDEV);
  CHECK("openat2 RESOLVE_NO_XDEV inside one file system works", (fd = oa2(root, "tmp/fiotest/o/file", O_RDONLY, 0, RESOLVE_NO_XDEV, 24)) >= 0 && close(fd) == 0);
  close(root); close(d);
}

/* ---- named FIFOs ---- */
static void fifos(void) {
  const char *F = D "/fifo";
  mkfifo(F, 0600);
  int r = open(F, O_RDONLY | O_NONBLOCK), w;
  struct pollfd pf = {r, POLLIN, 0};
  CHECK("a FIFO reader with no writer yet sees no hangup", r >= 0 && poll(&pf, 1, 0) == 0);
  CHECK("a non-blocking writer opens once there is a reader", (w = open(F, O_WRONLY | O_NONBLOCK)) >= 0);
  struct stat st;
  CHECK("fstat of an open FIFO says S_IFIFO", fstat(w, &st) == 0 && S_ISFIFO(st.st_mode));
  CHECK("bytes go through a FIFO", write(w, "fifo", 4) == 4 && read(r, buf, 16) == 4 && !memcmp(buf, "fifo", 4));
  CHECK("lseek and pread on a FIFO -> ESPIPE", lseek(r, 0, SEEK_SET) == -1 && errno == ESPIPE && pread(r, buf, 1, 0) == -1 && errno == ESPIPE);
  close(w);
  pf.revents = 0;
  CHECK("after the writer leaves: hangup, then end of file", poll(&pf, 1, 0) == 1 && (pf.revents & POLLHUP) && read(r, buf, 4) == 0);
  close(r);
  int rw = open(F, O_RDWR);
  CHECK("O_RDWR opens a FIFO without waiting", rw >= 0 && write(rw, "data", 4) == 4);
  close(rw);
  rw = open(F, O_RDWR | O_NONBLOCK);
  int n = -1;
  CHECK("unread bytes go when the last side closes", rw >= 0 && ioctl(rw, FIONREAD, &n) == 0 && n == 0);
  close(rw);
  /* the blocking handshake, with a child */
  pid_t c = spawn_c("fifo-w", F);
  usleep(50000);
  r = open(F, O_RDONLY);
  n = r >= 0 ? read(r, buf, 16) : -1;
  CHECK("a blocking writer waits for a reader; the reader then opens at once", r >= 0 && n == 2 && !memcmp(buf, "hi", 2) && wait_code(c) == 0);
  close(r);
  c = spawn_c("fifo-late-w", F);
  double t0 = now_ms();
  r = open(F, O_RDONLY);
  double waited = now_ms() - t0;
  n = r >= 0 ? read(r, buf, 16) : -1;
  CHECK("a blocking reader waits for a writer", r >= 0 && waited >= 40 && n == 4 && !memcmp(buf, "late", 4) && wait_code(c) == 0);
  close(r);
  c = spawn_c("fifo-eintr", F);
  usleep(150000);
  w = open(F, O_WRONLY | O_NONBLOCK);
  int e = errno;
  CHECK("a reader whose wait ended with EINTR is not counted: a non-blocking writer -> ENXIO", w == -1 && e == ENXIO && wait_code(c) == 0);
  if (w >= 0) close(w);
  /* a FIFO unlinked while open */
  rw = open(F, O_RDWR);
  unlink(F);
  CHECK("a FIFO unlinked while open still works, then goes", rw >= 0 && write(rw, "u", 1) == 1 && read(rw, buf, 1) == 1 && close(rw) == 0);
}

/* ---- pseudo-terminals ---- */
static void ptys(void) {
  int m = posix_openpt(O_RDWR | O_NOCTTY);
  char *name = m >= 0 ? ptsname(m) : 0;
  CHECK("posix_openpt, grantpt, unlockpt, ptsname", m >= 0 && grantpt(m) == 0 && unlockpt(m) == 0 && name && !strncmp(name, "/dev/pts/", 9));
  int s = name ? open(name, O_RDWR | O_NOCTTY) : -1;
  CHECK("the slave opens and is a terminal", s >= 0 && isatty(s) == 1);
  write(m, "ab\n", 3);
  int n = -1;
  CHECK("FIONREAD on the slave counts typed input", ioctl(s, FIONREAD, &n) == 0 && n == 3);
  read(s, buf, 16);
  struct termios2 t2;
  CHECK("TCGETS2 reports 38400 baud", ioctl(s, TCGETS2, &t2) == 0 && t2.c_ospeed == 38400 && (t2.c_lflag & ICANON));
  t2.c_lflag &= ~ECHO;
  struct termios t;
  CHECK("TCSETS2 sets the flags TCGETS reads", ioctl(s, TCSETS2, &t2) == 0 && tcgetattr(s, &t) == 0 && !(t.c_lflag & ECHO));
  int d = -1;
  CHECK("TIOCGETD is N_TTY", ioctl(s, TIOCGETD, &d) == 0 && d == 0);
  int peer = ioctl(m, TIOCGPTPEER, O_RDWR | O_NOCTTY);
  CHECK("TIOCGPTPEER opens the slave from the master", peer >= 0 && isatty(peer) == 1 && write(m, "x\n", 2) == 2 && read(peer, buf, 4) == 2);
  if (peer >= 0) close(peer);
  int one = 1;
  CHECK("TIOCSPTLCK locks the slave: open fails; unlocking lets it open",
        ioctl(m, TIOCSPTLCK, &one) == 0 && open(name, O_RDWR | O_NOCTTY) == -1 && unlockpt(m) == 0 && (peer = open(name, O_RDWR | O_NOCTTY)) >= 0);
  if (peer >= 0) close(peer);
  char nb[32];
  CHECK("ptsname_r with a short buffer -> ERANGE", ptsname_r(m, nb, 4) == ERANGE);
  int nul = open("/dev/null", O_RDONLY);
  CHECK("grantpt on something that is not a master -> EINVAL", grantpt(nul) == -1 && errno == EINVAL);
  close(nul); close(s); close(m);
}

/* ---- glob, nftw ---- */
static int nftw_count, nftw_links, nftw_cwd_ok;
static int cb(const char *p, const struct stat *st, int type, struct FTW *f) {
  (void)st;
  nftw_count++;
  if (type == FTW_SL) nftw_links++;
  (void)p; (void)f;
  return 0;
}
static int cb_chdir(const char *p, const struct stat *st, int type, struct FTW *f) {
  (void)st; (void)type;
  struct stat here;
  if (f->level > 0 && stat(p + f->base, &here) == 0) nftw_cwd_ok++; /* the name is found from the current directory */
  return 0;
}
static int cb_depth_first, cb_depth_seen_dir;
static int cb_depth(const char *p, const struct stat *st, int type, struct FTW *f) {
  (void)st; (void)p;
  if (type == FTW_DP && f->level == 0) cb_depth_first = cb_depth_seen_dir; /* the top comes last */
  if (type == FTW_F) cb_depth_seen_dir++;
  return 0;
}
static void walks(void) {
  mkdir(D "/g", 0755);
  put(D "/g/a.txt", ""); put(D "/g/c.txt", ""); put(D "/g/b.log", ""); put(D "/g/.h.txt", "");
  mkdir(D "/g/dir.txt", 0755);
  glob_t g;
  CHECK("glob *.txt: sorted, no hidden names, GLOB_MARK on the directory",
        glob(D "/g/*.txt", GLOB_MARK, 0, &g) == 0 && g.gl_pathc == 3 && !strcmp(g.gl_pathv[0], D "/g/a.txt") && !strcmp(g.gl_pathv[1], D "/g/c.txt") && !strcmp(g.gl_pathv[2], D "/g/dir.txt/") && !g.gl_pathv[3]);
  CHECK("glob GLOB_APPEND adds to the list", glob(D "/g/*.log", GLOB_APPEND, 0, &g) == 0 && g.gl_pathc == 4 && !strcmp(g.gl_pathv[3], D "/g/b.log"));
  globfree(&g);
  CHECK("glob with no match -> GLOB_NOMATCH; with GLOB_NOCHECK the pattern comes back",
        glob(D "/g/*.zzz", 0, 0, &g) == GLOB_NOMATCH && glob(D "/g/*.zzz", GLOB_NOCHECK, 0, &g) == 0 && g.gl_pathc == 1 && !strcmp(g.gl_pathv[0], D "/g/*.zzz"));
  globfree(&g);
  g.gl_offs = 2;
  CHECK("glob GLOB_DOOFFS leaves empty slots in front", glob(D "/g/a*", GLOB_DOOFFS, 0, &g) == 0 && !g.gl_pathv[0] && !g.gl_pathv[1] && !strcmp(g.gl_pathv[2], D "/g/a.txt"));
  globfree(&g);
  CHECK("glob across levels: */a.txt", glob(D "/*/a.txt", 0, 0, &g) == 0 && g.gl_pathc == 1);
  globfree(&g);
  mkdir(D "/t", 0755); mkdir(D "/t/x", 0755); mkdir(D "/t/x/y", 0755);
  put(D "/t/f1", ""); put(D "/t/x/f2", ""); put(D "/t/x/y/f3", "");
  symlink("f1", D "/t/ln");
  nftw_count = nftw_links = 0;
  CHECK("nftw visits every name; FTW_PHYS reports the link", nftw(D "/t", cb, 2, FTW_PHYS) == 0 && nftw_count == 7 && nftw_links == 1);
  cb_depth_first = -1; cb_depth_seen_dir = 0;
  CHECK("nftw FTW_DEPTH reports the top directory after its contents", nftw(D "/t", cb_depth, 8, FTW_DEPTH | FTW_PHYS) == 0 && cb_depth_first == 3);
  char before[256], after[256];
  getcwd(before, sizeof before);
  nftw_cwd_ok = 0;
  CHECK("nftw FTW_CHDIR runs the function inside each directory, and comes back",
        nftw(D "/t", cb_chdir, 8, FTW_CHDIR | FTW_PHYS) == 0 && nftw_cwd_ok == 6 && getcwd(after, sizeof after) && !strcmp(before, after));
  CHECK("nftw on a missing path -> -1", nftw(D "/nothing", cb, 4, 0) == -1);
}

/* ---- bytes per second: 8 MiB moved CH bytes per call, best of 15 runs and the cold first ---- */
#define BIG (8l << 20)
static long CH;
static char *big1, *big2;
static double best_ms(long (*fn)(void), int runs, double *first) {
  double best = 1e18;
  for (int i = 0; i < runs; i++) {
    double t0 = now_ms();
    if (fn() < 0) return -1;
    double t = now_ms() - t0;
    if (!i) *first = t;
    if (t < best) best = t;
  }
  return best;
}
static int bin_, bout;
static void bopen(void) { bin_ = open(D "/bench", O_RDONLY); bout = open(D "/bench.out", O_WRONLY | O_CREAT | O_TRUNC, 0644); }
static long bclose(long tot) { close(bin_); close(bout); return tot == BIG ? tot : -1; }
static __attribute__((noinline)) long copy_rw(void) { bopen(); long r, t = 0; while ((r = read(bin_, big1, CH)) > 0) t += write(bout, big1, r); return bclose(t); }
static __attribute__((noinline)) long copy_sendfile(void) { bopen(); long r, t = 0; while ((r = sendfile(bout, bin_, 0, CH)) > 0) t += r; return bclose(t); }
static __attribute__((noinline)) long copy_cfr(void) { bopen(); long r, t = 0; while ((r = copy_file_range(bin_, 0, bout, 0, CH, 0)) > 0) t += r; return bclose(t); }
static __attribute__((noinline)) long copy_cfr_shift(void) { /* the destination 100 bytes along: are aligned buffers the cost? */
  bopen(); long r, t = 0; loff_t o = 100; while ((r = copy_file_range(bin_, 0, bout, &o, CH, 0)) > 0) t += r; close(bin_); close(bout); return t == BIG ? t : -1;
}
static int bp[2];
static __attribute__((noinline)) long pipe_rw(void) { long t = 0; for (long i = 0; i < BIG; i += CH) { if (write(bp[1], big1, CH) != CH || read(bp[0], big2, CH) != CH) return -1; t += CH; } return t; }
static __attribute__((noinline)) long pipe_vmsplice(void) {
  long t = 0;
  for (long i = 0; i < BIG; i += CH) { struct iovec a = {big1, CH}, b = {big2, CH}; if (vmsplice(bp[1], &a, 1, 0) != CH || vmsplice(bp[0], &b, 1, 0) != CH) return -1; t += CH; }
  return t;
}
static __attribute__((noinline)) long fpf_rw(void) { bopen(); long r, t = 0; while ((r = read(bin_, big1, CH)) > 0) { write(bp[1], big1, r); read(bp[0], big2, r); write(bout, big2, r); t += r; } return bclose(t); }
static __attribute__((noinline)) long fpf_splice(void) { bopen(); long r, t = 0; while ((r = splice(bin_, 0, bp[1], 0, CH, 0)) > 0) { if (splice(bp[0], 0, bout, 0, r, 0) != r) return -1; t += r; } return bclose(t); }
static void bench(void) {
  make_big(D "/bench", BIG);
  big1 = malloc(1 << 20); big2 = malloc(1 << 20);
  memset(big1, 1, 1 << 20);
  pipe(bp);
  struct { const char *name; long (*fn)(void); } rows[] = {
    {"file copy, read + write", copy_rw}, {"file copy, sendfile", copy_sendfile}, {"file copy, copy_file_range", copy_cfr}, {"file copy, copy_file_range, dest +100 B", copy_cfr_shift},
    {"pipe, write + read", pipe_rw}, {"pipe, vmsplice in + out", pipe_vmsplice},
    {"file -> pipe -> file, read + write", fpf_rw}, {"file -> pipe -> file, splice", fpf_splice},
  };
  long sizes[] = {4096, 65536, 1 << 20};
  for (int z = 0; z < 3; z++) {
    CH = sizes[z];
    fcntl(bp[0], F_SETPIPE_SZ, CH > 65536 ? CH : 65536);
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
      double first = 0, best = best_ms(rows[i].fn, 15, &first);
      printf("bench: %7ld B per call  %-36s best %8.2f ms = %6.0f MB/s   first %8.2f ms\n", CH, rows[i].name, best, BIG / 1e3 / best, first);
    }
  }
  CH = 1 << 20;
  copy_cfr();
  CHECK("bench output intact", same_big(D "/bench.out", BIG));
}

int main(int argc, char **argv) {
  if (argc > 1 && !strncmp(argv[1], "child-", 6)) return child(argc, argv);
  mkdir("/tmp", 01777);
  mkdir(D, 0755);
  if (argc > 1 && !strcmp(argv[1], "bench")) { bench(); printf("fiotest: %d checks, %d failed\n", checks, fails); return fails ? 1 : 0; }
  copies();
  splices();
  selects();
  descriptors();
  pipes();
  sockets();
  openat2s();
  fifos();
  ptys();
  walks();
  printf("fiotest: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
