// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: threads (futex, gettid, tkill, set_tid_address, the robust list,
 * clone and clone3). Only behaviour that is safe in a process with one thread: no case
 * creates a thread or a process. The clone and clone3 cases pass arguments that Linux
 * rejects before it creates anything; if a call ever succeeds anyway, the guard below
 * makes the child exit at once and the parent reaps it. */
#include "sp.h"
#ifndef __wasm__
#include <linux/futex.h>
#include <sched.h>
#endif
#ifndef FUTEX_WAIT
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_REQUEUE 3
#define FUTEX_CMP_REQUEUE 4
#define FUTEX_WAKE_OP 5
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10
#define FUTEX_PRIVATE_FLAG 128
#define FUTEX_CLOCK_REALTIME 256
#endif
#ifndef FUTEX_OP_SET
#define FUTEX_OP_SET 0
#define FUTEX_OP_ADD 1
#define FUTEX_OP_OR 2
#define FUTEX_OP_ANDN 3
#define FUTEX_OP_XOR 4
#define FUTEX_OP_OPARG_SHIFT 8
#define FUTEX_OP_CMP_EQ 0
#define FUTEX_OP_CMP_NE 1
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif
#ifndef CLONE_VM
#define CLONE_VM 0x00000100
#define CLONE_FS 0x00000200
#define CLONE_SIGHAND 0x00000800
#define CLONE_THREAD 0x00010000
#define CLONE_NEWNS 0x00020000
#endif
#ifndef CLONE_PIDFD
#define CLONE_PIDFD 0x00001000
#endif
#ifndef CLONE_DETACHED
#define CLONE_DETACHED 0x00400000
#endif
#ifndef CLONE_NEWUSER
#define CLONE_NEWUSER 0x10000000
#endif
#define SP_FOP(op, oparg, cmp, cmparg) \
  ((unsigned)(((op) & 0xf) << 28) | (((cmp) & 0xf) << 24) | (((oparg) & 0xfff) << 12) | ((cmparg) & 0xfff))
#define FW(a, op, v) sc(SYS_futex, a, op, v, 0, 0, 0)

/* Linux's struct robust_list_head: list, futex_offset, list_op_pending */
struct sp_robust_head { void *list; long futex_offset; void *list_op_pending; };
/* Linux's struct clone_args (version 0: 64 bytes) */
struct sp_clone_args {
  unsigned long long flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls;
};

/* A clone that should have failed but did not: the child leaves now, the parent reaps it. */
static long clone_guard(long r) {
  if (r == 0) sc(SYS_exit_group, 0);
  if (r > 0) sp_reap(r, 0);
  return r;
}

