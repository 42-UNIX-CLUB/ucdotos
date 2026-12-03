// SPDX-License-Identifier: GPL-2.0-or-later
/* Prototype: futex waits in Workers with park words (option Q2 of threads.md 5.5), against
 * the naive Q2 scheme that waits on the futex word itself. pw.mjs runs a stress test: a
 * stand-in kernel sends signals one at a time to a thread that waits on a futex word that
 * never changes, while another thread keeps waking that word. A lost notify shows as a
 * signal that is never acknowledged. */
#define EXPORT(n) __attribute__((export_name(n)))
#define NB 64
#define NT 8
struct bucket { int lock, head; };          /* head: tid + 1 of the first waiter, 0 if none */
struct tcb { int park, sigpending, next, inlist, waitaddr; };
static struct bucket buckets[NB];
static struct tcb tcb[NT];
static int word, stop, handled, spurious;

static int ld(int *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static void st(int *p, int v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
static void delay(int n) { for (volatile int i = 0; i < n; i++); }

/* the bucket lock: Drepper's mutex 2 on memory.atomic.wait (held only for a few list
 * operations) */
static void lock(int *m) {
  int c = 0;
  if (__atomic_compare_exchange_n(m, &c, 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
  if (c != 2) c = __atomic_exchange_n(m, 2, __ATOMIC_SEQ_CST);
  while (c != 0) { __builtin_wasm_memory_atomic_wait32(m, 2, -1); c = __atomic_exchange_n(m, 2, __ATOMIC_SEQ_CST); }
}
static void unlock(int *m) { if (__atomic_fetch_sub(m, 1, __ATOMIC_SEQ_CST) != 1) { st(m, 0); __builtin_wasm_memory_atomic_notify(m, 1); } }
static struct bucket *bucket_of(int *addr) { return &buckets[((unsigned)(long)addr >> 2) % NB]; }
static void unlink_self(struct bucket *b, int self) {
  int *pp = &b->head;
  while (*pp) { if (*pp == self + 1) { *pp = tcb[self].next; tcb[self].inlist = 0; return; } pp = &tcb[*pp - 1].next; }
}

/* Q2 with park words. 0: woken by a futex wake, or spurious; -11: the word changed; -4: a signal */
static int pw_wait(int self, int *addr, int val, int d) {
  struct tcb *t = &tcb[self];
  struct bucket *b = bucket_of(addr);
  lock(&b->lock);
  st(&t->park, 0);                          /* before the signal check: see threads.md 5.5 */
  if (ld(addr) != val) { unlock(&b->lock); return -11; }
  if (ld(&t->sigpending)) { unlock(&b->lock); return -4; }
  t->waitaddr = (int)(long)addr; t->next = b->head; b->head = self + 1; t->inlist = 1;
  unlock(&b->lock);
  delay(d);                                 /* widens the window between check and wait */
  while (ld(&t->park) == 0) __builtin_wasm_memory_atomic_wait32(&t->park, 0, -1);
  if (t->inlist) { lock(&b->lock); if (t->inlist) unlink_self(b, self); unlock(&b->lock); }
  return ld(&t->sigpending) ? -4 : 0;
}
static int pw_wake(int *addr, int n) {
  struct bucket *b = bucket_of(addr);
  int k = 0;
  lock(&b->lock);
  int *pp = &b->head;
  while (*pp && k < n) {
    int id = *pp - 1;
    if (tcb[id].waitaddr == (int)(long)addr) { *pp = tcb[id].next; tcb[id].inlist = 0; st(&tcb[id].park, 1); __builtin_wasm_memory_atomic_notify(&tcb[id].park, 1); k++; }
    else pp = &tcb[id].next;
  }
  unlock(&b->lock);
  return k;
}

/* the naive Q2 scheme: publish the address, check for a signal, wait on the futex word */
static int naive_wait(int self, int *addr, int val, int d) {
  struct tcb *t = &tcb[self];
  st(&t->waitaddr, (int)(long)addr);
  if (ld(&t->sigpending)) return -4;
  delay(d);
  __builtin_wasm_memory_atomic_wait32(addr, val, -1);
  return ld(&t->sigpending) ? -4 : 0;
}

/* thread A: waits on a word that never changes; acknowledges each signal */
EXPORT("run_a") void run_a(int self, int naive, int d) {
  while (!ld(&stop)) {
    int r = naive ? naive_wait(self, &word, 0, d) : pw_wait(self, &word, 0, d);
    if (r == -4) { st(&tcb[self].sigpending, 0); __atomic_fetch_add(&handled, 1, __ATOMIC_SEQ_CST); __builtin_wasm_memory_atomic_notify(&handled, 1); }
    else if (r == 0) __atomic_fetch_add(&spurious, 1, __ATOMIC_SEQ_CST);
  }
}
/* thread B: keeps waking the word (the same thread's futex wakes, mixed with the signals) */
EXPORT("run_b") void run_b(int naive, int d) {
  while (!ld(&stop)) { if (naive) __builtin_wasm_memory_atomic_notify(&word, 1); else pw_wake(&word, 1); delay(d); }
}
EXPORT("addr_park") int addr_park(int self) { return (int)(long)&tcb[self].park; }
EXPORT("addr_pending") int addr_pending(int self) { return (int)(long)&tcb[self].sigpending; }
EXPORT("addr_waitaddr") int addr_waitaddr(int self) { return (int)(long)&tcb[self].waitaddr; }
EXPORT("addr_handled") int addr_handled(void) { return (int)(long)&handled; }
EXPORT("addr_stop") int addr_stop(void) { return (int)(long)&stop; }
EXPORT("addr_spurious") int addr_spurious(void) { return (int)(long)&spurious; }
EXPORT("reset") void reset(void) { stop = handled = spurious = word = 0; for (int i = 0; i < NT; i++) tcb[i] = (struct tcb){0}; for (int i = 0; i < NB; i++) buckets[i] = (struct bucket){0}; }
