// SPDX-License-Identifier: GPL-2.0-or-later
/* What signals cost, and what reaching a program that makes no system call would cost.
 *   node tools/run.mjs --init=/bin/sigbench          (also /bin/sigbenchf: the same code
 *                                                     through the fork stack transform)
 * Method of docs/PERFORMANCE.md section 4: every timed loop is a noinline function, batches
 * of at least 20 ms, best of 16 batches; the first (cold) batch is printed too.
 * Part 1, loops: a tight loop with nothing, then with each kind of check a compiler pass
 * could put at a loop's back edge so that a signal (or the time slice) reaches it.
 * Part 2, signals: a handler run, sigqueue, sigtimedwait, a ping-pong between processes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <sys/wait.h>

static double now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec; }
#define BATCH __attribute__((noinline))
static volatile unsigned long long sink;

/* time fn(n) per unit: grow n until a batch takes 20 ms, then best of 16 */
static void bench(const char *name, const char *unit, int (*fn)(long), long n0) {
  long n = n0;
  double t0 = now_ns();
  fn(n);
  double cold = (now_ns() - t0) / (double)n;
  for (;;) { t0 = now_ns(); fn(n); double dt = now_ns() - t0; if (dt >= 20e6 || n > (1l << 30)) break; n *= 2; }
  double best = 1e30;
  for (int b = 0; b < 16; b++) { t0 = now_ns(); fn(n); double dt = (now_ns() - t0) / (double)n; if (dt < best) best = dt; }
  printf("  %-52s %9.2f %s   cold %9.2f\n", name, best, unit, cold);
}

/* ---- part 1: loops ---- */
/* the poll a compiler pass would insert: a counter in a wasm global of its own */
__asm__(".globaltype poll_ctr, i32\npoll_ctr:\n");
static inline int ctr_dec(void) { int v; __asm__ volatile("global.get poll_ctr\n\ti32.const 1\n\ti32.sub\n\tlocal.tee %0\n\tglobal.set poll_ctr" : "=r"(v)); return v; }
static inline void ctr_set(int v) { __asm__ volatile("local.get %0\n\tglobal.set poll_ctr" : : "r"(v)); }
static volatile int pending_word; /* what a kernel on another thread would set */
static long slow_calls;
static __attribute__((noinline)) void poll_slow(void) { slow_calls++; }
static __attribute__((noinline)) void poll_kernel(void) { slow_calls++; getppid(); } /* enter the kernel: the slice check and signals run there */

#define LCG(x) ((x) * 6364136223846793005ull + 1442695040888963407ull)
BATCH static int l_plain(long n) { unsigned long long x = sink, s = 0; for (long i = 0; i < n; i++) { x = LCG(x); s ^= x >> 33; } sink = s; return 0; }
BATCH static int l_ctr(long n) {
  unsigned long long x = sink, s = 0;
  for (long i = 0; i < n; i++) { x = LCG(x); s ^= x >> 33; if (__builtin_expect(ctr_dec() == 0, 0)) { ctr_set(65536); poll_slow(); } }
  sink = s; return 0;
}
BATCH static int l_ctr_kernel(long n) { /* the same, entering the kernel every 4,096 iterations */
  unsigned long long x = sink, s = 0;
  for (long i = 0; i < n; i++) { x = LCG(x); s ^= x >> 33; if (__builtin_expect(ctr_dec() == 0, 0)) { ctr_set(4096); poll_kernel(); } }
  sink = s; return 0;
}
BATCH static int l_ctr_kernel64k(long n) { /* the same, every 65,536 iterations */
  unsigned long long x = sink, s = 0;
  for (long i = 0; i < n; i++) { x = LCG(x); s ^= x >> 33; if (__builtin_expect(ctr_dec() == 0, 0)) { ctr_set(65536); poll_kernel(); } }
  sink = s; return 0;
}
/* a counter in a local of the function (a register): a pass can do this per function, at
 * the price of starting the count again at each call */