/* ---- futex ---- */
static void futex_wait_values(void) {
  unsigned int w = 5;
  T_ret("mismatch", FW(&w, FUTEX_WAIT, 6));
  struct timespec ts = {0, 2000000};
  T_ret("match_timeout", sc(SYS_futex, &w, FUTEX_WAIT, 5, &ts, 0, 0));
  T_val("word_kept", w);
  struct timespec zero = {0, 0};
  T_ret("zero_timeout", sc(SYS_futex, &w, FUTEX_WAIT, 5, &zero, 0, 0));
  struct timespec bad = {0, 1000000000};
  T_ret("bad_timespec", sc(SYS_futex, &w, FUTEX_WAIT, 5, &bad, 0, 0));
  struct timespec neg = {-1, 0};
  T_ret("negative_timespec", sc(SYS_futex, &w, FUTEX_WAIT, 5, &neg, 0, 0));
}
static void futex_wake_none(void) {
  unsigned int w = 0;
  T_ret("wake_one", FW(&w, FUTEX_WAKE, 1));
  T_ret("wake_all", FW(&w, FUTEX_WAKE, 0x7fffffff));
  T_ret("wake_zero", FW(&w, FUTEX_WAKE, 0));
  T_ret("wake_bitset", sc(SYS_futex, &w, FUTEX_WAKE_BITSET, 1, 0, 0, 0xffffffffU));
  T_ret("wake_bitset_zero", sc(SYS_futex, &w, FUTEX_WAKE_BITSET, 1, 0, 0, 0));
}
static void futex_private(void) {
  unsigned int w = 9;
  T_ret("wait_mismatch", FW(&w, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 1));
  struct timespec ts = {0, 2000000};
  T_ret("wait_timeout", sc(SYS_futex, &w, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 9, &ts, 0, 0));
  T_ret("wake", FW(&w, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1));
  T_ret("bitset_mismatch", sc(SYS_futex, &w, FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG, 1, 0, 0, 0xffffffffU));
}
static void futex_bitset(void) {
  unsigned int w = 3;
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  struct timespec past = {now.tv_sec > 1 ? now.tv_sec - 1 : 0, 0};
  T_ret("past_deadline", sc(SYS_futex, &w, FUTEX_WAIT_BITSET, 3, &past, 0, 0xffffffffU));
  T_ret("bitset_zero", sc(SYS_futex, &w, FUTEX_WAIT_BITSET, 3, &past, 0, 0));
  T_ret("mismatch", sc(SYS_futex, &w, FUTEX_WAIT_BITSET, 4, &past, 0, 0xffffffffU));
  struct timespec soon = now;
  soon.tv_nsec += 2000000;
  if (soon.tv_nsec >= 1000000000) { soon.tv_sec++; soon.tv_nsec -= 1000000000; }
  T_ret("near_deadline", sc(SYS_futex, &w, FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG, 3, &soon, 0, 0xffffffffU));
  struct timespec bad = {now.tv_sec, 1000000000};
  T_ret("bad_timespec", sc(SYS_futex, &w, FUTEX_WAIT_BITSET, 3, &bad, 0, 0xffffffffU));
}
static void futex_requeue(void) {
  unsigned int a = 1, b = 2;
  T_ret("requeue", sc(SYS_futex, &a, FUTEX_REQUEUE, 1, 1, &b, 0));
  T_ret("cmp_mismatch", sc(SYS_futex, &a, FUTEX_CMP_REQUEUE, 1, 1, &b, 7));
  T_ret("cmp_match", sc(SYS_futex, &a, FUTEX_CMP_REQUEUE, 1, 1, &b, 1));
  T_ret("cmp_private", sc(SYS_futex, &a, FUTEX_CMP_REQUEUE | FUTEX_PRIVATE_FLAG, 1, 0x7fffffff, &b, 1));
  T_ret("negative_wake", sc(SYS_futex, &a, FUTEX_CMP_REQUEUE, -1, 1, &b, 1));
  T_ret("negative_requeue", sc(SYS_futex, &a, FUTEX_CMP_REQUEUE, 1, -1, &b, 1));
}
static void futex_wake_op(void) {
  unsigned int a = 0, b = 3;
  T_ret("set", sc(SYS_futex, &a, FUTEX_WAKE_OP, 1, 1, &b, SP_FOP(FUTEX_OP_SET, 7, FUTEX_OP_CMP_EQ, 3)));
  T_val("b_after_set", b);
  T_ret("add", sc(SYS_futex, &a, FUTEX_WAKE_OP | FUTEX_PRIVATE_FLAG, 1, 1, &b, SP_FOP(FUTEX_OP_ADD, 5, FUTEX_OP_CMP_NE, 0)));
  T_val("b_after_add", b);
  T_ret("or_shift", sc(SYS_futex, &a, FUTEX_WAKE_OP, 1, 1, &b, SP_FOP(FUTEX_OP_OR | FUTEX_OP_OPARG_SHIFT, 8, FUTEX_OP_CMP_EQ, 0)));
  T_val("b_after_or", b);
  T_ret("andn", sc(SYS_futex, &a, FUTEX_WAKE_OP, 1, 1, &b, SP_FOP(FUTEX_OP_ANDN, 4, FUTEX_OP_CMP_EQ, 0)));
  T_val("b_after_andn", b);
  T_ret("xor", sc(SYS_futex, &a, FUTEX_WAKE_OP, 1, 1, &b, SP_FOP(FUTEX_OP_XOR, 0xff, FUTEX_OP_CMP_EQ, 0)));
  T_val("b_after_xor", b);
  T_val("a_untouched", a);
}
static void futex_errors(void) {
  unsigned int w[2] = {0, 0};
  T_ret("unaligned_wait", FW((char *)w + 1, FUTEX_WAIT, 0));
  T_ret("unaligned_wake", FW((char *)w + 2, FUTEX_WAKE, 1));
  T_ret("badptr_wait", FW(SP_BADPTR, FUTEX_WAIT, 0));
  T_ret("badptr_wait_private", FW(SP_BADPTR, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 0));
  T_ret("badptr_timeout", sc(SYS_futex, w, FUTEX_WAIT, 0, SP_BADPTR, 0, 0));
  /* ENOSYS on Linux too: kept last so that it is not the first fact */
  T_ret("unknown_op", FW(w, 99, 0));
}

/* ---- gettid ---- */
static void gettid_basic(void) {
  long t = sc(SYS_gettid);
  T_ok("ret", t);
  T_bool("is_pid", t == sc(SYS_getpid));
  T_bool("stable", t == sc(SYS_gettid));
}

