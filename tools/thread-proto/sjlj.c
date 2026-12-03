// SPDX-License-Identifier: GPL-2.0-or-later
/* Prototype: setjmp/longjmp through WebAssembly exception handling. clang lowers setjmp and
 * longjmp (-mllvm -wasm-enable-sjlj) into calls to the three functions below and a throw
 * of the C longjmp tag; this file is our own version of that small runtime. */
#define IMP(n) __attribute__((import_module("host"), import_name(n)))
IMP("now") double h_now(void);
IMP("print") void h_print(int a, double b);
IMP("block") void h_block(void);

typedef struct { void *id; unsigned label; struct { void *env; int val; } arg; } jmp_buf[1];
int setjmp(jmp_buf) __attribute__((returns_twice));
void longjmp(jmp_buf, int) __attribute__((noreturn));

static jmp_buf jb;
static volatile int depth;
__attribute__((noinline)) static void deep(int n, int v) { depth++; if (n == 0) longjmp(jb, v); deep(n - 1, v); depth--; }

__attribute__((noinline)) static double bench_setjmp(int n) {
  static volatile int s;
  double t0 = h_now();
  for (int i = 0; i < n; i++) { jmp_buf b; if (setjmp(b) == 0) s++; }
  return (h_now() - t0) / n;
}
__attribute__((noinline)) static double bench_longjmp(int n, int d) {
  double t0 = h_now();
  for (int i = 0; i < n; i++) { if (setjmp(jb) == 0) deep(d, 1); }
  return (h_now() - t0) / n;
}
__attribute__((noinline)) static double bench_call(int n) { /* the same loop without setjmp */
  static volatile int s;
  double t0 = h_now();
  for (int i = 0; i < n; i++) s++;
  return (h_now() - t0) / n;
}

__attribute__((export_name("run"))) void run(void) {
  volatile int local = 5;
  int r = setjmp(jb);
  if (r == 0) { local = 6; deep(10, 42); h_print(-1, 0); }
  h_print(1, r);                /* expect 42 */
  h_print(2, local);            /* expect 6 (volatile local kept) */
  r = setjmp(jb);
  if (r == 0) deep(0, 0);
  h_print(3, r);                /* longjmp(env, 0) gives 1 */
  r = setjmp(jb);               /* across a JSPI suspension */
  if (r == 0) { h_block(); longjmp(jb, 7); }
  h_print(4, r);                /* expect 7 */
  for (int b = 0; b < 5; b++) {
    h_print(10, bench_call(30000000) * 1e6);
    h_print(11, bench_setjmp(30000000) * 1e6);
    h_print(12, bench_longjmp(1000000, 0) * 1e6);
    h_print(13, bench_longjmp(300000, 20) * 1e6);
  }
}
