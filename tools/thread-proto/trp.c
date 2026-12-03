// SPDX-License-Identifier: GPL-2.0-or-later
/* A program that calls host.syscall in a loop (trbench.mjs). */
__attribute__((import_module("host"), import_name("syscall"))) long sys(long, long, long, long, long, long, long);
__attribute__((import_module("host"), import_name("now"))) double now(void);
__attribute__((noinline)) static double batch(int n) { double t0 = now(); long s = 0; for (int i = 0; i < n; i++) s += sys(173, 0, 0, 0, 0, 0, 0); if (s == 42) return -1; return (now() - t0) / n * 1e6; }
__attribute__((export_name("bench"))) double bench(int n) { return batch(n); }
