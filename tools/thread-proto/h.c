// SPDX-License-Identifier: GPL-2.0-or-later
/* Prototype: futex hand-offs where every wait and wake goes through a kernel (option Q1 of
 * threads.md 5.5), with the kernel on the page thread. h-page.mjs is the stand-in kernel and
 * host; h-worker.mjs runs a thread in a Worker that reaches the kernel through a
 * shared-memory channel. On the page thread a wait parks the program's stack with JSPI. */
#define IMP(n) __attribute__((import_module("host"), import_name(n)))
IMP("futex_wait") int k_wait(int *a, int v);   /* page thread: 0 = queued, block now; -11 = changed */
IMP("futex_wake") int k_wake(int *a, int n);
IMP("block") void k_block(void);               /* page thread: JSPI suspend until woken */
IMP("sys") int sys(int nr, int *a, int v);     /* Worker: a system call through the channel */
IMP("now") double h_now(void);
#define EXPORT(n) __attribute__((export_name(n)))
enum { NR_WAIT = 0, NR_WAKE = 1 };
static int ping;
static int ld(void) { return __atomic_load_n(&ping, __ATOMIC_SEQ_CST); }
static void st(int v) { __atomic_store_n(&ping, v, __ATOMIC_SEQ_CST); }

/* the first thread of the process, on the page thread (model H) */
EXPORT("page_side") double page_side(int n) {
  double t0 = h_now();
  for (int i = 0; i < n; i++) {
    st(1); k_wake(&ping, 1);
    while (ld() != 0) if (k_wait(&ping, 1) == 0) k_block();
  }
  return (h_now() - t0) / n;
}
/* a thread in a Worker: role 1 answers, role 0 starts (for Worker to Worker through the kernel) */
EXPORT("worker_side") double worker_side(int role, int n) {
  double t0 = h_now();
  for (int i = 0; i < n; i++) {
    if (role == 1) {
      while (ld() != 1) sys(NR_WAIT, &ping, 0);
      st(0); sys(NR_WAKE, &ping, 1);
    } else {
      st(1); sys(NR_WAKE, &ping, 1);
      while (ld() != 0) sys(NR_WAIT, &ping, 1);
    }
  }
  return (h_now() - t0) / n;
}
EXPORT("reset") void reset(void) { st(0); }
