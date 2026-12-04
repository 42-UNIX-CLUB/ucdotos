// SPDX-License-Identifier: GPL-2.0-or-later
/* Behaviour check for the limit enforcement prototype (research/prototypes/limit-enforcement).
 * Not part of the system: copy it to bin/ of a tree with the patch applied. Start it as pid 1:
 *   node tools/run.mjs --build=B --init=/bin/enftest
 * Each line prints what Linux answers (from the Linux manual pages, not from a run on Linux)
 * and what this kernel answered: "same" or "DIFFERS".
 * Modes used as children: "cpu", "xcpu", "nproc", "exit". "ENFDBG=1 enftest xcpu" (from a
 * shell) prints the CPU limit and, every 100 ms of CPU, how many SIGXCPU it has caught. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/wait.h>
#include <sys/resource.h>

static int differs;
static void report(const char *what, const char *linux_says, int ok, const char *got) {
  if (!ok) differs++;
  printf("  %-7s %s: Linux %s, here %s\n", ok ? "same" : "DIFFERS", what, linux_says, got);
}
static char buf[64];
static const char *res(long r, int e) { if (r < 0) snprintf(buf, sizeof buf, "-1 errno %d (%s)", e, strerror(e)); else snprintf(buf, sizeof buf, "%ld", r); return buf; }

static double cpu_ms(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static volatile int nxcpu;
static void on_xcpu(int s) { (void)s; nxcpu++; }

static int nproc_child(void *a) { (void)a; return 0; }

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "cpu")) { /* RLIMIT_CPU: soft 1 s, hard 2 s, then spin */
    signal(SIGXCPU, on_xcpu);
    struct rlimit r = {1, 2};
    if (setrlimit(RLIMIT_CPU, &r)) return 200;
    double end = cpu_ms() + 5000;
    while (cpu_ms() < end) getppid();
    return 100 + (nxcpu > 99 ? 99 : nxcpu); /* reached only if never killed */
  }
  if (argc > 1 && !strcmp(argv[1], "xcpu")) { /* RLIMIT_CPU soft 1 s, hard 10 s: count SIGXCPU in 1.5 s */
    signal(SIGXCPU, on_xcpu);
    struct rlimit r = {1, 10};
    if (setrlimit(RLIMIT_CPU, &r)) return 255;
    if (getenv("ENFDBG")) { struct rlimit g; getrlimit(RLIMIT_CPU, &g); fprintf(stderr, "xcpu: limit %llu / %llu\n", (unsigned long long)g.rlim_cur, (unsigned long long)g.rlim_max); }
    double end = cpu_ms() + 1500, next = 0;
    while (cpu_ms() < end) { getppid(); if (getenv("ENFDBG") && cpu_ms() > next) { fprintf(stderr, "xcpu: cpu %.0f ms, %d SIGXCPU\n", cpu_ms(), nxcpu); next = cpu_ms() + 100; } }
    return nxcpu > 254 ? 254 : nxcpu;
  }
  if (argc > 1 && !strcmp(argv[1], "nproc")) { /* RLIMIT_NPROC as uid 1000 */
    if (setgid(1000) || setuid(1000)) return 250;
    struct rlimit r = {1, 1}; /* this process is the only one of uid 1000 */
    if (setrlimit(RLIMIT_NPROC, &r)) return 251;
    char *av[] = {"enftest", "exit", 0};
    errno = 0;
    pid_t c = spawn("/bin/enftest", av, 0, 0);
    int bits = 0;
    if (c < 0 && errno == EAGAIN) bits |= 1; else if (c > 0) waitpid(c, 0, 0);
    errno = 0;
    pid_t f = fork_call(nproc_child, 0);
    if (f < 0 && errno == EAGAIN) bits |= 2; else if (f > 0) waitpid(f, 0, 0);
    return bits;
  }
  if (argc > 1 && !strcmp(argv[1], "exit")) return 0;

  printf("enftest: limit enforcement prototype\n");
  /* RLIMIT_NOFILE, soft 16 */
  struct rlimit r = {16, 64};
  setrlimit(RLIMIT_NOFILE, &r);
  int last = -1, e = 0;
  for (;;) { int fd = dup(0); if (fd < 0) { e = errno; break; } last = fd; }
  snprintf(buf, sizeof buf, "last fd %d, then errno %d (%s)", last, e, strerror(e));
  report("dup until it fails, soft limit 16", "last fd 15, then EMFILE", last == 15 && e == EMFILE, buf);
  long x = fcntl(0, F_DUPFD, 20); e = errno;
  report("fcntl(0, F_DUPFD, 20)", "EINVAL", x < 0 && e == EINVAL, res(x, e));
  x = dup2(0, 20); e = errno;
  report("dup2(0, 20)", "EBADF", x < 0 && e == EBADF, res(x, e));
  for (int i = 3; i <= 15; i++) close(i);
  x = open("/", O_RDONLY); e = errno;
  report("open after closing, below the limit", "a descriptor", x >= 0, res(x, e));
  if (x >= 0) close(x);
  r.rlim_cur = 64; setrlimit(RLIMIT_NOFILE, &r);

  /* RLIMIT_CPU */
  char *av[] = {"enftest", "cpu", 0};
  pid_t c = spawn("/bin/enftest", av, 0, 0);
  int st = 0;
  waitpid(c, &st, 0);
  struct rusage ru; getrusage(RUSAGE_CHILDREN, &ru);
  double used = ru.ru_utime.tv_sec * 1e3 + ru.ru_utime.tv_usec / 1e3;
  snprintf(buf, sizeof buf, "%s %d after %.0f ms of CPU", WIFSIGNALED(st) ? "killed by signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st), used);
  report("child with CPU soft 1 s, hard 2 s, spinning", "SIGXCPU at 1 s, killed by SIGKILL at 2 s", WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, buf);

  char *xv[] = {"enftest", "xcpu", 0};
  c = spawn("/bin/enftest", xv, 0, 0);
  st = 0; waitpid(c, &st, 0);
  if (WIFEXITED(st)) snprintf(buf, sizeof buf, "%d", WEXITSTATUS(st)); else snprintf(buf, sizeof buf, "child killed by signal %d", WIFSIGNALED(st) ? WTERMSIG(st) : -1);
  report("SIGXCPU signals received in 1.5 s of CPU, soft 1 s", "1 (then one per second)", WIFEXITED(st) && WEXITSTATUS(st) == 1, buf);

  /* RLIMIT_NPROC */
  char *nv[] = {"enftest", "nproc", 0};
  c = spawn("/bin/enftest", nv, 0, 0);
  st = 0; waitpid(c, &st, 0);
  int bits = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  report("uid 1000, NPROC 1: spawn", "EAGAIN", bits >= 0 && bits < 250 && (bits & 1), bits >= 250 || bits < 0 ? "setup failed" : (bits & 1) ? "EAGAIN" : "succeeded");
  report("uid 1000, NPROC 1: fork_call", "EAGAIN (fork)", bits >= 0 && bits < 250 && (bits & 2), bits >= 250 || bits < 0 ? "setup failed" : (bits & 2) ? "EAGAIN" : "succeeded");

  printf("enftest: %d lines differ from Linux\n", differs);
  return 0;
}
