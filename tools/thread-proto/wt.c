// SPDX-License-Identifier: GPL-2.0-or-later
/* Prototype: threads as Workers on one shared memory (wt.mjs, wt.html are the hosts).
 * futex here is memory.atomic.wait32/notify, with no kernel involved. */
#define IMP(n) __attribute__((import_module("host"), import_name(n)))
IMP("now") double h_now(void);
#define EXPORT(n) __attribute__((export_name(n)))

static void fwait(int *a, int v) { __builtin_wasm_memory_atomic_wait32(a, v, -1); }
static void fwake(int *a, int n) { __builtin_wasm_memory_atomic_notify(a, n); }

/* Drepper's mutex ("Futexes are tricky", mutex 2): 0 free, 1 locked, 2 locked with waiters */
static void lock(int *m) {
  int c = 0;
  if (__atomic_compare_exchange_n(m, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
  if (c != 2) c = __atomic_exchange_n(m, 2, __ATOMIC_ACQUIRE);
  while (c != 0) { fwait(m, 2); c = __atomic_exchange_n(m, 2, __ATOMIC_ACQUIRE); }
}
static void unlock(int *m) { if (__atomic_fetch_sub(m, 1, __ATOMIC_RELEASE) != 1) { __atomic_store_n(m, 0, __ATOMIC_RELEASE); fwake(m, 1); } }

static int ping, mtx, ready;
static long counter;
_Thread_local int tl = 3;

EXPORT("tls_check") int tls_check(int v) { int old = tl; tl = v; return old; }

/* role 0 starts; each round trip is two hand-offs */
EXPORT("pingpong") double pingpong(int role, int n) {
  double t0 = h_now();
  for (int i = 0; i < n; i++) {
    if (role == 0) {
      __atomic_store_n(&ping, 1, __ATOMIC_SEQ_CST); fwake(&ping, 1);
      while (__atomic_load_n(&ping, __ATOMIC_SEQ_CST) != 0) fwait(&ping, 1);
    } else {
      while (__atomic_load_n(&ping, __ATOMIC_SEQ_CST) != 1) fwait(&ping, 0);
      __atomic_store_n(&ping, 0, __ATOMIC_SEQ_CST); fwake(&ping, 1);
    }
  }
  return (h_now() - t0) / n;
}
/* both threads increment one counter under the mutex */
EXPORT("contend") double contend(int n) {
  __atomic_fetch_add(&ready, 1, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&ready, __ATOMIC_SEQ_CST) < 2) ;
  double t0 = h_now();
  for (int i = 0; i < n; i++) { lock(&mtx); counter++; unlock(&mtx); }
  return (h_now() - t0) / n;
}
EXPORT("counter") long get_counter(void) { return counter; }
EXPORT("reset") void reset(void) { counter = 0; ready = 0; ping = 0; mtx = 0; }
/* the same lock with nobody else, and a plain increment, for the uncontended cost */
EXPORT("uncontended") double uncontended(int n) {
  double t0 = h_now();
  for (int i = 0; i < n; i++) { lock(&mtx); counter++; unlock(&mtx); }
  return (h_now() - t0) / n;
}
EXPORT("ping_addr") int ping_addr(void) { return (int)&ping; }
EXPORT("park") void park(void) { static int never; fwait(&never, 0); }
