// SPDX-License-Identifier: GPL-2.0-or-later
/* A stand-in kernel entry for the trampoline benchmark (trbench.mjs). */
static volatile int last;
__attribute__((export_name("syscall_pid"))) long syscall_pid(int pid, long nr, long a, long b, long c, long d, long e, long f) { last = pid; return pid + nr; }
