// SPDX-License-Identifier: GPL-2.0-or-later
/* Signal tests: queued real-time signals, siginfo, sigtimedwait, sigqueue, sigaltstack.
 * Run as: node tools/run.mjs --init=/bin/sigtest. Children are "sigtest child-NAME ...". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <stddef.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <sys/sysinfo.h>

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)
static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }

static sigset_t one(int sig) { sigset_t s; sigemptyset(&s); sigaddset(&s, sig); return s; }
static void block(int sig) { sigset_t s = one(sig); sigprocmask(SIG_BLOCK, &s, 0); }
static void unblock(int sig) { sigset_t s = one(sig); sigprocmask(SIG_UNBLOCK, &s, 0); }
static int take(int sig, siginfo_t *si) { /* a pending sig, without waiting; -1 EAGAIN if none */
  sigset_t s = one(sig);
  struct timespec zero = {0, 0};
  return sigtimedwait(&s, si, &zero);
}
static int drain(int sig) { int n = 0; siginfo_t si; while (take(sig, &si) == sig) n++; return n; }
static int queue_val(pid_t pid, int sig, int v) { union sigval u; u.sival_int = v; return sigqueue(pid, sig, u); }

/* a log of handler runs: signal and value */
static volatile int log_sig[16], log_val[16], log_code[16], log_pid[16], log_uid[16], nlog;
static void on_info(int sig, siginfo_t *si, void *ctx) {
  (void)ctx;
  if (nlog < 16) { log_sig[nlog] = sig; log_val[nlog] = si->si_value.sival_int; log_code[nlog] = si->si_code; log_pid[nlog] = si->si_pid; log_uid[nlog] = si->si_uid; }
  nlog++;
}
static volatile int hits[65];
static volatile int long_mode; /* 1: busy-wait 100 ms reading the clock; 2: compute without system calls */
static volatile unsigned long long spin_sink;
static void on_long(int s) {
  (void)s;
  if (long_mode == 1) { double t = now_ms(); while (now_ms() - t < 100) {} }
  else { unsigned long long x = 1; for (long i = 0; i < 200000000; i++) x = x * 6364136223846793005ull + 1; spin_sink = x; }
  hits[s]++;
}
static void on_sig(int s) { hits[s]++; }
static void install(int sig, void (*h)(int)) { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = h; sigaction(sig, &sa, 0); }
static void install_info(int sig) { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_info; sa.sa_flags = SA_SIGINFO; sigaction(sig, &sa, 0); }

/* sigaltstack: where the handler's C stack was */
static char altmem[16384] __attribute__((aligned(16)));
static volatile unsigned handler_local_at;
static volatile int handler_flags, handler_eperm;
static void on_alt(int s) {
  volatile char here = 0;
  (void)s;
  handler_local_at = (unsigned)(unsigned long)&here;
  stack_t o;
  sigaltstack(0, &o);
  handler_flags = o.ss_flags;
  stack_t n = {altmem, 0, sizeof altmem};
  handler_eperm = sigaltstack(&n, 0) == -1 && errno == EPERM;
}
static int in_alt(unsigned a) { return a >= (unsigned)(unsigned long)altmem && a < (unsigned)(unsigned long)altmem + sizeof altmem; }

static pid_t spawn_c(const char *mode, const char *a1, const char *a2) {
  char name[40];
  snprintf(name, sizeof name, "child-%s", mode);
  char *av[] = {"sigtest", name, (char *)a1, (char *)a2, 0};
  return spawn("/bin/sigtest", av, 0, 0);
}
static int wait_st(pid_t p) { int st = -1; return waitpid(p, &st, 0) == p ? st : -1; }
int procs_alive_60(void);

static int child(int argc, char **argv) {
  const char *m = argv[1] + 6;
  if (!strcmp(m, "queue") && argc > 3) { /* sigqueue(pid, sig) with value 77 after 20 ms */
    usleep(20000);
    return queue_val(atoi(argv[2]), atoi(argv[3]), 77) ? 1 : 0;
  }
  if (!strcmp(m, "kill") && argc > 3) { usleep(20000); return kill(atoi(argv[2]), atoi(argv[3])) ? 1 : 0; }
  if (!strcmp(m, "exit7")) return 7;
  if (!strcmp(m, "fill")) { /* fill this user's real-time quota, then exit with it full */
    block(SIGRTMIN);
    int n = 0;
    while (queue_val(getpid(), SIGRTMIN, n) == 0 && n < 100000) n++;
    return n == SIGQ_USER ? 0 : 1;
  }
  if (!strcmp(m, "fillhold")) { /* as uid 1000: fill that user's quota, say so on fd 1, hold it until fd 0 closes */
    if (setresgid(1000, 1000, 1000) || setresuid(1000, 1000, 1000)) { write(1, "u", 1); return 1; }
    block(SIGRTMIN);
    int n = 0;
    while (queue_val(getpid(), SIGRTMIN, n) == 0 && n < 100000) n++;
    write(1, n == SIGQ_USER ? "y" : "n", 1);
    char c;
    read(0, &c, 1);
    return 0;
  }
  if (!strcmp(m, "rtdefault")) { usleep(200000); return 3; } /* killed by a real-time signal first */
  if (!strcmp(m, "rawperm") && argc > 2) { /* claim SI_USER towards another process */
    siginfo_t si; memset(&si, 0, sizeof si);
    si.si_signo = SIGUSR1; si.si_code = SI_USER;
    long r = __syscall3(SYS_rt_sigqueueinfo, atoi(argv[2]), SIGUSR1, &si);
    return r == -EPERM ? 0 : 1;
  }
  if (!strcmp(m, "altexec")) { /* after exec: no alternate stack */
    stack_t o;
    return sigaltstack(0, &o) == 0 && o.ss_flags == SS_DISABLE ? 0 : 1;
  }
  if (!strcmp(m, "altset")) {
    stack_t n = {altmem, 0, sizeof altmem};
    sigaltstack(&n, 0);
    char *av[] = {"sigtest", "child-altexec", 0};
    execve("/bin/sigtest", av, 0);
    return 2;
  }
  return 99;
}

