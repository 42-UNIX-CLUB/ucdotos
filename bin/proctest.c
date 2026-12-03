// SPDX-License-Identifier: GPL-2.0-or-later
/* Processes and resources self-test: waitid, wait4 with rusage, getsid, resource limits,
 * getrusage, times, priorities, scheduling policies, CPU affinity, prctl, personality,
 * getlogin and fexecve. Start it as pid 1 (root):
 *   node tools/run.mjs --init=/bin/proctest
 * It re-runs itself as helper children ("proctest child-NAME"). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sched.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <sys/times.h>
#include <sys/prctl.h>
#include <sys/personality.h>
#include <sys/stat.h>
#include <ulimit.h>

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)

static double cpu_ms(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void spin(double ms) { double end = cpu_ms() + ms; while (cpu_ms() < end) getppid(); }
static pid_t run(const char *mode, const char *arg) {
  char *av[] = {"proctest", (char *)mode, (char *)arg, 0};
  return spawn("/bin/proctest", av, 0, 0);
}
static int status_of(pid_t c) { int st = -1; return waitpid(c, &st, 0) == c ? st : -1; }
static int exit_of(pid_t c) { int st = status_of(c); return WIFEXITED(st) ? WEXITSTATUS(st) : -1; }

/* ---- helper children ---- */
static int child(int argc, char **argv) {
  const char *m = argv[1] + 6;
  int n = argc > 2 ? atoi(argv[2]) : 0;
  if (!strcmp(m, "exit")) return n;
  if (!strcmp(m, "sleep")) { usleep(n * 1000); return 0; }
  if (!strcmp(m, "spin")) { spin(n); return 0; }
  if (!strcmp(m, "rlim")) { struct rlimit r; getrlimit(RLIMIT_NOFILE, &r); return (int)r.rlim_cur; }
  if (!strcmp(m, "nice")) return getpriority(PRIO_PROCESS, 0) + 20;
  if (!strcmp(m, "sched")) return sched_getscheduler(0);
  if (!strcmp(m, "setsid")) { setsid(); usleep(n * 1000); return 0; }
  if (!strcmp(m, "fexec")) {
    int fd = open("/bin/proctest", O_RDONLY);
    char *av[] = {"proctest", "child-exit", "9", 0};
    fexecve(fd, av, environ);
    return 100 + errno;
  }
  if (!strcmp(m, "nonroot")) { /* as uid 1000: the permission rules; exit status = bit mask of failures */
    int bad = 0;
    struct rlimit r;
    getrlimit(RLIMIT_CORE, &r);
    r.rlim_max = 1000; r.rlim_cur = 0;
    if (setrlimit(RLIMIT_CORE, &r)) bad |= 1;                      /* setting both is allowed */
    if (setgid(1000) || setuid(1000)) return 255;
    r.rlim_max = 2000;
    if (!(setrlimit(RLIMIT_CORE, &r) < 0 && errno == EPERM)) bad |= 2; /* raising the hard limit is not */
    r.rlim_max = 500;
    if (setrlimit(RLIMIT_CORE, &r)) bad |= 4;                      /* lowering it is */
    if (setpriority(PRIO_PROCESS, 0, 3)) bad |= 8;
    if (!(setpriority(PRIO_PROCESS, 0, 1) < 0 && errno == EACCES)) bad |= 16;
    if (!(nice(-1) == -1 && errno == EPERM)) bad |= 32;
    struct sched_param sp = {5};
    if (!(sched_setscheduler(0, SCHED_FIFO, &sp) < 0 && errno == EPERM)) bad |= 64;
    if (!(prlimit(1, RLIMIT_CORE, 0, &r) < 0 && errno == EPERM)) bad |= 128; /* pid 1 is root's */
    return bad;
  }
  if (!strcmp(m, "euid")) { /* bits: 1 not root, 2 dumpable, 4 has a parent-death signal */
    int s = 0;
    prctl(PR_GET_PDEATHSIG, &s);
    return (geteuid() != 0) | (prctl(PR_GET_DUMPABLE) == 1 ? 2 : 0) | (s ? 4 : 0);
  }
  if (!strcmp(m, "nnpx")) { /* as uid 1000 with a parent-death signal, exec argv[2] */
    if (setgid(1000) || setuid(1000)) return 255;
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    char *av[] = {"proctest", "child-euid", 0};
    execve(argv[2], av, environ);
    return 254;
  }
  if (!strcmp(m, "nnpset")) return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1 ? 0 : 1;
  if (!strcmp(m, "rtswitch")) { /* root sets FIFO 5, then as uid 1000 with RLIMIT_RTPRIO 0 */
    struct sched_param sp = {5};
    if (sched_setscheduler(0, SCHED_FIFO, &sp) < 0) return 1;
    if (setgid(1000) || setuid(1000)) return 255;
    if (!(sched_setscheduler(0, SCHED_RR, &sp) < 0 && errno == EPERM)) return 2; /* no change of real-time policy */
    sp.sched_priority = 3;
    if (sched_setparam(0, &sp) < 0) return 3;                                      /* lowering is allowed */
    sp.sched_priority = 4;
    if (!(sched_setparam(0, &sp) < 0 && errno == EPERM)) return 4;                 /* raising again is not */
    return 0;
  }
  if (!strcmp(m, "sr-ign")) { /* a subreaper that ignores SIGCHLD keeps no zombies */
    signal(SIGCHLD, SIG_IGN);
    prctl(PR_SET_CHILD_SUBREAPER, 1);
    run("child-sr-a", "early");
    usleep(400 * 1000);
    int st;
    errno = 0;
    return wait(&st) == -1 && errno == ECHILD ? 0 : 1;
  }
  if (!strcmp(m, "nnp")) { /* as uid 1000, run the set-user-ID copy; argv[2] = 1: with no_new_privs */
    if (setgid(1000) || setuid(1000)) return 255;
    if (n && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return 254;
    if (n && prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) return 253;
    char *av[] = {"proctest", "child-euid", 0};
    pid_t c = spawn("/tmp/proctest-suid", av, 0, 0);
    return exit_of(c);
  }
  if (!strcmp(m, "pd-mid")) { /* starts a leaf that asks for SIGTERM when its parent dies, then waits to be killed */
    run("child-pd-leaf", 0);
    pause();
    return 0;
  }
  if (!strcmp(m, "pd-leaf")) {
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    printf("%d\n", getpid());
    fflush(stdout);
    usleep(5000 * 1000);
    return 3; /* the signal never came */
  }
  if (!strcmp(m, "sr-mid")) { /* a subreaper: a grandchild whose parent exits becomes its child */
    prctl(PR_SET_CHILD_SUBREAPER, 1);
    int v = 0;
    prctl(PR_GET_CHILD_SUBREAPER, &v);
    if (v != 1) return 10;
    pid_t a = run("child-sr-a", argv[2]);
    int st, got_a = 0, got_b = 0;
    for (int i = 0; i < 2; i++) {
      pid_t w = wait(&st);
      if (w == a && WIFEXITED(st) && WEXITSTATUS(st) == 0) got_a = 1;
      else if (w > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 5) got_b = 1;
    }
    return got_a && got_b ? 0 : 20 + got_a + 2 * got_b;
  }
  if (!strcmp(m, "sr-a")) { /* argv[2]: "late" = exit before the grandchild, "early" = after it died */
    int early = !strcmp(argv[2], "early");
    run("child-sr-b", early ? "0" : "150");
    usleep((early ? 150 : 0) * 1000);
    return 0;
  }
  if (!strcmp(m, "sr-b")) { usleep(n * 1000); return 5; }
  return 99;
}

/* ---- the checks ---- */
static void t_getsid(void) {
  printf("getsid\n");
  CHECK("getsid(0) is the caller's session", getsid(0) == getsid(getpid()) && getsid(0) > 0);
  errno = 0;
  CHECK("getsid of a missing process: ESRCH", getsid(60) < 0 && errno == ESRCH);
  pid_t c = run("child-sleep", "300");
  CHECK("a child is in its parent's session", getsid(c) == getsid(0));
  waitpid(c, 0, 0);
  c = run("child-exit", "0");
  usleep(100 * 1000); /* a zombie until it is waited for */
  CHECK("getsid and getpgid of a zombie child still answer", getsid(c) == getsid(0) && getpgid(c) == getpgid(0));
  waitpid(c, 0, 0);
  c = run("child-setsid", "300");
  usleep(100 * 1000);
  CHECK("after setsid, a child leads its own session", getsid(c) == c);
  waitpid(c, 0, 0);
}

static void t_waitid(void) {
  printf("waitid\n");
  siginfo_t si;
  errno = 0;
  CHECK("waitid with no children: ECHILD", waitid(P_ALL, 0, &si, WEXITED) < 0 && errno == ECHILD);
  pid_t c = run("child-exit", "7");
  memset(&si, 0x55, sizeof si);
  CHECK("waitid(P_PID, WEXITED) returns 0", waitid(P_PID, c, &si, WEXITED) == 0);
  CHECK("  siginfo: SIGCHLD, CLD_EXITED, the pid, status 7", si.si_signo == SIGCHLD && si.si_code == CLD_EXITED && si.si_pid == c && si.si_status == 7 && si.si_errno == 0);
  CHECK("  siginfo: the child's real uid", si.si_uid == getuid());
  errno = 0;
  CHECK("  the child is gone", waitpid(c, 0, WNOHANG) < 0 && errno == ECHILD);

  c = run("child-exit", "8");
  usleep(50 * 1000);
  memset(&si, 0, sizeof si);
  CHECK("waitid with WNOWAIT reports the child", waitid(P_ALL, 0, &si, WEXITED | WNOWAIT) == 0 && si.si_pid == c && si.si_status == 8);
  CHECK("  and leaves it waitable", exit_of(c) == 8);

  c = run("child-sleep", "2000");
  memset(&si, 0x55, sizeof si);
  CHECK("WNOHANG with a running child returns 0", waitid(P_PID, c, &si, WEXITED | WNOHANG) == 0);
  CHECK("  and clears si_pid and si_signo", si.si_pid == 0 && si.si_signo == 0);
  errno = 0;
  CHECK("waitid without WEXITED, WSTOPPED or WCONTINUED: EINVAL", waitid(P_ALL, 0, &si, WNOHANG) < 0 && errno == EINVAL);
  errno = 0;
  CHECK("waitid with an unknown id type: EINVAL", waitid(9, 0, &si, WEXITED) < 0 && errno == EINVAL);
  errno = 0;
  CHECK("waitid(P_PIDFD): EBADF, no descriptor is a pidfd", waitid(3, 5, &si, WEXITED) < 0 && errno == EBADF);
  errno = 0;
  CHECK("waitid(P_PIDFD, -1): EINVAL", waitid(3, -1, &si, WEXITED) < 0 && errno == EINVAL);
  errno = 0;
  CHECK("waitid(P_PID, 0): EINVAL", waitid(P_PID, 0, &si, WEXITED) < 0 && errno == EINVAL);
  errno = 0;
  CHECK("waitid with an unknown option bit: EINVAL", waitid(P_ALL, 0, &si, WEXITED | 0x100) < 0 && errno == EINVAL);
  errno = 0;
  CHECK("wait4 with an unknown option bit: EINVAL", wait4(-1, 0, 0x100, 0) < 0 && errno == EINVAL);

  kill(c, SIGSTOP);
  memset(&si, 0, sizeof si);
  CHECK("waitid(WSTOPPED) sees a stopped child", waitid(P_PID, c, &si, WSTOPPED) == 0 && si.si_code == CLD_STOPPED && si.si_status == SIGSTOP && si.si_pid == c);
  kill(c, SIGCONT);
  memset(&si, 0, sizeof si);
  CHECK("waitid(WCONTINUED) sees it continue", waitid(P_PID, c, &si, WCONTINUED) == 0 && si.si_code == CLD_CONTINUED && si.si_status == SIGCONT);
  kill(c, SIGTERM);
  memset(&si, 0, sizeof si);
  CHECK("a killed child: CLD_KILLED and the signal", waitid(P_PID, c, &si, WEXITED) == 0 && si.si_code == CLD_KILLED && si.si_status == SIGTERM);

  c = run("child-sleep", "100");
  setpgid(c, c);
  memset(&si, 0, sizeof si);
  CHECK("waitid(P_PGID) finds a child by its group", waitid(P_PGID, c, &si, WEXITED) == 0 && si.si_pid == c);
}

static void t_usage(void) {
  printf("getrusage, wait4 rusage, times\n");
  struct rusage ru, ru0;
  getrusage(RUSAGE_SELF, &ru0);
  spin(30);
  getrusage(RUSAGE_SELF, &ru);
  double d = (ru.ru_utime.tv_sec - ru0.ru_utime.tv_sec) * 1e3 + (ru.ru_utime.tv_usec - ru0.ru_utime.tv_usec) / 1e3;
  CHECK("RUSAGE_SELF: 30 ms of computing shows in ru_utime", d >= 25 && d < 1000);
  CHECK("RUSAGE_SELF: ru_maxrss is at least the 1 MiB stack (KiB)", ru.ru_maxrss >= 1024);
  CHECK("RUSAGE_SELF: the time slice made involuntary switches", ru.ru_nivcsw > ru0.ru_nivcsw);
  usleep(10 * 1000);
  getrusage(RUSAGE_SELF, &ru0);
  CHECK("RUSAGE_SELF: a sleep is a voluntary switch", ru0.ru_nvcsw > ru.ru_nvcsw);
  CHECK("RUSAGE_THREAD is accepted (one thread)", getrusage(RUSAGE_THREAD, &ru) == 0);
  errno = 0;
  CHECK("an unknown who: EINVAL", getrusage(5, &ru) < 0 && errno == EINVAL);

  struct rusage c0;
  getrusage(RUSAGE_CHILDREN, &c0);
  struct tms t0, t1;
  times(&t0);
  pid_t c = run("child-spin", "40");
  int st;
  memset(&ru, 0, sizeof ru);
  CHECK("wait4 returns the child", wait4(c, &st, 0, &ru) == c && WIFEXITED(st));
  d = ru.ru_utime.tv_sec * 1e3 + ru.ru_utime.tv_usec / 1e3;
  CHECK("wait4 rusage: the child's 40 ms", d >= 35 && d < 2000);
  if (!(d >= 35 && d < 2000)) printf("        child ru_utime %.3f ms\n", d);
  CHECK("wait4 rusage: the child's ru_maxrss", ru.ru_maxrss >= 1024);
  getrusage(RUSAGE_CHILDREN, &ru);
  d = (ru.ru_utime.tv_sec - c0.ru_utime.tv_sec) * 1e3 + (ru.ru_utime.tv_usec - c0.ru_utime.tv_usec) / 1e3;
  CHECK("RUSAGE_CHILDREN grew by the waited-for child", d >= 35);
  clock_t e = times(&t1);
  CHECK("times: tms_cutime grew by the child (ticks of 10 ms)", t1.tms_cutime - t0.tms_cutime >= 3);
  CHECK("times: system time is 0, the return value positive", t1.tms_stime == 0 && e > 0);
  usleep(60 * 1000);
  CHECK("times: the return value counts 100 per second", times(0) - e >= 5 && times(0) - e < 100);
}

static void t_limits(void) {
  printf("resource limits\n");
  struct rlimit r, o;
  CHECK("RLIMIT_NOFILE is the descriptor table: 64 / 64", getrlimit(RLIMIT_NOFILE, &r) == 0 && r.rlim_cur == 64 && r.rlim_max == 64);
  CHECK("RLIMIT_STACK: 1 MiB soft, no hard limit", getrlimit(RLIMIT_STACK, &r) == 0 && r.rlim_cur == 1 << 20 && r.rlim_max == RLIM_INFINITY);
  CHECK("RLIMIT_NPROC is the process table: 63", getrlimit(RLIMIT_NPROC, &r) == 0 && r.rlim_cur == 63);
  CHECK("RLIMIT_CORE: 0 (no core dumps)", getrlimit(RLIMIT_CORE, &r) == 0 && r.rlim_cur == 0);
  CHECK("RLIMIT_AS: infinity", getrlimit(RLIMIT_AS, &r) == 0 && r.rlim_cur == RLIM_INFINITY);
  r.rlim_cur = 32; r.rlim_max = 64;
  CHECK("lower RLIMIT_NOFILE's soft limit to 32", setrlimit(RLIMIT_NOFILE, &r) == 0 && getrlimit(RLIMIT_NOFILE, &o) == 0 && o.rlim_cur == 32);
  CHECK("a spawned child inherits it", exit_of(run("child-rlim", 0)) == 32);
  r.rlim_cur = 65; r.rlim_max = 65;
  errno = 0;
  CHECK("RLIMIT_NOFILE above the table: EPERM, even for root", setrlimit(RLIMIT_NOFILE, &r) < 0 && errno == EPERM);
  r.rlim_cur = 10; r.rlim_max = 5;
  errno = 0;
  CHECK("soft above hard: EINVAL", setrlimit(RLIMIT_CORE, &r) < 0 && errno == EINVAL);
  errno = 0;
  CHECK("an unknown resource: EINVAL", getrlimit(16, &r) < 0 && errno == EINVAL);
  struct k_rlimit k32;
  CHECK("raw getrlimit (32 bits) shows infinity as 0xffffffff", __syscall2(SYS_getrlimit, RLIMIT_AS, &k32) == 0 && k32.cur == 0xffffffffu);
  k32.cur = 100; k32.max = 200;
  CHECK("raw setrlimit then prlimit read back", __syscall2(SYS_setrlimit, RLIMIT_CORE, &k32) == 0 && prlimit(0, RLIMIT_CORE, 0, &o) == 0 && o.rlim_cur == 100 && o.rlim_max == 200);
  pid_t c = run("child-sleep", "300");
  r.rlim_cur = 7; r.rlim_max = 9;
  CHECK("prlimit sets another process's limit and returns the old one", prlimit(c, RLIMIT_CORE, &r, &o) == 0 && o.rlim_cur == 100);
  CHECK("  and reads it back", prlimit(c, RLIMIT_CORE, 0, &o) == 0 && o.rlim_cur == 7 && o.rlim_max == 9);
  waitpid(c, 0, 0);
  errno = 0;
  CHECK("prlimit of a missing process: ESRCH", prlimit(61, RLIMIT_CORE, 0, &o) < 0 && errno == ESRCH);
  r.rlim_cur = 64; r.rlim_max = 64;
  setrlimit(RLIMIT_NOFILE, &r);
  CHECK("ulimit(UL_GETFSIZE): no limit", ulimit(UL_GETFSIZE) == 0x7fffffffL);
  CHECK("ulimit(UL_SETFSIZE, 1000) then UL_GETFSIZE", ulimit(UL_SETFSIZE, 1000L) == 1000 && ulimit(UL_GETFSIZE) == 1000 && getrlimit(RLIMIT_FSIZE, &r) == 0 && r.rlim_cur == 512000);
  ulimit(UL_SETFSIZE, 0x7fffffffL);
}

static void t_prio(void) {
  printf("priorities and scheduling\n");
  errno = 0;
  CHECK("getpriority starts at 0", getpriority(PRIO_PROCESS, 0) == 0 && errno == 0);
  CHECK("setpriority(5) then getpriority", setpriority(PRIO_PROCESS, 0, 5) == 0 && getpriority(PRIO_PROCESS, 0) == 5);
  CHECK("nice(1) returns the new value", nice(1) == 6);
  CHECK("a child inherits the nice value", exit_of(run("child-nice", 0)) == 26);
  CHECK("PRIO_PGRP reads the group", getpriority(PRIO_PGRP, 0) <= 6);
  CHECK("values are clamped to 19", setpriority(PRIO_PROCESS, 0, 50) == 0 && getpriority(PRIO_PROCESS, 0) == 19);
  CHECK("root may lower it to -20", setpriority(PRIO_PROCESS, 0, -30) == 0 && getpriority(PRIO_PROCESS, 0) == -20);
  setpriority(PRIO_PROCESS, 0, 0);
  errno = 0;
  CHECK("an unknown which: EINVAL", getpriority(7, 0) == -1 && errno == EINVAL);
  errno = 0;
  CHECK("a missing process: ESRCH", getpriority(PRIO_PROCESS, 62) == -1 && errno == ESRCH);

  CHECK("the policy starts as SCHED_OTHER", sched_getscheduler(0) == SCHED_OTHER);
  CHECK("priority range: FIFO and RR 1 to 99, others 0", sched_get_priority_max(SCHED_FIFO) == 99 && sched_get_priority_min(SCHED_RR) == 1 && sched_get_priority_max(SCHED_OTHER) == 0 && sched_get_priority_min(SCHED_IDLE) == 0);
  errno = 0;
  CHECK("an unknown policy: EINVAL", sched_get_priority_max(42) < 0 && errno == EINVAL);
  struct sched_param sp = {10};
  CHECK("root sets SCHED_FIFO 10; the old policy comes back", sched_setscheduler(0, SCHED_FIFO, &sp) == SCHED_OTHER);
  sp.sched_priority = 0;
  CHECK("  sched_getscheduler and sched_getparam agree", sched_getscheduler(0) == SCHED_FIFO && sched_getparam(0, &sp) == 0 && sp.sched_priority == 10);
  struct timespec ts = {1, 1};
  CHECK("  SCHED_FIFO has no time slice", sched_rr_get_interval(0, &ts) == 0 && ts.tv_sec == 0 && ts.tv_nsec == 0);
  sp.sched_priority = 20;
  CHECK("sched_setparam changes only the priority", sched_setparam(0, &sp) == 0 && sched_getscheduler(0) == SCHED_FIFO && sched_getparam(0, &sp) == 0 && sp.sched_priority == 20);
  sp.sched_priority = 5;
  errno = 0;
  CHECK("SCHED_OTHER with a priority: EINVAL", sched_setscheduler(0, SCHED_OTHER, &sp) < 0 && errno == EINVAL);
  sp.sched_priority = 1;
  sched_setscheduler(0, SCHED_RR | SCHED_RESET_ON_FORK, &sp);
  CHECK("SCHED_RESET_ON_FORK: the child starts as SCHED_OTHER", exit_of(run("child-sched", 0)) == SCHED_OTHER);
  CHECK("SCHED_RR's time slice is the kernel's 8 ms", sched_rr_get_interval(0, &ts) == 0 && ts.tv_sec == 0 && ts.tv_nsec == 8000000);
  sp.sched_priority = 0;
  CHECK("back to SCHED_OTHER", sched_setscheduler(0, SCHED_OTHER, &sp) == SCHED_RR && sched_getscheduler(0) == SCHED_OTHER);

  cpu_set_t set;
  CPU_ZERO(&set);
  CHECK("sched_getaffinity: one CPU, CPU 0", sched_getaffinity(0, sizeof set, &set) == 0 && CPU_COUNT(&set) == 1 && CPU_ISSET(0, &set));
  CHECK("  the raw call returns 4 bytes", __syscall3(SYS_sched_getaffinity, 0, sizeof set, &set) == 4);
  CHECK("  a size that is not a multiple of 4: EINVAL", __syscall3(SYS_sched_getaffinity, 0, 6, &set) == -EINVAL);
  CPU_ZERO(&set); CPU_SET(1, &set);
  errno = 0;
  CHECK("sched_setaffinity without CPU 0: EINVAL", sched_setaffinity(0, sizeof set, &set) < 0 && errno == EINVAL);
  CPU_SET(0, &set);
  CHECK("sched_setaffinity with CPU 0", sched_setaffinity(0, sizeof set, &set) == 0);
  CHECK("sched_getcpu is 0", sched_getcpu() == 0);

  CHECK("sched_setscheduler copies the parameter before the lookup: EFAULT", __syscall3(SYS_sched_setscheduler, 61, SCHED_OTHER, 0xfffffff0) == -EFAULT);
  CHECK("as uid 1000 with RLIMIT_RTPRIO 0: no FIFO to RR, lower only", exit_of(run("child-rtswitch", 0)) == 0);
  int bad = exit_of(run("child-nonroot", 0));
  CHECK("as uid 1000: Linux's permission rules (limits, nice, policy)", bad == 0);
  if (bad) printf("        failure mask %d\n", bad);
}

static void t_prctl(void) {
  printf("prctl, personality\n");
  char n[16];
  CHECK("PR_SET_NAME keeps 15 bytes", prctl(PR_SET_NAME, "proctest-renamed-long") == 0 && prctl(PR_GET_NAME, n) == 0 && !strcmp(n, "proctest-rename"));
  char comm[32] = "";
  int fd = open("/proc/self/comm", O_RDONLY);
  if (fd >= 0) { int k = read(fd, comm, sizeof comm - 1); comm[k > 0 ? k : 0] = 0; close(fd); }
  CHECK("  /proc/self/comm shows the new name", !strncmp(comm, "proctest-rename", 15));
  prctl(PR_SET_NAME, "proctest");
  CHECK("PR_GET_DUMPABLE is 1, PR_SET_DUMPABLE 0 sticks", prctl(PR_GET_DUMPABLE) == 1 && prctl(PR_SET_DUMPABLE, 0) == 0 && prctl(PR_GET_DUMPABLE) == 0);
  prctl(PR_SET_DUMPABLE, 1);
  errno = 0;
  CHECK("PR_SET_DUMPABLE 2: EINVAL", prctl(PR_SET_DUMPABLE, 2) < 0 && errno == EINVAL);
  int v = -1;
  CHECK("PR_GET_PDEATHSIG starts at 0", prctl(PR_GET_PDEATHSIG, &v) == 0 && v == 0);
  errno = 0;
  CHECK("an unknown prctl: EINVAL", prctl(9999) < 0 && errno == EINVAL);
  errno = 0;
  CHECK("PR_SET_NO_NEW_PRIVS needs exactly 1: EINVAL", prctl(PR_SET_NO_NEW_PRIVS, 0, 0, 0, 0) < 0 && errno == EINVAL);

  int p[2];
  pipe(p);
  char *av[] = {"proctest", "child-pd-mid", 0};
  pid_t mid = spawn("/bin/proctest", av, 0, (int[3]){-1, p[1], -1});
  close(p[1]);
  char buf[16] = "";
  int k = read(p[0], buf, sizeof buf - 1);
  buf[k > 0 ? k : 0] = 0;
  close(p[0]);
  pid_t leaf = atoi(buf);
  kill(mid, SIGKILL);
  waitpid(mid, 0, 0);
  int st = leaf > 0 ? status_of(leaf) : -1; /* the leaf's new parent is init: this process */
  CHECK("PR_SET_PDEATHSIG: the parent's death sends the signal", leaf > 0 && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);

  CHECK("PR_SET_CHILD_SUBREAPER: an orphan that is still running is adopted", exit_of(run("child-sr-mid", "late")) == 0);
  CHECK("PR_SET_CHILD_SUBREAPER: an orphan that already died is adopted", exit_of(run("child-sr-mid", "early")) == 0);
  CHECK("PR_SET_CHILD_SUBREAPER ignoring SIGCHLD: a dead orphan is freed, not kept", exit_of(run("child-sr-ign", 0)) == 0);
  CHECK("PR_SET_NO_NEW_PRIVS with its four arguments", exit_of(run("child-nnpset", 0)) == 0);

  CHECK("personality(0xffffffff) asks: PER_LINUX", personality(0xffffffff) == PER_LINUX);
  CHECK("personality sets and returns the old value", personality(0x0040000) == 0 && personality(0xffffffff) == 0x0040000);
  personality(PER_LINUX);
}

static int admin_session(void) { /* the boot parameter ucos.admin=1 */
  char b[512];
  int fd = open("/proc/cmdline", O_RDONLY);
  if (fd < 0) return 0;
  int n = read(fd, b, sizeof b - 1);
  close(fd);
  b[n > 0 ? n : 0] = 0;
  for (char *p = b; (p = strstr(p, "ucos.admin=")); p++) if ((p == b || p[-1] == ' ') && p[11] == '1') return 1;
  return 0;
}
static void t_nnp(void) {
  if (!admin_session()) { printf("  info  no_new_privs with a set-user-ID program: needs --admin, skipped\n"); return; }
  int in = open("/bin/proctest", O_RDONLY), out = open("/tmp/proctest-suid", O_WRONLY | O_CREAT | O_TRUNC, 0755);
  char buf[4096];
  int k;
  while (in >= 0 && out >= 0 && (k = read(in, buf, sizeof buf)) > 0) write(out, buf, k);
  close(in); close(out);
  chmod("/tmp/proctest-suid", 04755);
  CHECK("admin session: a set-user-ID root program runs as root, not dumpable", exit_of(run("child-nnp", "0")) == 0);
  CHECK("PR_SET_NO_NEW_PRIVS: the same program keeps the caller's uid", exit_of(run("child-nnp", "1")) == 3);
  { char *av[] = {"proctest", "child-nnpx", "/tmp/proctest-suid", 0};
    CHECK("exec of a set-user-ID program: not dumpable, no parent-death signal", exit_of(spawn("/bin/proctest", av, 0, 0)) == 0); }
  { char *av[] = {"proctest", "child-nnpx", "/bin/proctest", 0};
    CHECK("exec of an ordinary program: dumpable, the parent-death signal kept", exit_of(spawn("/bin/proctest", av, 0, 0)) == 7); }
  unlink("/tmp/proctest-suid");
}

static void t_misc(void) {
  printf("getlogin, fexecve\n");
  setenv("LOGNAME", "tester", 1);
  char b[8];
  CHECK("getlogin is $LOGNAME", getlogin() && !strcmp(getlogin(), "tester"));
  CHECK("getlogin_r: ERANGE for a short buffer, then the name", getlogin_r(b, 4) == ERANGE && getlogin_r(b, sizeof b) == 0 && !strcmp(b, "tester"));
  CHECK("fexecve runs the program behind a descriptor", exit_of(run("child-fexec", 0)) == 9);
  errno = 0;
  CHECK("fexecve(-1): EBADF", fexecve(-1, (char *[]){"x", 0}, environ) < 0 && errno == EBADF);
}

/* ---- "proctest bench": ns per call, best batch and the cold first batch (docs/PERFORMANCE.md section 14) ---- */
static double wall_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static volatile long sink;
#define BATCH 20000
#define BENCH(name, expr) static __attribute__((noinline)) double b_##name(int n) { double t = wall_ms(); for (int i = 0; i < n; i++) sink += (long)(expr); return wall_ms() - t; }
static struct rusage bru; static struct tms btms; static struct rlimit brl; static siginfo_t bsi; static struct sched_param bsp;
BENCH(getppid, getppid())
BENCH(getsid, getsid(0))
BENCH(getpriority, getpriority(PRIO_PROCESS, 0))
BENCH(getpriority_pgrp, getpriority(PRIO_PGRP, 0))
BENCH(times, times(&btms))
BENCH(getrusage, getrusage(RUSAGE_SELF, &bru))
BENCH(getrlimit, getrlimit(RLIMIT_NOFILE, &brl))
BENCH(sched_getparam, sched_getparam(0, &bsp))
BENCH(waitid_echild, waitid(P_ALL, 0, &bsi, WEXITED | WNOHANG))
static void bench_one(const char *name, double (*f)(int)) {
  double cold = f(200) * 1e6 / 200, best = 1e30;
  for (int r = 0; r < 30; r++) { double t = f(BATCH) * 1e6 / BATCH; if (t < best) best = t; }
  printf("  bench %-18s best %7.1f ns   cold %7.1f ns\n", name, best, cold);
}
static int bench(void) {
  bench_one("getppid", b_getppid); bench_one("getsid", b_getsid); bench_one("getpriority", b_getpriority);
  bench_one("getpriority(PGRP)", b_getpriority_pgrp); bench_one("times", b_times); bench_one("getrusage", b_getrusage);
  bench_one("getrlimit", b_getrlimit); bench_one("sched_getparam", b_sched_getparam); bench_one("waitid ECHILD", b_waitid_echild);
  return 0;
}

int main(int argc, char **argv) {
  if (argc > 1 && !strncmp(argv[1], "child-", 6)) return child(argc, argv);
  if (argc > 1 && !strcmp(argv[1], "bench")) return bench();
  setvbuf(stdout, 0, _IOLBF, 0);
  printf("proctest: processes and resources\n");
  t_getsid();
  t_waitid();
  t_usage();
  t_limits();
  t_prio();
  t_prctl();
  t_misc();
  t_nnp();
  printf("proctest: %d checks, %d failed\n", checks, fails);
  return fails != 0;
}
