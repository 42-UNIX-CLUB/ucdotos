// SPDX-License-Identifier: GPL-2.0-or-later
/* Prototype: green threads as several JSPI stacks on one instance (gt.mjs is the host).
 * The futex and the scheduler are stand-ins written in JavaScript for the kernel. */
#define IMP(n) __attribute__((import_module("host"), import_name(n)))
IMP("syscall_spawn") int h_spawn(int fn, int arg, int stack_top, int tls);
IMP("futex_wait") int h_futex_wait(int *addr, int val);   /* 0 if it must block, -11 if *addr != val */
IMP("futex_wake") int h_futex_wake(int *addr, int n);
IMP("block") void h_block(void);
IMP("thread_exit") void h_exit(void);
IMP("now") double h_now(void);
IMP("print") void h_print(int a, double b);

static unsigned char heap[64 << 20];
static unsigned hp;
static void *alloc(unsigned n) { void *p = heap + hp; hp += (n + 15) & ~15u; return p; }

_Thread_local int my_errno = 7;

static void futex_wait(int *a, int v) { if (h_futex_wait(a, v) == 0) h_block(); }

typedef void (*fn_t)(int);
__attribute__((export_name("__thread_start"))) void thread_start(int fn, int arg) {
  ((fn_t)fn)(arg);
  h_exit();
}

struct th { int tid_word; };
static int spawn(fn_t f, int arg, struct th *t, unsigned stack) {
  unsigned char *st = alloc(stack);
  int *tls = alloc(16);
  *tls = 7;                     /* the TLS image: my_errno starts at 7 */
  t->tid_word = 1;
  return h_spawn((int)f, arg, (int)(st + stack), (int)tls);
}
static void join(struct th *t) { while (t->tid_word) futex_wait(&t->tid_word, 1); }

/* --- tests and benchmarks --- */
static volatile int flag;
static struct th *exit_word;    /* the host clears tid_word through the arg */

static void t_tls(int arg) {
  struct th *t = (struct th *)arg;
  my_errno = 99;                /* must not change the creator's copy */
  char big[2000]; big[0] = 1; big[1999] = 2;  /* use our own stack */
  futex_wait((int *)&flag, 0);  /* switch away while holding stack data */
  h_print(1000 + big[0] + big[1999], my_errno);
  t->tid_word = 0; h_futex_wake(&t->tid_word, 1);
}
static void t_nop(int arg) { struct th *t = (struct th *)arg; t->tid_word = 0; h_futex_wake(&t->tid_word, 1); }

static volatile int ping;
static int rounds;
static void t_pong(int arg) {
  struct th *t = (struct th *)arg;
  for (int i = 0; i < rounds; i++) {
    while (ping != 1) futex_wait((int *)&ping, 0);
    ping = 0; h_futex_wake((int *)&ping, 1);
  }
  t->tid_word = 0; h_futex_wake(&t->tid_word, 1);
}
static void t_sleep(int arg) { (void)arg; static int never; futex_wait(&never, 0); }

__attribute__((noinline)) static double bench_create(int n) {
  static struct th t;
  double t0 = h_now();
  for (int i = 0; i < n; i++) { hp = 0; spawn(t_nop, (int)&t, &t, 16384); join(&t); }
  return (h_now() - t0) / n;
}
__attribute__((noinline)) static double bench_pingpong(int n) {
  static struct th t;
  rounds = n; ping = 0;
  spawn(t_pong, (int)&t, &t, 16384);
  double t0 = h_now();
  for (int i = 0; i < n; i++) {
    ping = 1; h_futex_wake((int *)&ping, 1);
    while (ping != 0) futex_wait((int *)&ping, 1);
  }
  double r = (h_now() - t0) / n;
  join(&t);
  return r;
}

/* uncontended lock: on one core a plain test-and-set is enough (a switch happens only at a
 * system call), and the same lock with atomic instructions on an unshared memory */
static int m1;
__attribute__((noinline)) static double bench_lock_plain(int n) {
  static volatile long c;
  double t0 = h_now();
  for (int i = 0; i < n; i++) { while (*(volatile int *)&m1) futex_wait(&m1, 1); *(volatile int *)&m1 = 1; c++; *(volatile int *)&m1 = 0; }
  return (h_now() - t0) / n;
}
__attribute__((noinline)) static double bench_lock_atomic(int n) {
  static volatile long c;
  double t0 = h_now();
  for (int i = 0; i < n; i++) {
    int z = 0; while (!__atomic_compare_exchange_n(&m1, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) { futex_wait(&m1, 1); z = 0; }
    c++;
    if (__atomic_fetch_sub(&m1, 1, __ATOMIC_RELEASE) != 1) h_futex_wake(&m1, 1);
  }
  return (h_now() - t0) / n;
}

__attribute__((export_name("main_entry"))) void main_entry(int which, int n) {
  if (which == 0) {             /* correctness: TLS and stacks */
    static struct th t;
    spawn(t_tls, (int)&t, &t, 65536);
    flag = 1; h_futex_wake((int *)&flag, 1);
    join(&t);
    h_print(2000, my_errno);    /* expect 7 */
  } else if (which == 1) {
    for (int b = 0; b < 8; b++) h_print(1, bench_create(n));
  } else if (which == 2) {
    for (int b = 0; b < 8; b++) h_print(2, bench_pingpong(n));
  } else if (which == 4) {
    for (int b = 0; b < 6; b++) { h_print(40, bench_lock_plain(n)); h_print(41, bench_lock_atomic(n)); }
  } else if (which == 3) {      /* n threads parked forever, for memory */
    static struct th ts[20000];
    for (int i = 0; i < n; i++) spawn(t_sleep, 0, &ts[i], 4096);
    h_print(3, n);
    static int never; futex_wait(&never, 0);
  }
  h_exit();
}