static void layout_checks(void) {
  CHECK("siginfo_t is Linux's 128 bytes, si_pid at 12, si_uid at 16, si_value and si_status at 20",
        sizeof(siginfo_t) == 128 && offsetof(siginfo_t, si_pid) == 12 && offsetof(siginfo_t, si_uid) == 16 &&
        offsetof(siginfo_t, si_value) == 20 && offsetof(siginfo_t, si_status) == 20 && offsetof(siginfo_t, si_addr) == 12);
  CHECK("stack_t is Linux's: ss_sp, ss_flags, ss_size", sizeof(stack_t) == 12 && offsetof(stack_t, ss_size) == 8);
  CHECK("SIGRTMIN..SIGRTMAX is 34..64", SIGRTMIN == 34 && SIGRTMAX == 64);
}

static void queue_checks(void) {
  siginfo_t si;
  pid_t me = getpid();
  block(SIGRTMIN); block(SIGRTMIN + 1);
  queue_val(me, SIGRTMIN + 1, 9);
  queue_val(me, SIGRTMIN, 1); queue_val(me, SIGRTMIN, 2); queue_val(me, SIGRTMIN, 3);
  sigset_t pend; sigpending(&pend);
  CHECK("queued real-time signals show in sigpending", sigismember(&pend, SIGRTMIN) == 1 && sigismember(&pend, SIGRTMIN + 1) == 1);
  sigset_t both; sigemptyset(&both); sigaddset(&both, SIGRTMIN); sigaddset(&both, SIGRTMIN + 1);
  struct timespec zero = {0, 0};
  int got[4], val[4], ok = 1;
  for (int i = 0; i < 4; i++) { got[i] = sigtimedwait(&both, &si, &zero); val[i] = si.si_value.sival_int; if (si.si_code != SI_QUEUE || si.si_pid != me || si.si_uid != getuid()) ok = 0; }
  CHECK("real-time signals queue: every one arrives, lowest number first, in order of sending",
        got[0] == SIGRTMIN && val[0] == 1 && got[1] == SIGRTMIN && val[1] == 2 && got[2] == SIGRTMIN && val[2] == 3 && got[3] == SIGRTMIN + 1 && val[3] == 9);
  CHECK("... each with si_code SI_QUEUE, the sender's pid and uid", ok);
  sigpending(&pend);
  CHECK("... and nothing is left pending", sigismember(&pend, SIGRTMIN) == 0 && sigismember(&pend, SIGRTMIN + 1) == 0);
  CHECK("sigtimedwait with nothing pending and a zero timeout: EAGAIN", take(SIGRTMIN, &si) == -1 && errno == EAGAIN);

  block(SIGUSR1);
  kill(me, SIGUSR1); kill(me, SIGUSR1);
  int a = take(SIGUSR1, &si), b = take(SIGUSR1, &si);
  CHECK("standard signals do not queue: two kills, one pending", a == SIGUSR1 && b == -1);
  unblock(SIGUSR1);

  /* handlers: order and siginfo */
  install_info(SIGRTMIN); install_info(SIGRTMIN + 2);
  nlog = 0;
  block(SIGRTMIN + 2);
  queue_val(me, SIGRTMIN + 2, 30); queue_val(me, SIGRTMIN, 10); queue_val(me, SIGRTMIN, 11);
  sigset_t un; sigemptyset(&un); sigaddset(&un, SIGRTMIN); sigaddset(&un, SIGRTMIN + 2);
  sigprocmask(SIG_UNBLOCK, &un, 0);
  CHECK("unblocked, the handlers run once per queued signal, lowest first, with si_value",
        nlog == 3 && log_sig[0] == SIGRTMIN && log_val[0] == 10 && log_sig[1] == SIGRTMIN && log_val[1] == 11 && log_sig[2] == SIGRTMIN + 2 && log_val[2] == 30);
  nlog = 0;
  queue_val(me, SIGRTMIN, 5);
  CHECK("sigqueue to oneself: the handler runs before sigqueue returns", nlog == 1 && log_val[0] == 5 && log_code[0] == SI_QUEUE);
  nlog = 0;
  install_info(SIGUSR2);
  kill(me, SIGUSR2);
  CHECK("SA_SIGINFO handler after kill: SI_USER, the sender's pid and real uid", nlog == 1 && log_code[0] == SI_USER && log_pid[0] == me && log_uid[0] == (int)getuid());
  install(SIGUSR2, SIG_DFL); install(SIGRTMIN, SIG_DFL); install(SIGRTMIN + 2, SIG_DFL);
  block(SIGRTMIN);

  /* limits: per user (the receiver's real uid), and entries are given back */
  int n = 0;
  while (queue_val(me, SIGRTMIN, n) == 0 && n < 100000) n++;
  int e = errno;
  CHECK("a user may have SIGQ_USER real-time signals queued, then sigqueue fails with EAGAIN", n == SIGQ_USER && e == EAGAIN);
  CHECK("... while kill of a real-time signal still succeeds", kill(me, SIGRTMIN) == 0);
  CHECK("... and draining gives back exactly the queued ones", drain(SIGRTMIN) == SIGQ_USER);
  n = 0;
  while (queue_val(me, SIGRTMIN, n) == 0 && n < 100000) n++;
  CHECK("after draining the quota is usable again", n == SIGQ_USER && drain(SIGRTMIN) == SIGQ_USER);
  int okc = 1;
  for (int i = 0; i < 6; i++) { int st = wait_st(spawn_c("fill", 0, 0)); if (!WIFEXITED(st) || WEXITSTATUS(st)) okc = 0; }
  n = 0;
  while (queue_val(me, SIGRTMIN, n) == 0 && n < 100000) n++;
  CHECK("six processes in turn exit holding the user's whole quota: it comes back every time", okc && n == SIGQ_USER);
  drain(SIGRTMIN);
  {
    int in[2], out[2];
    pipe2(in, O_CLOEXEC); pipe2(out, O_CLOEXEC); /* or the child holds a write end of its own fd 0 */
    char *av[] = {"sigtest", "child-fillhold", 0};
    int map[3] = {in[0], out[1], -1};
    pid_t c = spawn("/bin/sigtest", av, 0, map);
    close(in[0]); close(out[1]);
    char got = 0;
    read(out[0], &got, 1);
    n = 0;
    while (queue_val(me, SIGRTMIN, n) == 0 && n < 100000) n++;
    drain(SIGRTMIN);
    close(in[1]);
    int st = wait_st(c);
    close(out[0]);
    CHECK("while a process of uid 1000 holds that user's whole quota, root still has all of its own", got == 'y' && n == SIGQ_USER && WIFEXITED(st));
  }
  for (int i = 0; i < 5; i++) queue_val(me, SIGRTMIN, i);
  install(SIGRTMIN, SIG_IGN);
  sigpending(&pend);
  int ignored_gone = sigismember(&pend, SIGRTMIN) == 0;
  install(SIGRTMIN, SIG_DFL);
  n = 0;
  while (queue_val(me, SIGRTMIN, n) == 0 && n < 100000) n++;
  CHECK("SIG_IGN drops queued real-time signals and frees their entries", ignored_gone && n == SIGQ_USER);
  drain(SIGRTMIN);
  unblock(SIGRTMIN); unblock(SIGRTMIN + 1);

  /* permissions and arguments */
  int st = wait_st(spawn_c("rawperm", "1", 0));
  CHECK("rt_sigqueueinfo with a kernel si_code to another process: EPERM", WIFEXITED(st) && WEXITSTATUS(st) == 0);
  memset(&si, 0, sizeof si); si.si_code = SI_QUEUE;
  CHECK("rt_sigqueueinfo to a pid that does not exist: ESRCH", __syscall3(SYS_rt_sigqueueinfo, 60, SIGUSR1, &si) == -ESRCH || procs_alive_60());
  CHECK("rt_tgsigqueueinfo with tid != tgid: ESRCH; tgid 0: EINVAL",
        __syscall4(SYS_rt_tgsigqueueinfo, me, me + 1, SIGUSR1, &si) == -ESRCH && __syscall4(SYS_rt_tgsigqueueinfo, 0, me, SIGUSR1, &si) == -EINVAL);
  memset(&si, 0, sizeof si); si.si_code = SI_USER;
  CHECK("rt_sigqueueinfo with a kernel si_code to a pid that does not exist: EPERM before ESRCH (as Linux)", __syscall3(SYS_rt_sigqueueinfo, 63, SIGUSR1, &si) == -EPERM);
  nlog = 0;
  install_info(SIGUSR2);
  long tg = __syscall3(SYS_tgkill, me, me, SIGUSR2);
  getppid(); /* a raw call does not run handlers itself: the next call does */
  CHECK("tgkill: the handler sees si_code SI_TKILL and the sender", tg == 0 && nlog == 1 && log_code[0] == SI_TKILL && log_pid[0] == me);
  install(SIGUSR2, SIG_DFL);
  nlog = 0;
  install_info(SIGUSR2);
  long tk = __syscall2(SYS_tkill, me, SIGUSR2);
  getppid();
  CHECK("tkill (one thread per process): the handler sees SI_TKILL and the sender", tk == 0 && nlog == 1 && log_code[0] == SI_TKILL && log_pid[0] == me);
  install(SIGUSR2, SIG_DFL);
  CHECK("gettid (one thread per process) is the pid", __syscall0(SYS_gettid) == me);
  CHECK("tkill with tid 0: EINVAL; to a pid that does not exist: ESRCH", __syscall2(SYS_tkill, 0, SIGUSR2) == -EINVAL && (__syscall2(SYS_tkill, 63, SIGUSR2) == -ESRCH || procs_alive_60()));
  CHECK("tgkill with tid != tgid: ESRCH; with tgid 0: EINVAL", __syscall3(SYS_tgkill, me, me + 1, SIGUSR2) == -ESRCH && __syscall3(SYS_tgkill, 0, me, SIGUSR2) == -EINVAL);
  {
    block(SIGUSR2); kill(me, SIGUSR2);
    unsigned w[3] = {0, 0xdeadbeef, 0};
    long r4 = __syscall2(SYS_rt_sigpending, w, 4), r9 = __syscall2(SYS_rt_sigpending, w + 1, 9);
    CHECK("rt_sigpending: a size of 4 is accepted and writes 4 bytes, 9 is EINVAL (as Linux)", r4 == 0 && (w[0] & (1u << (SIGUSR2 - 1))) && w[1] == 0xdeadbeef && r9 == -EINVAL);
    drain(SIGUSR2); unblock(SIGUSR2);
  }
  CHECK("rt_sigreturn has no meaning here: ENOSYS", __syscall0(SYS_rt_sigreturn) == -ENOSYS);
  CHECK("strsignal names the real-time signals as glibc does", !strcmp(strsignal(SIGRTMIN), "Real-time signal 2") && !strcmp(strsignal(64), "Real-time signal 32"));
  block(SIGUSR1);
  memset(&si, 0, sizeof si); si.si_code = SI_QUEUE;
  si.si_value.sival_int = 4;
  long r = __syscall4(SYS_rt_tgsigqueueinfo, me, me, SIGUSR1, &si);
  int g = take(SIGUSR1, &si);
  CHECK("rt_tgsigqueueinfo to oneself delivers with the given siginfo", r == 0 && g == SIGUSR1 && si.si_value.sival_int == 4 && si.si_code == SI_QUEUE);
  unblock(SIGUSR1);
  sigset_t s1 = one(SIGUSR1);
  struct timespec bad = {0, 1000000000};
  CHECK("rt_sigtimedwait: a sigset size other than 8 is EINVAL, a bad timespec is EINVAL",
        __syscall4(SYS_rt_sigtimedwait, &s1, 0, 0, 4) == -EINVAL && sigtimedwait(&s1, 0, &bad) == -1 && errno == EINVAL);
}
/* is pid 60 in use? (then the ESRCH check above proves nothing, but must not fail) */
int procs_alive_60(void) { return kill(60, 0) == 0; }

