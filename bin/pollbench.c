// SPDX-License-Identifier: GPL-2.0-or-later
/* pollbench: the cost of waiting for readiness. Compares ppoll with epoll on the same
 * descriptors, and checks that the wake-up path (a pipe write and read) and the cheapest
 * call (getppid) did not get slower. Calls run in batches inside noinline functions called
 * many times; the best batch and the cold first batch are printed (docs/PERFORMANCE.md).
 * Uses raw system calls, so the same program runs on a kernel without epoll (those rows
 * then say "n/a").
 * Usage: pollbench [--quick]
 *        pollbench ctl          epoll_ctl ADD+DEL and MOD with 1, 16 and 56 descriptors watched
 *        pollbench wake-sig N   cost of one signal while N signalfd readers wait elsewhere
 *        pollbench wake-pid N   cost of one process exit while N pidfd readers wait elsewhere
 *        pollbench timer-spin   timerfd expirations while another process computes */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>
#include <sys/syscall.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <sys/pidfd.h>

#define BATCH __attribute__((noinline))
#ifndef SYS_epoll_create1
#define SYS_epoll_create1 20
#define SYS_epoll_ctl 21
#define SYS_epoll_pwait 22
#endif
struct ev { unsigned events; unsigned long long data; };
static volatile long sink;
static int pr[24], pw[24];      /* 24 pipes (a process has 64 descriptors): read ends are watched, write ends fill them */
static int epfd[3] = {-1, -1, -1}; /* epoll instances watching 1, 8 and 24 read ends */
static struct pollfd pfd[24];
static int ur, uw;              /* a pipe nothing watches */

static double now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }

BATCH static void b_getppid(long n) { for (long i = 0; i < n; i++) sink += getppid(); }
BATCH static void b_pipe(long n) { /* write one byte, read it back: one wake-up each way */
  char c = 'x';
  for (long i = 0; i < n; i++) { sink += write(uw, &c, 1); sink += read(ur, &c, 1); }
}
BATCH static void b_pipe_watched(long n) { /* the same on a pipe three epoll instances watch */
  char c = 'x';
  for (long i = 0; i < n; i++) { sink += write(pw[0], &c, 1); sink += read(pr[0], &c, 1); }
}
static int nfds;
BATCH static void b_ppoll_idle(long n) { /* nothing ready, timeout 0 */
  struct timespec z = {0, 0};
  for (long i = 0; i < n; i++) sink += __syscall4(SYS_ppoll, pfd, nfds, &z, 0);
}
static int which;
BATCH static void b_epoll_idle(long n) {
  struct ev e[8];
  for (long i = 0; i < n; i++) sink += __syscall6(SYS_epoll_pwait, epfd[which], (long)e, 8, 0, 0, 0);
}
BATCH static void b_ppoll_one(long n) { /* the last descriptor ready */
  struct timespec z = {0, 0};
  for (long i = 0; i < n; i++) sink += __syscall4(SYS_ppoll, pfd, nfds, &z, 0);
}
BATCH static void b_epoll_one(long n) {
  struct ev e[8];
  for (long i = 0; i < n; i++) sink += __syscall6(SYS_epoll_pwait, epfd[which], (long)e, 8, 0, 0, 0);
}

static int quick;
static void run(const char *name, void (*fn)(long)) {
  long n = 64;
  double first = -1, best = 1e30;
  /* grow the batch until it lasts 2 ms */
  for (;;) { double t = now_ns(); fn(n); t = now_ns() - t; if (first < 0) first = t / n; if (t > 2e6 || n > (1 << 24)) break; n *= 2; }
  int rounds = quick ? 5 : 30;
  for (int r = 0; r < rounds; r++) { double t = now_ns(); fn(n); t = (now_ns() - t) / n; if (t < best) best = t; }
  printf("%-28s best %9.1f ns   cold %9.1f ns\n", name, best, first);
}