/* ---- tkill ---- */
static void tkill_probe(void) {
  long t = sc(SYS_gettid);
  T_ret("self_zero", sc(SYS_tkill, t, 0));
  T_ret("missing", sc(SYS_tkill, 999999, 0));
  T_ret("bad_signal", sc(SYS_tkill, t, 99));
  T_ret("tid_zero", sc(SYS_tkill, 0, 0));
  T_ret("tid_negative", sc(SYS_tkill, -1, 0));
}
static volatile int tk_hits;
static void tk_handler(int s) { (void)s; tk_hits++; }
static void tkill_deliver(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = tk_handler;
  sigaction(SIGUSR1, &sa, 0);
  tk_hits = 0;
  T_ret("send", sc(SYS_tkill, sc(SYS_gettid), SIGUSR1));
  sc(SYS_getppid); /* UC.OS runs a handler when the program next enters the kernel */
  T_val("handled", tk_hits);
}
static void tkill_child(void) {
  long pid = sp_child("sleep", "300");
  T_ret("probe_child", pid < 0 ? pid : sc(SYS_tkill, pid, 0));
  T_ret("kill_child", sc(SYS_tkill, pid, SIGKILL));
  int st = 0;
  sp_reap(pid, &st);
  T_bool("killed", WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
}

/* ---- set_tid_address ---- */
static int tid_word;
static void set_tid_address_basic(void) {
  long r = sc(SYS_set_tid_address, &tid_word);
  T_ok("ret", r);
  T_bool("is_tid", r == sc(SYS_gettid));
  T_bool("null_is_tid", sc(SYS_set_tid_address, 0) == sc(SYS_gettid));
  T_val("word_untouched", tid_word);
  sc(SYS_set_tid_address, &tid_word); /* leave it on a static word, never on the stack */
}

/* ---- robust list ---- */
static struct sp_robust_head rhead;
static void robust_set_get(void) {
  struct sp_robust_head *old = 0;
  unsigned long oldlen = 0; /* size_t */
  long g = sc(SYS_get_robust_list, 0, &old, &oldlen);
  rhead.list = &rhead; /* an empty list points to itself */
  rhead.futex_offset = 0;
  rhead.list_op_pending = 0;
  T_ret("set", sc(SYS_set_robust_list, &rhead, sizeof rhead));
  struct sp_robust_head *h = 0;
  unsigned long len = 0;
  T_ret("get", sc(SYS_get_robust_list, 0, &h, &len));
  T_bool("same_head", h == &rhead);
  T_bool("len_is_size", len == sizeof rhead);
  h = 0;
  T_ret("get_self_pid", sc(SYS_get_robust_list, sc(SYS_getpid), &h, &len));
  T_bool("same_head_by_pid", h == &rhead);
  if (g == 0) sc(SYS_set_robust_list, old, oldlen); /* give the C library its list back */
}
static void robust_errors(void) {
  struct sp_robust_head *old = 0;
  unsigned long oldlen = 0;
  long g = sc(SYS_get_robust_list, 0, &old, &oldlen);
  T_ret("set_short", sc(SYS_set_robust_list, &rhead, sizeof rhead - 1));
  T_ret("set_long", sc(SYS_set_robust_list, &rhead, sizeof rhead + 8));
  T_ret("set_zero", sc(SYS_set_robust_list, &rhead, 0));
  if (g == 0) sc(SYS_set_robust_list, old, oldlen);
}
static void get_robust_errors(void) {
  struct sp_robust_head *h = 0;
  unsigned long len = 0;
  T_ret("self", sc(SYS_get_robust_list, 0, &h, &len));
  T_ret("missing", sc(SYS_get_robust_list, 999999, &h, &len));
  T_ret("badptr_head", sc(SYS_get_robust_list, 0, SP_BADPTR, &len));
  T_ret("badptr_len", sc(SYS_get_robust_list, 0, &h, SP_BADPTR));
}

/* ---- clone3 (every call here must fail before anything is created) ---- */
static void clone3_errors(void) {
  struct sp_clone_args a;
  memset(&a, 0, sizeof a);
  a.exit_signal = SIGCHLD;
  T_ret("size_small", clone_guard(sc(SYS_clone3, &a, 32)));
  T_ret("size_zero", clone_guard(sc(SYS_clone3, &a, 0)));
  a.flags = 1ULL << 40;
  T_ret("unknown_flag", clone_guard(sc(SYS_clone3, &a, sizeof a)));
  a.flags = 0;
  a.exit_signal = 0x100;
  T_ret("bad_exit_signal", clone_guard(sc(SYS_clone3, &a, sizeof a)));
  a.exit_signal = SIGCHLD;
  a.stack = 4096; /* a stack without a size */
  T_ret("stack_no_size", clone_guard(sc(SYS_clone3, &a, sizeof a)));
  a.stack = 0;
  a.flags = CLONE_SIGHAND;
  T_ret("sighand_no_vm", clone_guard(sc(SYS_clone3, &a, sizeof a)));
  a.flags = CLONE_THREAD;
  T_ret("thread_no_sighand", clone_guard(sc(SYS_clone3, &a, sizeof a)));
}
static void clone3_struct(void) {
  unsigned char big[128];
  memset(big, 0, sizeof big);
  struct sp_clone_args *a = (struct sp_clone_args *)big;
  a->exit_signal = SIGCHLD;
  a->flags = CLONE_THREAD; /* rejected anyway; the trailing byte must be seen first */
  big[100] = 1;
  T_ret("trailing_nonzero", clone_guard(sc(SYS_clone3, big, sizeof big)));
  T_ret("badptr", clone_guard(sc(SYS_clone3, SP_BADPTR, 64)));
}

/* ---- clone: flags first, the rest 0 (same position on every architecture) ---- */
static void clone_errors(void) {
  T_ret("sighand_no_vm", clone_guard(sc(SYS_clone, CLONE_SIGHAND | SIGCHLD, 0, 0, 0, 0)));
  T_ret("thread_no_sighand", clone_guard(sc(SYS_clone, CLONE_THREAD | SIGCHLD, 0, 0, 0, 0)));
  T_ret("newns_with_fs", clone_guard(sc(SYS_clone, CLONE_NEWNS | CLONE_FS | SIGCHLD, 0, 0, 0, 0)));
  T_ret("newuser_with_fs", clone_guard(sc(SYS_clone, CLONE_NEWUSER | CLONE_FS | SIGCHLD, 0, 0, 0, 0)));
  T_ret("pidfd_detached", clone_guard(sc(SYS_clone, CLONE_PIDFD | CLONE_DETACHED | SIGCHLD, 0, 0, 0, 0)));
}

const struct tcase cases_threads[] = {
  {"futex", "wait_values", futex_wait_values},
  {"futex", "wake_none", futex_wake_none},
  {"futex", "private", futex_private},
  {"futex", "bitset", futex_bitset},
  {"futex", "requeue", futex_requeue},
  {"futex", "wake_op", futex_wake_op},
  {"futex", "errors", futex_errors},
  {"gettid", "basic", gettid_basic},
  {"tkill", "probe", tkill_probe},
  {"tkill", "deliver", tkill_deliver},
  {"tkill", "child", tkill_child},
  {"set_tid_address", "basic", set_tid_address_basic},
  {"set_robust_list", "set_get", robust_set_get},
  {"set_robust_list", "errors", robust_errors},
  {"get_robust_list", "errors", get_robust_errors},
  {"clone3", "errors", clone3_errors},
  {"clone3", "struct", clone3_struct},
  {"clone", "errors", clone_errors},
  {0, 0, 0},
};

/* ---- benchmarks ---- */
static unsigned int bw;
SP_BATCH static int b_futex_wake(long n) { for (long i = 0; i < n; i++) if (FW(&bw, FUTEX_WAKE | FUTEX_PRIVATE_FLAG, 1)) return -1; return 0; }
SP_BATCH static int b_futex_wake_shared(long n) { for (long i = 0; i < n; i++) if (FW(&bw, FUTEX_WAKE, 1)) return -1; return 0; }
SP_BATCH static int b_futex_eagain(long n) { for (long i = 0; i < n; i++) if (FW(&bw, FUTEX_WAIT | FUTEX_PRIVATE_FLAG, 1) != -EAGAIN) return -1; return 0; }
SP_BATCH static int b_gettid(long n) { for (long i = 0; i < n; i++) sp_sink += sc(SYS_gettid); return 0; }
SP_BATCH static int b_tkill(long n) { long t = sc(SYS_gettid); for (long i = 0; i < n; i++) if (sc(SYS_tkill, t, 0)) return -1; return 0; }
SP_BATCH static int b_set_tid(long n) { for (long i = 0; i < n; i++) sp_sink += sc(SYS_set_tid_address, &tid_word); return 0; }
SP_BATCH static int b_get_robust(long n) { void *h; unsigned long len; for (long i = 0; i < n; i++) if (sc(SYS_get_robust_list, 0, &h, &len)) return -1; return 0; }
const struct tbench bench_threads[] = {
  {"futex", "futex WAKE_PRIVATE, no waiters", 0, b_futex_wake, 0},
  {"futex", "futex WAKE shared, no waiters", 0, b_futex_wake_shared, 0},
  {"futex", "futex WAIT_PRIVATE, EAGAIN", 0, b_futex_eagain, 0},
  {"gettid", "gettid", 0, b_gettid, 0},
  {"tkill", "tkill(self, 0)", 0, b_tkill, 0},
  {"set_tid_address", "set_tid_address", 0, b_set_tid, 0},
  {"get_robust_list", "get_robust_list(0)", 0, b_get_robust, 0},
  {0, 0, 0, 0, 0},
};
const struct tchild children_threads[] = {{0, 0}};
