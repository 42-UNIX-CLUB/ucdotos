// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity driver: runs the cases (test), times the calls that passed (bench), and
 * serves as its own child helper. See sp.h for the rules and tools/sysparity/run.mjs
 * for the runner that compares UC.OS with Linux.
 *
 *   sysparity list                         every call and case, one per line
 *   sysparity test [--only CALL,...] [--after CALL/NAME]
 *   sysparity bench [--only CALL,...] [--ms MS]
 *   sysparity --child MODE ARG             (used by the cases)
 *
 * Output lines: "S call/name" before a case runs, "C call name facts..." after it,
 * "N text" notes, "B\t..." bench rows, "D" when everything ran. Builds for UC.OS and
 * natively on Linux (cc -O2 bin/sysparity/[a-z]*.c). */
#include "sp.h"
#include <stdarg.h>
#include <spawn.h>

volatile long sp_sink;
static const struct tcase *areas[] = {cases_memory, cases_threads, cases_signals, cases_processes,
                                      cases_time, cases_files, cases_ipc, cases_linuxonly};
static const struct tbench *bareas[] = {bench_memory, bench_threads, bench_signals, bench_processes,
                                        bench_time, bench_files, bench_ipc, bench_linuxonly};
static const struct tchild *careas[] = {children_memory, children_threads, children_signals, children_processes,
                                        children_time, children_files, children_ipc, children_linuxonly};
#define NAREAS (int)(sizeof areas / sizeof areas[0])

/* ---------- errno names ---------- */
/* by number, so that a C library missing a name still builds: Linux's generic values (the same on x86_64) */
static const struct { int e; const char *n; } enames[] = {
  {1, "EPERM"}, {2, "ENOENT"}, {3, "ESRCH"}, {4, "EINTR"}, {5, "EIO"}, {6, "ENXIO"},
  {7, "E2BIG"}, {8, "ENOEXEC"}, {9, "EBADF"}, {10, "ECHILD"}, {11, "EAGAIN"}, {12, "ENOMEM"},
  {13, "EACCES"}, {14, "EFAULT"}, {15, "ENOTBLK"}, {16, "EBUSY"}, {17, "EEXIST"}, {18, "EXDEV"},
  {19, "ENODEV"}, {20, "ENOTDIR"}, {21, "EISDIR"}, {22, "EINVAL"}, {23, "ENFILE"}, {24, "EMFILE"},
  {25, "ENOTTY"}, {26, "ETXTBSY"}, {27, "EFBIG"}, {28, "ENOSPC"}, {29, "ESPIPE"}, {30, "EROFS"},
  {31, "EMLINK"}, {32, "EPIPE"}, {33, "EDOM"}, {34, "ERANGE"}, {35, "EDEADLK"}, {36, "ENAMETOOLONG"},
  {37, "ENOLCK"}, {38, "ENOSYS"}, {39, "ENOTEMPTY"}, {40, "ELOOP"}, {42, "ENOMSG"}, {43, "EIDRM"},
  {60, "ENOSTR"}, {61, "ENODATA"}, {62, "ETIME"}, {75, "EOVERFLOW"}, {77, "EBADFD"}, {84, "EILSEQ"},
  {88, "ENOTSOCK"}, {89, "EDESTADDRREQ"}, {90, "EMSGSIZE"}, {91, "EPROTOTYPE"}, {92, "ENOPROTOOPT"}, {93, "EPROTONOSUPPORT"},
  {94, "ESOCKTNOSUPPORT"}, {95, "EOPNOTSUPP"}, {97, "EAFNOSUPPORT"}, {98, "EADDRINUSE"}, {99, "EADDRNOTAVAIL"}, {103, "ECONNABORTED"},
  {104, "ECONNRESET"}, {105, "ENOBUFS"}, {106, "EISCONN"}, {107, "ENOTCONN"}, {108, "ESHUTDOWN"}, {110, "ETIMEDOUT"},
  {111, "ECONNREFUSED"}, {113, "EHOSTUNREACH"}, {114, "EALREADY"}, {115, "EINPROGRESS"}, {116, "ESTALE"}, {122, "EDQUOT"},
  {125, "ECANCELED"}, {512, "ERESTARTSYS"}, {524, "ENOTSUPP"},
};
const char *errname(int e) {
  static char buf[16];
  for (unsigned i = 0; i < sizeof enames / sizeof enames[0]; i++) if (enames[i].e == e) return enames[i].n;
  snprintf(buf, sizeof buf, "E%d", e);
  return buf;
}