/* ---- epoll_ctl: the item lookup is a list per instance ---- */
static int ctl_ep, ctl_fd, ctl_mod;
BATCH static void b_ctl_adddel(long n) {
  struct epoll_event e = {EPOLLIN, {0}};
  for (long i = 0; i < n; i++) { sink += epoll_ctl(ctl_ep, EPOLL_CTL_ADD, ctl_fd, &e); sink += epoll_ctl(ctl_ep, EPOLL_CTL_DEL, ctl_fd, NULL); }
}
BATCH static void b_ctl_mod(long n) {
  struct epoll_event e = {EPOLLIN, {0}};
  for (long i = 0; i < n; i++) { e.data.u64 = i; sink += epoll_ctl(ctl_ep, EPOLL_CTL_MOD, ctl_mod, &e); }
}
static int ctl_main(void) {
  int p[2];
  if (pipe(p)) return 1;
  int fds[60], nf = 0;
  for (int i = 0; i < 57; i++) { int d = dup(p[0]); if (d < 0) break; fds[nf++] = d; }
  int sizes[3] = {1, 16, 56};
  char name[64];
  for (int k = 0; k < 3; k++) {
    if (sizes[k] > nf) break;
    ctl_ep = epoll_create1(0);
    struct epoll_event e = {EPOLLIN, {0}};
    for (int i = 0; i < sizes[k] - 1; i++) epoll_ctl(ctl_ep, EPOLL_CTL_ADD, fds[i], &e);
    ctl_fd = fds[nf - 1]; /* added last: the lookup walks every other item first (ADD checks for EEXIST) */
    snprintf(name, sizeof name, "ctl ADD+DEL, %d watched", sizes[k]); run(name, b_ctl_adddel);
    ctl_mod = fds[0]; /* added first: at the end of the list */
    if (sizes[k] == 1) { epoll_ctl(ctl_ep, EPOLL_CTL_ADD, fds[0], &e); }
    snprintf(name, sizeof name, "ctl MOD, %d watched", sizes[k]); run(name, b_ctl_mod);
    close(ctl_ep);
  }
  return 0;
}

