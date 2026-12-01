// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity: compare UC.OS system calls with Linux, and time the ones that match.
 *
 * The same source builds twice: natively on a Linux machine (the reference) and for
 * UC.OS. Every case makes raw system calls through sc() and records only facts that
 * should be the same on both systems: return values, errno names, and fields of what
 * came back. tools/sysparity/run.mjs runs both builds and compares them case by case.
 *
 * Rules for writing a case (they keep the two outputs comparable):
 *  - Call the kernel with sc(SYS_name, ...). It returns the result or -errno on both
 *    systems. Use libc only where a raw call is unsafe (sigaction: x86_64 needs a
 *    restorer) or where the case is about the libc.
 *  - Record facts with the T_* functions. Never record a pid, an address, a time, an
 *    inode number or a descriptor number as is: record a relation (T_bool("same", a == b)),
 *    or the errno (T_ret).
 *  - Work in the current directory (the driver gives each run a fresh one) with relative
 *    names. The driver closes descriptors and resets signals after every case.
 *  - Structures the kernel fills: use the libc type when both libcs have it with the
 *    kernel's layout (struct stat, struct timespec), otherwise a local sp_ type with
 *    Linux's layout, chosen by SP_LP64 where 32-bit and 64-bit differ.
 *  - UC.OS-only constants and structures go at the top of the area file, inside
 *    #ifdef __wasm__ and #ifndef NAME, with Linux's generic values.
 */
#ifndef SP_H
#define SP_H
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#ifdef __wasm__
#include "nums.h"
static inline long sc6(long n, long a, long b, long c, long d, long e, long f) { return __syscall6(n, a, b, c, d, e, f); }
#else
static inline long sc6(long n, long a, long b, long c, long d, long e, long f) {
  long r = syscall(n, a, b, c, d, e, f);
  return r == -1 ? -errno : r;
}
#endif
#define SP_LP64 (__SIZEOF_POINTER__ == 8)
/* An address no program has mapped on either system: above a wasm32 memory, and in the
 * low 4 GiB that x86_64 Linux leaves unmapped for a PIE program. Never use a small
 * address: on UC.OS the stack sits at the bottom of memory. */
#define SP_BADPTR ((void *)0xfffff000UL)
/* siginfo_t fields after si_code: the union starts at 16 on 64-bit, 12 on 32-bit */
#define SI_INT(si, i) (((int *)((char *)(si) + (SP_LP64 ? 16 : 12)))[i]) /* 0 pid, 1 uid, 2 status */
#define SC_N(n, a, b, c, d, e, f, ...) sc6(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))
/* sc(SYS_x, args...): up to six arguments, the rest are 0 */
#define sc(...) SC_N(__VA_ARGS__, 0, 0, 0, 0, 0, 0, 0)

/* --- recording facts for the current case --- */
void T_ret(const char *key, long r);     /* r >= 0: "key=r"; r < 0: "key=ENAME" */
void T_ok(const char *key, long r);      /* r >= 0: "key=ok"; r < 0: "key=ENAME" (for results that differ legitimately: fds, pids) */
void T_val(const char *key, long long v);
void T_bool(const char *key, int b);
void T_str(const char *key, const char *s); /* spaces and "=" are replaced */
void T_note(const char *fmt, ...);       /* free text, printed but never compared */
const char *errname(int e);

/* --- helpers --- */
const char *sp_self(void);               /* absolute path of this program */
long sp_child(const char *mode, const char *arg); /* start this program as a child helper: pid or -errno */
long sp_reap(long pid, int *status);     /* wait for it (raw wait4): pid or -errno */
int sp_mkfile(const char *name, const char *data); /* create or truncate, write, close: 0 or -errno */
double sp_now_ns(int clock);

struct tcase {
  const char *call;  /* the system call this case is about (the unit of pass/fail) */
  const char *name;  /* short, unique within the call */
  void (*fn)(void);
};
struct tbench {
  const char *call;  /* runs only when every case of this call passed */
  const char *label;
  int (*setup)(void);   /* 0 when ready; may be 0 */
  int (*fn)(long n);    /* n iterations; 0 or -1 on failure. Mark it SP_BATCH. */
  void (*done)(void);   /* may be 0 */
};
/* Child helpers an area needs: "sysparity --child MODE ARG" runs fn(ARG) and exits with
 * its result. Mode names must be unique across areas (prefix them with the area). */
struct tchild { const char *mode; int (*fn)(const char *arg); };
#define SP_BATCH __attribute__((noinline))
extern volatile long sp_sink;

#define AREA(x) extern const struct tcase cases_##x[]; extern const struct tbench bench_##x[]; extern const struct tchild children_##x[];
AREA(memory) AREA(threads) AREA(signals) AREA(processes) AREA(time) AREA(files) AREA(ipc) AREA(linuxonly)
#undef AREA
#endif