BATCH static int l_local(long n) {
  unsigned long long x = sink, s = 0;
  int c = 65536;
  for (long i = 0; i < n; i++) { x = LCG(x); s ^= x >> 33; if (__builtin_expect(--c == 0, 0)) { c = 65536; poll_slow(); } }
  sink = s; return 0;
}
BATCH static int l_flag(long n) {
  unsigned long long x = sink, s = 0;
  for (long i = 0; i < n; i++) { x = LCG(x); s ^= x >> 33; if (__builtin_expect(pending_word, 0)) poll_slow(); }
  sink = s; return 0;
}
#ifdef __wasm_atomics__
BATCH static int l_atomic(long n) {
  unsigned long long x = sink, s = 0;
  for (long i = 0; i < n; i++) { x = LCG(x); s ^= x >> 33; if (__builtin_expect(__atomic_load_n(&pending_word, __ATOMIC_RELAXED), 0)) poll_slow(); }
  sink = s; return 0;
}
#endif
/* a loop that calls a small function each time: where a stack transform adds its cost */
static __attribute__((noinline)) unsigned long long step(unsigned long long x) { return LCG(x); }
BATCH static int l_call(long n) { unsigned long long x = sink, s = 0; for (long i = 0; i < n; i++) { x = step(x); s ^= x >> 33; } sink = s; return 0; }
/* memory-bound: sum a 256 KiB array */
static unsigned arr[65536];
BATCH static int l_mem(long n) { unsigned s = 0; for (long i = 0; i < n; i++) s += arr[(i * 9973) & 65535]; sink = s; return 0; }
BATCH static int l_mem_ctr(long n) {
  unsigned s = 0;
  for (long i = 0; i < n; i++) { s += arr[(i * 9973) & 65535]; if (__builtin_expect(ctr_dec() == 0, 0)) { ctr_set(65536); poll_slow(); } }
  sink = s; return 0;
}

/* ---- part 2: signals ---- */
static volatile int hits;
static void on_sig(int s) { (void)s; hits++; }
static void on_info(int s, siginfo_t *si, void *c) { (void)s; (void)c; hits += si->si_value.sival_int; }
BATCH static int s_getppid(long n) { for (long i = 0; i < n; i++) sink += getppid(); return 0; }
BATCH static int s_raise(long n) { for (long i = 0; i < n; i++) kill(getpid(), SIGUSR1); return 0; }
BATCH static int s_raise_masked(long n) { /* blocked: the kill only makes it pending once */
  for (long i = 0; i < n; i++) kill(getpid(), SIGUSR2); return 0;
}
#ifdef SYS_rt_sigtimedwait
BATCH static int s_sigqueue(long n) { union sigval v; v.sival_int = 1; for (long i = 0; i < n; i++) sigqueue(getpid(), SIGRTMIN, v); return 0; }
BATCH static int s_queue_take(long n) { /* queue to oneself while blocked, then take it */
  union sigval v; v.sival_int = 1; sigset_t s; sigemptyset(&s); sigaddset(&s, SIGRTMIN + 1);
  struct timespec z = {0, 0}; siginfo_t si;
  for (long i = 0; i < n; i++) { sigqueue(getpid(), SIGRTMIN + 1, v); sigtimedwait(&s, &si, &z); }
  return 0;
}
BATCH static int s_poll_empty(long n) { /* sigtimedwait with a zero timeout and nothing there */
  sigset_t s; sigemptyset(&s); sigaddset(&s, SIGRTMIN + 2); struct timespec z = {0, 0};
  for (long i = 0; i < n; i++) sigtimedwait(&s, 0, &z);
  return 0;
}
static pid_t peer;
BATCH static int s_pingpong(long n) { /* sigqueue to the peer, sigwaitinfo for its answer */
  union sigval v; v.sival_int = 0; sigset_t s; sigemptyset(&s); sigaddset(&s, SIGRTMIN + 3); siginfo_t si;
  for (long i = 0; i < n; i++) { sigqueue(peer, SIGRTMIN + 3, v); sigwaitinfo(&s, &si); }
  return 0;
}
static int pong(pid_t parent) {
  sigset_t s; sigemptyset(&s); sigaddset(&s, SIGRTMIN + 3); sigprocmask(SIG_BLOCK, &s, 0);
  union sigval v; v.sival_int = 0; siginfo_t si;
  sigqueue(parent, SIGRTMIN + 3, v); /* ready: from now on a signal waits for us */
  for (;;) { if (sigwaitinfo(&s, &si) < 0) return 1; if (si.si_value.sival_int < 0) return 0; sigqueue(parent, SIGRTMIN + 3, v); }
}
#endif
static int pa[2], pb[2];
BATCH static int s_pipe_pingpong(long n) { char c = 0; for (long i = 0; i < n; i++) { write(pa[1], &c, 1); read(pb[0], &c, 1); } return 0; }