static void wait_checks(void) {
  siginfo_t si;
  pid_t me = getpid();
  char mes[16], num[16];
  snprintf(mes, sizeof mes, "%d", me);

  sigset_t s = one(SIGUSR1);
  struct timespec ts = {0, 30000000};
  double t0 = now_ms();
  int r = sigtimedwait(&s, &si, &ts);
  double dt = now_ms() - t0;
  CHECK("sigtimedwait 30 ms with nothing coming: EAGAIN, not early", r == -1 && errno == EAGAIN && dt >= 25);

  block(SIGUSR2);
  snprintf(num, sizeof num, "%d", SIGUSR2);
  pid_t c = spawn_c("queue", mes, num);
  s = one(SIGUSR2);
  r = sigwaitinfo(&s, &si);
  int st = wait_st(c);
  CHECK("sigwaitinfo sleeps until another process's sigqueue: pid, SI_QUEUE and the value",
        r == SIGUSR2 && si.si_pid == c && si.si_code == SI_QUEUE && si.si_value.sival_int == 77 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
  unblock(SIGUSR2);

  install(SIGUSR1, on_sig);
  hits[SIGUSR1] = 0;
  snprintf(num, sizeof num, "%d", SIGUSR1);
  c = spawn_c("kill", mes, num);
  s = one(SIGUSR1);
  r = sigwaitinfo(&s, &si);
  wait_st(c);
  CHECK("sigwaitinfo takes a signal with a handler that is not blocked; the handler does not run", r == SIGUSR1 && hits[SIGUSR1] == 0 && si.si_pid == c);

  c = spawn_c("kill", mes, num);
  s = one(SIGUSR2);
  r = sigwaitinfo(&s, &si);
  int e = errno;
  wait_st(c);
  CHECK("a handler of another signal ends sigwaitinfo with EINTR", r == -1 && e == EINTR && hits[SIGUSR1] == 1);
  hits[SIGUSR1] = 0;
  kill(me, SIGUSR1);
  CHECK("... and afterwards that handler runs as before", hits[SIGUSR1] == 1);
  install(SIGUSR1, SIG_DFL);

  block(SIGUSR2);
  kill(me, SIGUSR2);
  int sig = 0;
  r = sigwait(&s, &sig);
  CHECK("sigwait returns 0 and the signal number", r == 0 && sig == SIGUSR2);
  unblock(SIGUSR2);

  block(SIGCHLD);
  c = spawn_c("exit7", 0, 0);
  s = one(SIGCHLD);
  r = sigwaitinfo(&s, &si);
  st = wait_st(c);
  CHECK("a blocked SIGCHLD with the default action stays pending: sigwaitinfo gets CLD_EXITED, pid, status",
        r == SIGCHLD && si.si_code == CLD_EXITED && si.si_pid == c && si.si_status == 7 && WEXITSTATUS(st) == 7);
  unblock(SIGCHLD);

  install(SIGUSR1, SIG_IGN);
  block(SIGUSR1);
  kill(me, SIGUSR1);
  sigset_t pend; sigpending(&pend);
  int was = sigismember(&pend, SIGUSR1);
  unblock(SIGUSR1);
  sigpending(&pend);
  CHECK("an ignored signal sent while blocked stays pending; unblocking drops it", was == 1 && sigismember(&pend, SIGUSR1) == 0);
  install(SIGUSR1, SIG_DFL);

  c = spawn_c("rtdefault", 0, 0);
  usleep(20000);
  kill(c, SIGRTMIN + 3);
  st = wait_st(c);
  CHECK("a real-time signal with the default action terminates", WIFSIGNALED(st) && WTERMSIG(st) == SIGRTMIN + 3);
}

/* a handler that runs long (the time slice ends inside it) still makes the call it
 * interrupted fail with EINTR, and the time left is right */
static void long_handler_checks(void) {
  pid_t me = getpid();
  char mes[16], num[16];
  snprintf(mes, sizeof mes, "%d", me); snprintf(num, sizeof num, "%d", SIGUSR1);
  for (int mode = 1; mode <= 2; mode++) {
    long_mode = mode;
    install(SIGUSR1, on_long);
    hits[SIGUSR1] = 0;
    pid_t c = spawn_c("kill", mes, num); /* SIGUSR1 to us after 20 ms */
    struct timespec req = {1, 0}, rem = {0, 0};
    double t0 = now_ms();
    int r = nanosleep(&req, &rem);
    int e = errno;
    double dt = now_ms() - t0;
    wait_st(c);
    double left = rem.tv_sec * 1e3 + rem.tv_nsec / 1e6;
    char name[160];
    snprintf(name, sizeof name, "nanosleep(1 s) cut by a handler that %s: EINTR, early (%.0f ms), time left %.0f ms",
             mode == 1 ? "busy-waits 100 ms reading the clock" : "computes without system calls", dt, left);
    errno = e;
    CHECK(name, r == -1 && e == EINTR && hits[SIGUSR1] == 1 && dt < 900);
    hits[SIGUSR1] = 0;
    int pp[2]; char ch = 0;
    errno = 0;
    int ok = pipe(pp) == 0 && write(pp[1], "z", 1) == 1 && read(pp[0], &ch, 1) == 1 && ch == 'z';
    close(pp[0]); close(pp[1]);
    struct timespec shortreq = {0, 5000000};
    ok = ok && nanosleep(&shortreq, 0) == 0;
    CHECK(mode == 1 ? "... and the next system calls are not hit by a stray EINTR" : "... and the next system calls are not hit by a stray EINTR (2)", ok);
  }
  install(SIGUSR1, SIG_DFL);
}

/* calls Linux never restarts, and a restarted call keeping its own deadline */
static volatile double handler_sleep_ms;
static void on_sleepy(int s) { (void)s; double t = now_ms(); struct timespec r = {0, 10000000}; nanosleep(&r, 0); handler_sleep_ms = now_ms() - t; hits[s]++; }
static void restart_checks(void) {
  pid_t me = getpid();
  char mes[16], num[16];
  snprintf(mes, sizeof mes, "%d", me); snprintf(num, sizeof num, "%d", SIGUSR1);
  struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_sig; sa.sa_flags = SA_RESTART;
  sigaction(SIGUSR1, &sa, 0);
  hits[SIGUSR1] = 0;
  pid_t c = spawn_c("kill", mes, num);
  struct timespec req = {1, 0};
  double t0 = now_ms();
  int r = nanosleep(&req, 0), e = errno;
  double dt = now_ms() - t0;
  wait_st(c);
  CHECK("nanosleep with a SA_RESTART handler: still EINTR (as Linux)", r == -1 && e == EINTR && dt < 900 && hits[SIGUSR1] == 1);
  int p[2]; pipe2(p, O_CLOEXEC);
  struct pollfd { int fd; short events, revents; } pf = {p[0], 1, 0};
  c = spawn_c("kill", mes, num);
  struct timespec pt = {1, 0};
  t0 = now_ms();
  r = (int)__syscall3(SYS_ppoll, &pf, 1, &pt); /* raw: the libc's poll may differ */
  dt = now_ms() - t0;
  wait_st(c);
  close(p[0]); close(p[1]);
  CHECK("ppoll with a SA_RESTART handler: EINTR, not restarted (as Linux)", r == -EINTR && dt < 900 && hits[SIGUSR1] == 2);

  /* ppoll's mask and the time it had left (raw calls: Linux's own interface) */
  {
    int q[2]; pipe2(q, O_CLOEXEC);
    struct pollfd { int fd; short events, revents; } qf = {q[0], 1, 0};
    install(SIGUSR2, on_sig);
    hits[SIGUSR2] = 0;
    block(SIGUSR2); kill(me, SIGUSR2);
    sigset_t open_mask = 0, after;
    struct timespec t1 = {1, 0};
    long r1 = __syscall5(SYS_ppoll, &qf, 1, &t1, &open_mask, 8);
    sigprocmask(SIG_BLOCK, 0, &after);
    CHECK("ppoll with a mask that lets a pending signal through: the handler runs, EINTR, the old mask is back",
          r1 == -EINTR && hits[SIGUSR2] == 1 && sigismember(&after, SIGUSR2) == 1);
    unblock(SIGUSR2);
    struct timespec t2 = {0, 30000000};
    long r2 = __syscall5(SYS_ppoll, &qf, 1, &t2, 0, 0);
    CHECK("ppoll that times out: 0, and the time left written back is 0", r2 == 0 && t2.tv_sec == 0 && t2.tv_nsec == 0);
    write(q[1], "x", 1);
    struct timespec t3 = {5, 0};
    long r3 = __syscall5(SYS_ppoll, &qf, 1, &t3, 0, 0);
    CHECK("ppoll with data ready: 1, and nearly all of its 5 s is left", r3 == 1 && t3.tv_sec == 4 && t3.tv_nsec > 500000000);
    char d; read(q[0], &d, 1);
    install(SIGUSR1, on_sig);
    hits[SIGUSR1] = 0;
    c = spawn_c("kill", mes, num); /* SIGUSR1 to us after about 20 ms */
    struct timespec t4 = {1, 0};
    t0 = now_ms();
    long r4 = __syscall5(SYS_ppoll, &qf, 1, &t4, 0, 0);
    double waited = now_ms() - t0, left4 = t4.tv_sec * 1e3 + t4.tv_nsec / 1e6;
    wait_st(c);
    char nm[160];
    snprintf(nm, sizeof nm, "ppoll cut by a handler: EINTR, and the time left (%.0f ms) is 1 s minus the wait (%.0f ms)", left4, waited);
    CHECK(nm, r4 == -EINTR && hits[SIGUSR1] == 1 && left4 > 1000 - waited - 30 && left4 < 1000 - waited + 30);
    struct timespec t5 = {0, 0};
    CHECK("ppoll with a sigset size other than 8: EINVAL", __syscall5(SYS_ppoll, &qf, 1, &t5, &open_mask, 4) == -EINVAL);
    close(q[0]); close(q[1]);
    install(SIGUSR2, SIG_DFL);
  }

  /* a terminal read with a 300 ms timeout (VTIME), cut at about 20 ms by a SA_RESTART
   * handler that sleeps 10 ms itself: the handler sleeps its own 10 ms, and the read
   * restarts with what was left of its own 300 ms */
  int m = open("/dev/ptmx", O_RDWR), n = -1;
  ioctl(m, TIOCGPTN, &n);
  char path[32]; snprintf(path, sizeof path, "/dev/pts/%d", n);
  int sl = open(path, O_RDWR | O_NOCTTY);
  struct termios tio; tcgetattr(sl, &tio);
  tio.c_lflag &= ~(ICANON | ECHO); tio.c_cc[VMIN] = 0; tio.c_cc[VTIME] = 3;
  tcsetattr(sl, TCSANOW, &tio);
  sa.sa_handler = on_sleepy; sa.sa_flags = SA_RESTART;
  sigaction(SIGUSR1, &sa, 0);
  hits[SIGUSR1] = 0; handler_sleep_ms = 0;
  c = spawn_c("kill", mes, num);
  char ch;
  t0 = now_ms();
  long got = read(sl, &ch, 1);
  dt = now_ms() - t0;
  wait_st(c);
  close(sl); close(m);
  char name[200];
  snprintf(name, sizeof name, "a restarted timed read keeps its deadline (read %.0f ms, about 300) and the handler's sleep is its own (%.1f ms, about 10)", dt, handler_sleep_ms);
  CHECK(name, got == 0 && hits[SIGUSR1] == 1 && handler_sleep_ms >= 9 && handler_sleep_ms < 60 && dt >= 280 && dt < 450);
  install(SIGUSR1, SIG_DFL);
}

static void altstack_checks(void) {
  stack_t o, n;
  CHECK("no alternate stack at start: SS_DISABLE", sigaltstack(0, &o) == 0 && o.ss_flags == SS_DISABLE);
  n.ss_sp = altmem; n.ss_size = MINSIGSTKSZ - 1; n.ss_flags = 0;
  CHECK("sigaltstack smaller than MINSIGSTKSZ: ENOMEM", sigaltstack(&n, 0) == -1 && errno == ENOMEM);
  n.ss_size = sizeof altmem; n.ss_flags = 0x40;
  CHECK("sigaltstack with unknown flags: EINVAL", sigaltstack(&n, 0) == -1 && errno == EINVAL);
  n.ss_flags = 0;
  int r = sigaltstack(&n, 0);
  sigaltstack(0, &o);
  CHECK("sigaltstack set, then read back", r == 0 && o.ss_sp == altmem && o.ss_size == sizeof altmem && o.ss_flags == 0);
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_alt; sa.sa_flags = SA_ONSTACK;
  sigaction(SIGUSR1, &sa, 0);
  handler_local_at = 0;
  raise(SIGUSR1);
  CHECK("a handler with SA_ONSTACK runs on the alternate stack", in_alt(handler_local_at));
  CHECK("... where sigaltstack reports SS_ONSTACK and refuses a change with EPERM", handler_flags == SS_ONSTACK && handler_eperm);
  sigaltstack(0, &o);
  CHECK("... and after it returns, the program is off it", o.ss_flags == 0);
  sa.sa_flags = 0;
  sigaction(SIGUSR1, &sa, 0);
  raise(SIGUSR1);
  CHECK("a handler without SA_ONSTACK stays on the normal stack", handler_local_at && !in_alt(handler_local_at));
  n.ss_flags = SS_AUTODISARM;
  sigaltstack(&n, 0);
  sa.sa_flags = SA_ONSTACK;
  sigaction(SIGUSR1, &sa, 0);
  raise(SIGUSR1);
  int first = in_alt(handler_local_at);
  raise(SIGUSR1);
  CHECK("SS_AUTODISARM: the stack is used, and is back for the next handler", first && in_alt(handler_local_at));
  n.ss_flags = SS_DISABLE;
  sigaltstack(&n, 0);
  raise(SIGUSR1);
  CHECK("SS_DISABLE: SA_ONSTACK handlers use the normal stack again", !in_alt(handler_local_at));
  install(SIGUSR1, SIG_DFL);
  int st = wait_st(spawn_c("altset", 0, 0));
  CHECK("execve drops the alternate stack", WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

/* ---- fuzzing the signal calls: "sigtest fuzz SEED CALLS [WORKERS]" ----
 * Workers make random signal calls with valid, odd and invalid arguments, at themselves,
 * each other and the supervisor's group. A worker that a signal kills is replaced. At the
 * end the kernel heap must be where it was and the real-time pool must be whole. */
static unsigned long long rs;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)(rs >> 16); }
static unsigned below(unsigned n) { return n ? rnd() % n : 0; }
static int chance(int pct) { return (int)below(100) < pct; }
static char fz[4096] __attribute__((aligned(16)));
static long bad_ptr(void) {
  unsigned mem = (unsigned)__builtin_wasm_memory_size(0) * 65536u;
  switch (below(4)) { case 0: return 0; case 1: return (long)(mem - below(8)); case 2: return (long)(mem + below(1 << 20)); default: return (long)0xfffffff0u; }
}
static long ptr(void) { return chance(90) ? (long)(fz + 16 * below(200)) : bad_ptr(); }
static int any_sig(void) { return chance(90) ? (int)(1 + below(64)) : (int)rnd(); }
static int target(int sup) {
  switch (below(6)) { case 0: case 1: case 2: return getpid(); case 3: return sup; case 4: return (int)(1 + below(64)); default: return (int)rnd(); }
}
static int fz_report;
static void fuzz_call(int sup) {
  int sig = any_sig();
  if (sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) sig = SIGUSR1; /* a stopped worker would only wait */
  unsigned what = below(11);
  if (fz_report) { char c = (char)('a' + what); write(1, &c, 1); } /* the watchdog shows the last call of a stuck worker */
  switch (what) {
  case 0: { /* rt_sigaction with a handler of ours, ignore or default */
    struct k_sigaction a;
    static const unsigned flags[] = {0, SA_SIGINFO, SA_RESTART, SA_NODEFER, SA_RESETHAND, SA_ONSTACK, SA_NOCLDSTOP | SA_NOCLDWAIT};
    unsigned h[] = {0, 1, (unsigned)(unsigned long)on_sig, (unsigned)(unsigned long)on_info};
    a.handler = h[chance(4) ? below(2) : 2 + below(2)]; /* the default action ends a worker quickly: rarer */
    a.flags = flags[below(7)] | (chance(20) ? flags[below(7)] : 0);
    if ((a.flags & SA_SIGINFO) && a.handler == (unsigned)(unsigned long)on_sig) a.handler = (unsigned)(unsigned long)on_info;
    if (!(a.flags & SA_SIGINFO) && a.handler == (unsigned)(unsigned long)on_info) a.handler = (unsigned)(unsigned long)on_sig;
    a.restorer = 0; a.pad = 0; a.mask = ((unsigned long long)rnd() << 32) | rnd();
    if (a.handler > 1) { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = (sighandler_t)(unsigned long)a.handler; sa.sa_flags = (int)a.flags; sa.sa_mask = a.mask; sigaction(sig, &sa, 0); }
    else __syscall4(SYS_rt_sigaction, sig, chance(95) ? (long)&a : bad_ptr(), chance(50) ? ptr() : 0, chance(95) ? 8 : rnd());
    break;
  }
  case 1: { unsigned long long m = ((unsigned long long)rnd() << 32) | rnd(); sigprocmask(chance(90) ? (int)below(3) : (int)rnd(), chance(95) ? (sigset_t *)&m : (sigset_t *)bad_ptr(), chance(50) ? (sigset_t *)ptr() : 0); break; }
  case 2: __syscall2(SYS_rt_sigpending, ptr(), chance(95) ? 8 : rnd()); break;
  case 3: { /* rt_sigtimedwait, mostly with a short or zero timeout */
    unsigned long long m = chance(70) ? (1ull << below(64)) | (1ull << below(64)) : ((unsigned long long)rnd() << 32) | rnd();
    struct timespec ts = {0, chance(70) ? 0 : (long)below(3000000)};
    if (chance(5)) ts.tv_nsec = (long)rnd();
    __syscall4(SYS_rt_sigtimedwait, chance(95) ? (long)&m : bad_ptr(), chance(80) ? ptr() : 0, chance(95) ? (long)&ts : bad_ptr() | 1, chance(95) ? 8 : rnd()); /* never without a timeout (a NULL one waits for ever) */
    break;
  }
  case 4: case 5: { /* sigqueue with a valid or forged siginfo */
    siginfo_t *si = (siginfo_t *)(fz + 1024);
    memset(si, 0, sizeof *si);
    si->si_code = chance(70) ? SI_QUEUE : (int)rnd() % 8 - 6; si->si_value.sival_int = (int)rnd(); si->si_pid = getpid();
    int t = target(sup);
    if (sig == SIGKILL && t != getpid()) sig = SIGUSR2; /* the supervisor is init here */
    if (chance(70)) __syscall3(SYS_rt_sigqueueinfo, t, sig, chance(95) ? (long)si : bad_ptr());
    else __syscall4(SYS_rt_tgsigqueueinfo, chance(80) ? getpid() : (int)rnd(), chance(80) ? getpid() : (int)rnd(), sig, chance(95) ? (long)si : bad_ptr());
    break;
  }
  case 6: { int t = chance(10) ? 0 : target(sup); if (sig == SIGKILL && (t != getpid() || chance(95))) sig = SIGUSR2; kill(t, chance(10) ? 0 : sig); break; }
  case 7: { /* sigaltstack */
    stack_t s = {fz + 16 * below(64), chance(80) ? 0 : (int)(chance(50) ? SS_DISABLE : rnd()), chance(80) ? 2048 + below(2048) : below(4096)};
    if (chance(90)) sigaltstack(&s, chance(50) ? &s : 0); else __syscall2(SYS_sigaltstack, bad_ptr(), bad_ptr());
    break;
  }
  case 8: { struct itimerval it = {{0, 0}, {0, (long)below(3000)}}; setitimer(ITIMER_REAL, &it, 0); break; }
  case 9: { /* sigsuspend only when something will end it: SIGALRM blocked before the timer starts */
    struct itimerval it = {{0, 0}, {0, 1000 + (long)below(2000)}};
    install(SIGALRM, on_sig);
    sigset_t m = 0, old;
    block(SIGALRM);
    sigprocmask(SIG_BLOCK, 0, &old);
    setitimer(ITIMER_REAL, &it, 0);
    sigsuspend(&m);
    sigprocmask(SIG_SETMASK, &old, 0);
    unblock(SIGALRM);
    break;
  }
  default: usleep(below(300)); break;
  }
}
static int fuzz_worker(unsigned long long seed, long calls, int sup) {
  rs = seed * 0x9E3779B97F4A7C15ull | 1;
  fz_report = 1;
  setpgid(0, sup); /* in the supervisor's group, so kill(0, ...) reaches the others, not the runner */
  /* handlers everywhere at the start, so that most signals do not end the worker at once */
  for (int s = 1; s < 65; s++) if (s != SIGKILL && s != SIGSTOP) { if (chance(50)) install(s, on_sig); else install_info(s); }
  for (long i = 0; i < calls; i++) fuzz_call(sup);
  return 0;
}
static long heap_used(void) { struct sysinfo si; return sysinfo(&si) ? -1 : (long)si.bufferram; } /* kernel heap in use */
static int fuzz(unsigned long long seed, long calls, int workers) {
  pid_t sup = getpid();
  setpgid(0, 0);
  long heap0 = heap_used();
  /* the supervisor ignores what the workers throw at it: it only waits */
  for (int s = 1; s < 65; s++) if (s != SIGKILL && s != SIGSTOP && s != SIGCHLD) signal(s, SIG_IGN);
  long per = calls / workers;
  int spawned = 0, killed = 0, running = 0;
  pid_t pids[16] = {0};
  long long last_calls[16]; double last_t[16];
  int rep[16][2]; char last_what[16];
  for (int w = 0; w < 16; w++) { rep[w][0] = rep[w][1] = -1; last_what[w] = '?'; }
  int stuck = 0;
  long long observed = 0; /* system calls seen in the workers (sampled: a lower bound) */
  for (int w = 0; w < 16; w++) { last_calls[w] = -1; last_t[w] = now_ms(); }
  char sd[24], cs[16], sp[16];
  while ((observed < calls && spawned < 100000) || running) {
    for (int w = 0; w < workers && observed < calls && spawned < 100000; w++) {
      if (pids[w] > 0) continue;
      snprintf(sd, sizeof sd, "%llu", seed * 1000 + (unsigned long long)spawned); snprintf(cs, sizeof cs, "%ld", per < 20000 ? per + 1 : 20000l); snprintf(sp, sizeof sp, "%d", sup);
      char *av[] = {"sigtest", "child-fuzz", sd, cs, sp, 0};
      if (rep[w][0] >= 0) { close(rep[w][0]); rep[w][0] = -1; }
      pipe2(rep[w], O_CLOEXEC);
      fcntl(rep[w][0], F_SETFL, O_NONBLOCK);
      int map[3] = {-1, rep[w][1], -1};
      pids[w] = spawn("/bin/sigtest", av, 0, map);
      close(rep[w][1]);
      if (pids[w] > 0) { spawned++; running++; }
    }
    int st;
    pid_t p = waitpid(-1, &st, WNOHANG);
    if (p < 0) break;
    if (p == 0) { /* a worker that makes no system call for 3 s is stuck: kill it and say so */
      usleep(5000);
      double t = now_ms();
      for (int w = 0; w < workers; w++) {
        if (pids[w] <= 0) continue;
        char buf[256]; long got;
        while (rep[w][0] >= 0 && (got = read(rep[w][0], buf, sizeof buf)) > 0) last_what[w] = buf[got - 1];
        struct procinfo pi; long long calls_now = -1; int state = 0;
        for (int i = 0; __syscall2(SYS_procinfo, i, &pi) == 0; i++) if (pi.pid == pids[w]) { calls_now = (long long)pi.syscalls; state = pi.state; break; }
        if (calls_now != last_calls[w]) { last_calls[w] = calls_now; last_t[w] = t; }
        else if (t - last_t[w] > 3000) { printf("sigtest fuzz: worker %d stuck (state %d) in call kind %d, killed\n", pids[w], state, last_what[w] - 'a'); kill(pids[w], SIGKILL); stuck++; last_t[w] = t; }
      }
      continue;
    }
    for (int w = 0; w < workers; w++) if (pids[w] == p) { if (last_calls[w] > 0) observed += last_calls[w]; pids[w] = 0; running--; last_calls[w] = -1; last_t[w] = now_ms(); if (WIFSIGNALED(st)) killed++; }
  }
  for (int w = 0; w < 16; w++) if (rep[w][0] >= 0) close(rep[w][0]); /* or their buffers count as kernel heap */
  for (int s = 1; s < 65; s++) if (s != SIGKILL && s != SIGSTOP) signal(s, SIG_DFL);
  sigset_t none = 0; sigprocmask(SIG_SETMASK, &none, 0);
  /* the pool must be whole: the supervisor can still queue its share */
  block(SIGRTMIN);
  int n = 0;
  while (queue_val(sup, SIGRTMIN, n) == 0 && n < 100000) n++;
  int drained = drain(SIGRTMIN);
  unblock(SIGRTMIN);
  long heap1 = heap_used();
  printf("sigtest fuzz: seed %llu, %ld calls, %d workers started, %d ended by a signal, %d stuck, at least %lld system calls seen\n", seed, calls, spawned, killed, stuck, observed);
  printf("sigtest fuzz: heap difference %ld, real-time quota after the run %d of %d\n", heap1 - heap0, n, SIGQ_USER);
  int ok = heap1 == heap0 && n == SIGQ_USER && drained == SIGQ_USER && !stuck;
  printf("sigtest fuzz: %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}

int main(int argc, char **argv) {
  if (argc > 4 && !strcmp(argv[1], "child-fuzz")) return fuzz_worker(strtoull(argv[2], 0, 10), atol(argv[3]), atoi(argv[4]));
  if (argc > 1 && !strncmp(argv[1], "child-", 6)) return child(argc, argv);
  if (argc > 3 && !strcmp(argv[1], "fuzz")) return fuzz(strtoull(argv[2], 0, 10), atol(argv[3]), argc > 4 ? atoi(argv[4]) : 4);
  printf("sigtest: queued signals, siginfo, sigtimedwait, sigqueue, sigaltstack\n");
  layout_checks();
  queue_checks();
  wait_checks();
  long_handler_checks();
  restart_checks();
  altstack_checks();
  printf("sigtest: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