/* ---------- the current case's line ---------- */
static char line[4096];
static int llen;
static void add(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  if (llen < (int)sizeof line - 1) {
    int n = vsnprintf(line + llen, sizeof line - llen, fmt, ap);
    if (n > 0) llen += n;
    if (llen > (int)sizeof line - 1) llen = sizeof line - 1;
  }
  va_end(ap);
}
void T_ret(const char *k, long r) { if (r < 0) add(" %s=%s", k, errname((int)-r)); else add(" %s=%ld", k, r); }
void T_ok(const char *k, long r) { if (r < 0) add(" %s=%s", k, errname((int)-r)); else add(" %s=ok", k); }
void T_val(const char *k, long long v) { add(" %s=%lld", k, v); }
void T_bool(const char *k, int b) { add(" %s=%s", k, b ? "yes" : "no"); }
void T_str(const char *k, const char *s) {
  char b[256];
  int i = 0;
  for (; s && s[i] && i < (int)sizeof b - 1; i++) b[i] = (s[i] == ' ' || s[i] == '=' || s[i] == '\n' || s[i] == '\t') ? '_' : s[i];
  b[i] = 0;
  add(" %s=%s", k, b);
}
void T_note(const char *fmt, ...) {
  char b[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  printf("N %s\n", b);
  fflush(stdout);
}

/* ---------- helpers ---------- */
static char self[512];
const char *sp_self(void) { return self; }
long sp_child(const char *mode, const char *arg) {
  char *argv[] = {self, "--child", (char *)mode, (char *)(arg ? arg : "0"), 0};
  pid_t pid;
  int e = posix_spawn(&pid, self, 0, 0, argv, 0);
  return e ? -e : pid;
}
long sp_reap(long pid, int *status) { int st = 0; long r = sc(SYS_wait4, pid, &st, 0, 0); if (status) *status = st; return r; }
int sp_mkfile(const char *name, const char *data) {
  long fd = sc(SYS_openat, AT_FDCWD, name, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return (int)fd;
  long n = data ? (long)strlen(data) : 0;
  long w = n ? sc(SYS_write, fd, data, n) : 0;
  sc(SYS_close, fd);
  return w < 0 ? (int)w : w != n ? -EIO : 0;
}
double sp_now_ns(int clock) {
  struct timespec ts;
  if (clock_gettime(clock, &ts) < 0) clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int child_main(const char *mode, const char *arg) {
  for (int a = 0; a < NAREAS; a++)
    for (const struct tchild *c = careas[a]; c->mode; c++) if (!strcmp(c->mode, mode)) return c->fn(arg);
  long v = atol(arg);
  if (!strcmp(mode, "exit")) return (int)v;
  if (!strcmp(mode, "sleep")) { struct timespec ts = {v / 1000, (v % 1000) * 1000000L}; nanosleep(&ts, 0); return 0; }
  if (!strcmp(mode, "pause")) { for (;;) pause(); }
  if (!strcmp(mode, "setsid")) { long s = sc(SYS_setsid); struct timespec ts = {v / 1000, (v % 1000) * 1000000L}; nanosleep(&ts, 0); return s < 0 ? 1 : 0; }
  if (!strcmp(mode, "kill")) { sc(SYS_kill, sc(SYS_getpid), v); return 99; }
  return 127;
}

/* ---------- state reset between cases ---------- */
static int fd_base;
static char workdir[600];
static void reset_state(void) {
  for (int fd = fd_base; fd < 256; fd++) sc(SYS_close, fd);
  /* a signal a case left pending must not kill the driver: setting SIG_IGN discards it
   * (POSIX), then the default comes back, and only then is the mask cleared */
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = SIG_IGN;
  for (int s = 1; s < 65; s++) if (s != SIGKILL && s != SIGSTOP) sigaction(s, &sa, 0);
  sa.sa_handler = SIG_DFL;
  for (int s = 1; s < 65; s++) if (s != SIGKILL && s != SIGSTOP) sigaction(s, &sa, 0);
  sigset_t none;
  sigemptyset(&none);
  sigprocmask(SIG_SETMASK, &none, 0);
  struct { void *sp; int flags; size_t size; } ss = {0, 2 /* SS_DISABLE */, 0}; /* stack_t, the same layout on both */
  sc(SYS_sigaltstack, &ss, 0);
  struct itimerval z;
  memset(&z, 0, sizeof z);
  setitimer(ITIMER_REAL, &z, 0);
  int st;
  for (int i = 0; i < 64 && sc(SYS_wait4, -1, &st, WNOHANG, 0) > 0; i++) {}
  sc(SYS_umask, 022);
  if (chdir(workdir) < 0) {}
}

static int listed(const char *only, const char *name) {
  if (!only) return 1;
  size_t l = strlen(name);
  for (const char *p = only; (p = strstr(p, name)); p += l)
    if ((p == only || p[-1] == ',') && (p[l] == 0 || p[l] == ',')) return 1;
  return 0;
}

static int run_tests(const char *only, const char *after) {
  int skipping = after != 0, n = 0;
  for (int a = 0; a < NAREAS; a++)
    for (const struct tcase *c = areas[a]; c->call; c++) {
      char id[160];
      snprintf(id, sizeof id, "%s/%s", c->call, c->name);
      if (skipping) { if (!strcmp(id, after)) skipping = 0; continue; }
      if (!listed(only, c->call)) continue;
      char dir[700];
      snprintf(dir, sizeof dir, "%s/c%d", workdir, ++n);
      mkdir(dir, 0755);
      if (chdir(dir) < 0) { printf("C %s %s setup=%s\n", c->call, c->name, errname(errno)); continue; }
      printf("S %s\n", id);
      fflush(stdout);
      llen = 0;
      line[0] = 0;
      c->fn();
      printf("C %s %s%s\n", c->call, c->name, line);
      fflush(stdout);
      reset_state();
    }
  printf("D\n");
  return 0;
}

/* ---------- bench: the method of bin/sysbench.c (best batch, cold first batch) ---------- */
static double res_ns;
static void run_bench(const struct tbench *b, double ms) {
  if (b->setup && b->setup()) { printf("B\t%s\t%s\tsetup-failed\n", b->call, b->label); fflush(stdout); return; }
  const int clk = CLOCK_PROCESS_CPUTIME_ID;
  double min_batch = 200 * res_ns > 1e6 ? 200 * res_ns : 1e6;
  long n = 200;
  double t0 = sp_now_ns(clk);
  int fail = b->fn(n);
  double t = sp_now_ns(clk) - t0;
  double first = t >= 20 * res_ns ? t / n : -1;
  while (!fail && t < min_batch && n < (1L << 30)) {
    n = t > 0 && min_batch / t < 8 ? (long)(n * (min_batch / t) * 1.1) + 1 : n * 4;
    t0 = sp_now_ns(clk);
    fail = b->fn(n);
    t = sp_now_ns(clk) - t0;
  }
  double best = 1e300, total = 0;
  long calls = 0;
  int batches = 0;
  while (!fail && (total < ms * 1e6 || batches < 3)) {
    t0 = sp_now_ns(clk);
    fail = b->fn(n);
    t = sp_now_ns(clk) - t0;
    total += t; calls += n; batches++;
    if (t > 0 && t / n < best) best = t / n;
  }
  if (b->done) b->done();
  if (fail) printf("B\t%s\t%s\tfailed\n", b->call, b->label);
  else printf("B\t%s\t%s\tok\t%.3f\t%.3f\t%.3f\t%ld\t%d\n", b->call, b->label, best, first, total / calls, n, batches);
  fflush(stdout);
}
static int run_benches(const char *only, double ms) {
  double start = sp_now_ns(CLOCK_PROCESS_CPUTIME_ID), prev = start, best = 1e18;
  for (long i = 0; i < 200000000L; i++) {
    double t = sp_now_ns(CLOCK_PROCESS_CPUTIME_ID);
    if (t != prev) { if (t - prev < best) best = t - prev; prev = t; }
    if (t - start >= 5e6 && best < 1e18) break;
  }
  res_ns = best;
  printf("N clock_resolution_ns %.1f\n", res_ns);
  for (int a = 0; a < NAREAS; a++)
    for (const struct tbench *b = bareas[a]; b->call; b++) {
      if (!listed(only, b->call)) continue;
      if (chdir(workdir) < 0) {}
      run_bench(b, ms);
      reset_state();
    }
  printf("D\n");
  return 0;
}

int main(int argc, char **argv) {
  if (argc >= 4 && !strcmp(argv[1], "--child")) return child_main(argv[2], argv[3]);
#ifdef __wasm__
  snprintf(self, sizeof self, "/bin/sysparity");
#else
  long l = readlink("/proc/self/exe", self, sizeof self - 1);
  self[l > 0 ? l : 0] = 0;
#endif
  const char *cmd = argc > 1 ? argv[1] : "test", *only = 0, *after = 0;
  double ms = 300;
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i];
    else if (!strcmp(argv[i], "--after") && i + 1 < argc) after = argv[++i];
    else if (!strcmp(argv[i], "--ms") && i + 1 < argc) ms = atof(argv[++i]);
    else { fprintf(stderr, "usage: sysparity list | test [--only CALL,...] [--after CALL/NAME] | bench [--only CALL,...] [--ms MS]\n"); return 2; }
  }
  if (!strcmp(cmd, "list")) {
    for (int a = 0; a < NAREAS; a++) for (const struct tcase *c = areas[a]; c->call; c++) printf("%s/%s\n", c->call, c->name);
    return 0;
  }
  /* a fresh directory for this run: $SP_DIR (the native runner sets it) or /tmp */
  const char *base = getenv("SP_DIR");
  snprintf(workdir, sizeof workdir, "%s/sp.%ld", base && *base ? base : "/tmp", (long)sc(SYS_getpid));
  if (mkdir(workdir, 0755) < 0 || chdir(workdir) < 0) { fprintf(stderr, "sysparity: cannot make %s: %s\n", workdir, strerror(errno)); return 1; }
  fd_base = (int)sc(SYS_dup, 0);
  if (fd_base > 0) sc(SYS_close, fd_base);
  if (fd_base < 3) fd_base = 3;
  setvbuf(stdout, 0, _IOFBF, 8192);
  if (!strcmp(cmd, "test")) return run_tests(only, after);
  if (!strcmp(cmd, "bench")) return run_benches(only, ms);
  fprintf(stderr, "sysparity: unknown command %s\n", cmd);
  return 2;
}
