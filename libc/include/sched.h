// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SCHED_H
#define _SCHED_H
/* Scheduling (libc/src/proc.c). SCHED_* come from abi/abi.h. There is one CPU, and the
 * kernel keeps policies and priorities without acting on them yet. */
#include <stddef_extra.h>
#include <sys/syscall.h>
#include <time.h>
struct sched_param { int sched_priority; };
int sched_yield(void);
int sched_get_priority_max(int);
int sched_get_priority_min(int);
int sched_getparam(pid_t, struct sched_param *);
int sched_setparam(pid_t, const struct sched_param *);
int sched_getscheduler(pid_t);
int sched_setscheduler(pid_t, int, const struct sched_param *);
int sched_rr_get_interval(pid_t, struct timespec *);
/* CPU sets (Linux and glibc extensions, used by much software) */
#define CPU_SETSIZE 1024
typedef struct { unsigned long __bits[CPU_SETSIZE / (8 * sizeof(unsigned long))]; } cpu_set_t;
#define __CPU_W(c) ((c) / (8 * sizeof(unsigned long)))
#define __CPU_B(c) (1UL << ((c) % (8 * sizeof(unsigned long))))
#define CPU_ZERO(s) __builtin_memset((s), 0, sizeof(cpu_set_t))
#define CPU_SET(c, s) ((c) < CPU_SETSIZE ? ((s)->__bits[__CPU_W(c)] |= __CPU_B(c)) : 0)
#define CPU_CLR(c, s) ((c) < CPU_SETSIZE ? ((s)->__bits[__CPU_W(c)] &= ~__CPU_B(c)) : 0)
#define CPU_ISSET(c, s) ((c) < CPU_SETSIZE ? !!((s)->__bits[__CPU_W(c)] & __CPU_B(c)) : 0)
int __sched_cpucount(size_t, const cpu_set_t *);
#define CPU_COUNT(s) __sched_cpucount(sizeof(cpu_set_t), (s))
int sched_getaffinity(pid_t, size_t, cpu_set_t *);
int sched_setaffinity(pid_t, size_t, const cpu_set_t *);
int sched_getcpu(void);
#endif