int main(int argc, char **argv) {
#ifdef SYS_rt_sigtimedwait
  if (argc > 2 && !strcmp(argv[1], "pong")) return pong(atoi(argv[2]));
#endif
#ifdef SIGBENCH_FORK
  if (argc > 9) return fork(); /* never: only links fork() for the transform */
#endif
  if (argc > 1 && !strcmp(argv[1], "pipe-pong")) { char c; while (read(0, &c, 1) == 1) write(1, &c, 1); return 0; }
  for (int i = 0; i < 65536; i++) arr[i] = (unsigned)i * 2654435761u;
  ctr_set(65536);
  printf("sigbench: per iteration or per call; best of 16 batches of at least 20 ms\n");
  printf(" loops (a back-edge check is what a compiler pass would add so a signal can reach a loop):\n");
  bench("tight loop, nothing added", "ns", l_plain, 1 << 16);
  bench("+ counter in a wasm global, slow path every 65,536", "ns", l_ctr, 1 << 16);
  bench("+ counter, getppid every 4,096 iterations", "ns", l_ctr_kernel, 1 << 16);
  bench("+ counter, getppid every 65,536 iterations", "ns", l_ctr_kernel64k, 1 << 16);
  bench("+ counter in a local, slow path every 65,536", "ns", l_local, 1 << 16);
  bench("+ load of a pending word in memory", "ns", l_flag, 1 << 16);
#ifdef __wasm_atomics__
  bench("+ atomic load of a pending word", "ns", l_atomic, 1 << 16);
#endif
  bench("loop calling a small function", "ns", l_call, 1 << 16);
  bench("memory-bound loop (256 KiB array)", "ns", l_mem, 1 << 16);
  bench("memory-bound loop + counter", "ns", l_mem_ctr, 1 << 16);
  printf(" signals:\n");
  bench("getppid", "ns", s_getppid, 1 << 12);
  struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_sig; sigaction(SIGUSR1, &sa, 0);
  bench("kill(self) + handler run", "ns", s_raise, 1 << 10);
  sigaction(SIGUSR2, &sa, 0);
  sigset_t m; sigemptyset(&m); sigaddset(&m, SIGUSR2); sigprocmask(SIG_BLOCK, &m, 0);
  bench("kill(self) of a blocked signal", "ns", s_raise_masked, 1 << 10);
#ifdef SYS_rt_sigtimedwait
  memset(&sa, 0, sizeof sa); sa.sa_sigaction = on_info; sa.sa_flags = SA_SIGINFO; sigaction(SIGRTMIN, &sa, 0);
  bench("sigqueue(self) + SA_SIGINFO handler run", "ns", s_sigqueue, 1 << 10);
  sigemptyset(&m); sigaddset(&m, SIGRTMIN + 1); sigaddset(&m, SIGRTMIN + 2); sigaddset(&m, SIGRTMIN + 3); sigprocmask(SIG_BLOCK, &m, 0);
  bench("sigqueue(self), blocked, + sigtimedwait takes it", "ns", s_queue_take, 1 << 10);
  bench("sigtimedwait, zero timeout, nothing pending", "ns", s_poll_empty, 1 << 10);
  char me[16]; snprintf(me, sizeof me, "%d", getpid());
  char *av[] = {argv[0], "pong", me, 0};
  peer = spawn("/proc/self/exe", av, 0, 0);
  if (peer < 0) { char path[64]; snprintf(path, sizeof path, "/bin/%s", strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0]); peer = spawn(path, av, 0, 0); }
  { sigset_t r; sigemptyset(&r); sigaddset(&r, SIGRTMIN + 3); siginfo_t si; sigwaitinfo(&r, &si); } /* its ready signal */
  bench("round trip: sigqueue + sigwaitinfo, two processes", "us", s_pingpong, 64);
  { union sigval v; v.sival_int = -1; sigqueue(peer, SIGRTMIN + 3, v); int st; waitpid(peer, &st, 0); }
#endif
  pipe(pa); pipe(pb);
  { char *av2[] = {argv[0], "pipe-pong", 0}; int map[3] = {pa[0], pb[1], -1};
    pid_t p = spawn("/proc/self/exe", av2, 0, map);
    if (p < 0) { char path[64]; snprintf(path, sizeof path, "/bin/%s", strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0]); p = spawn(path, av2, 0, map); }
    close(pa[0]); close(pb[1]);
    bench("round trip: 1-byte pipe write + read, two processes", "us", s_pipe_pingpong, 64);
    close(pa[1]); int st; waitpid(p, &st, 0); }
  printf("sigbench: done (%ld slow-path calls, %d handler hits)\n", slow_calls, hits);
  return 0;
}