/* ---- wake-ups: N readers wait; the parent makes K events that are not for them ---- */
static double cpu_ns(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
static int reader_child(int kind, int target) { /* wait on a signalfd or a pidfd and on stdin; report CPU time at the end */
  int ep = epoll_create1(0), fd;
  if (kind == 0) { sigset_t m; sigemptyset(&m); sigaddset(&m, SIGUSR2); sigprocmask(SIG_BLOCK, &m, NULL); fd = signalfd(-1, &m, 0); }
  else fd = pidfd_open(target, 0);
  if (ep < 0 || fd < 0) return 2;
  struct epoll_event e = {EPOLLIN, {.u64 = 1}};
  epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
  e.data.u64 = 0;
  epoll_ctl(ep, EPOLL_CTL_ADD, 0, &e);
  for (;;) {
    struct epoll_event got;
    if (epoll_wait(ep, &got, 1, -1) == 1 && got.data.u64 == 0) break;
  }
  printf("%.0f\n", cpu_ns());
  return 0;
}
static int wake_main(int kind, int nreaders) {
  int in[2], out[2];
  pipe(in); pipe(out);
  sigset_t m; sigemptyset(&m); sigaddset(&m, SIGUSR2); sigprocmask(SIG_BLOCK, &m, NULL);
  char *sl[] = {"/bin/pollbench", "child-sleep", NULL};
  int sleeper = kind ? spawn("/bin/pollbench", sl, NULL, NULL) : 0;
  char tgt[16]; snprintf(tgt, sizeof tgt, "%d", sleeper);
  int pids[40];
  for (int i = 0; i < nreaders; i++) {
    char *av[] = {"/bin/pollbench", kind ? "child-pfd" : "child-sfd", tgt, NULL};
    int map[3] = {in[0], out[1], 2};
    pids[i] = spawn("/bin/pollbench", av, NULL, map);
  }
  close(in[0]); close(out[1]);
  usleep(100000); /* let them all block */
  int K = kind ? 200 : 1000;
  double t0 = now_ns();
  for (int i = 0; i < K; i++) {
    if (kind == 0) { kill(getpid(), SIGUSR2); usleep(100); } /* blocked here; usleep lets the woken readers run */
    else { char *tv[] = {"/bin/pollbench", "child-exit", NULL}; int st, c = spawn("/bin/pollbench", tv, NULL, NULL); waitpid(c, &st, 0); }
  }
  double wall = (now_ns() - t0) / K;
  write(in[1], "x", 1); /* every reader's stdin: they report and exit */
  double cpu = 0;
  FILE *f = fdopen(out[0], "r");
  for (int i = 0; i < nreaders; i++) { double c = 0; if (fscanf(f, "%lf", &c) == 1) cpu += c; }
  for (int i = 0; i < nreaders; i++) { int st; waitpid(pids[i], &st, 0); }
  if (sleeper) { kill(sleeper, SIGKILL); int st; waitpid(sleeper, &st, 0); }
  printf("%s, %2d readers waiting: %9.0f ns of wall clock per event, readers' CPU %7.0f ns per event\n",
         kind ? "pidfd (spawn+exit+wait)" : "signalfd (kill+usleep 100)", nreaders, wall, cpu / K);
  return 0;
}

/* ---- timerfd against a process that computes (and makes a system call now and then) ---- */
static int timer_main(void) {
  char *av[] = {"/bin/pollbench", "child-spin", NULL};
  int spinner = spawn("/bin/pollbench", av, NULL, NULL);
  usleep(20000);
  int t = timerfd_create(CLOCK_MONOTONIC, 0);
  struct itimerspec it = {{0, 20000000}, {0, 20000000}};
  timerfd_settime(t, 0, &it, NULL);
  double last = now_ns(), worst = 0, sum = 0;
  unsigned long long ticks, total = 0;
  for (int i = 0; i < 25; i++) {
    read(t, &ticks, 8);
    double now = now_ns(), d = (now - last) / 1e6;
    last = now; total += ticks; sum += d;
    if (d > worst) worst = d;
  }
  printf("timerfd 20 ms, blocking read, a process spinning: 25 reads in %.0f ms, %llu expirations, longest gap %.1f ms\n", sum, total, worst);
  int ep = epoll_create1(0);
  struct epoll_event e = {EPOLLIN, {0}}, got;
  epoll_ctl(ep, EPOLL_CTL_ADD, t, &e);
  read(t, &ticks, 8);
  last = now_ns(); worst = sum = 0; total = 0;
  for (int i = 0; i < 10; i++) {
    epoll_wait(ep, &got, 1, 30000);
    read(t, &ticks, 8);
    double now = now_ns(), d = (now - last) / 1e6;
    last = now; total += ticks; sum += d;
    if (d > worst) worst = d;
  }
  kill(spinner, SIGKILL); int st; waitpid(spinner, &st, 0);
  printf("timerfd 20 ms, through epoll_wait, a process spinning: 10 waits in %.0f ms, %llu expirations, longest gap %.1f ms\n", sum, total, worst);
  return 0;
}
int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "child-sfd")) return reader_child(0, 0);
  if (argc > 2 && !strcmp(argv[1], "child-pfd")) return reader_child(1, atoi(argv[2]));
  if (argc > 1 && !strcmp(argv[1], "child-sleep")) { sleep(1000); return 0; }
  if (argc > 1 && !strcmp(argv[1], "child-exit")) return 0;
  if (argc > 1 && !strcmp(argv[1], "child-spin")) { for (;;) sink += getppid(); }
  if (argc > 1 && !strcmp(argv[1], "ctl")) return ctl_main();
  if (argc > 2 && !strcmp(argv[1], "wake-sig")) return wake_main(0, atoi(argv[2]));
  if (argc > 2 && !strcmp(argv[1], "wake-pid")) return wake_main(1, atoi(argv[2]));
  if (argc > 1 && !strcmp(argv[1], "timer-spin")) return timer_main();
  quick = argc > 1 && !strcmp(argv[1], "--quick");
  for (int i = 0; i < 24; i++) {
    int p[2];
    if (pipe(p)) { printf("pipe failed\n"); return 1; }
    pr[i] = p[0]; pw[i] = p[1];
    pfd[i].fd = p[0]; pfd[i].events = POLLIN;
  }
  { int p[2]; if (pipe(p)) return 1; ur = p[0]; uw = p[1]; }
  int sizes[3] = {1, 8, 24};
  for (int k = 0; k < 3; k++) {
    epfd[k] = __syscall1(SYS_epoll_create1, 0);
    if (epfd[k] < 0) break;
    for (int i = 0; i < sizes[k]; i++) {
      struct ev e = {POLLIN, (unsigned)i};
      __syscall4(SYS_epoll_ctl, epfd[k], 1 /* EPOLL_CTL_ADD */, pr[i], &e);
    }
  }
  run("getppid", b_getppid);
  run("pipe write+read 1 byte", b_pipe);
  if (epfd[0] >= 0) run("same, pipe watched by epoll", b_pipe_watched);
  char name[64];
  for (int k = 0; k < 3; k++) {
    nfds = sizes[k]; which = k;
    snprintf(name, sizeof name, "ppoll %d idle", nfds); run(name, b_ppoll_idle);
    if (epfd[k] >= 0) { snprintf(name, sizeof name, "epoll %d idle", nfds); run(name, b_epoll_idle); }
    else printf("%-28s n/a\n", "epoll idle");
  }
  for (int k = 0; k < 3; k++) {
    nfds = sizes[k]; which = k;
    char c = 'r';
    write(pw[nfds - 1], &c, 1); /* the last watched pipe has a byte */
    snprintf(name, sizeof name, "ppoll %d, 1 ready", nfds); run(name, b_ppoll_one);
    if (epfd[k] >= 0) { snprintf(name, sizeof name, "epoll %d, 1 ready", nfds); run(name, b_epoll_one); }
    else printf("%-28s n/a\n", "epoll 1 ready");
    read(pr[nfds - 1], &c, 1);
  }
  return 0;
}
