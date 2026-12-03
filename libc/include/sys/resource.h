// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_RESOURCE_H
#define _SYS_RESOURCE_H
/* Resource limits, usage and priorities (libc/src/proc.c). RLIMIT_*, RUSAGE_* and PRIO_*
 * come from abi/abi.h with Linux's values. */
#include <stddef_extra.h>
#include <sys/syscall.h>
#include <sys/select.h> /* struct timeval */
typedef unsigned long long rlim_t;
#define RLIM_INFINITY (~0ULL)
#define RLIM_SAVED_CUR RLIM_INFINITY
#define RLIM_SAVED_MAX RLIM_INFINITY
struct rlimit { rlim_t rlim_cur, rlim_max; };
struct rusage {
  struct timeval ru_utime, ru_stime; /* the kernel counts all CPU time as user time */
  long ru_maxrss, ru_ixrss, ru_idrss, ru_isrss, ru_minflt, ru_majflt, ru_nswap, ru_inblock,
       ru_oublock, ru_msgsnd, ru_msgrcv, ru_nsignals, ru_nvcsw, ru_nivcsw;
};
int getrlimit(int, struct rlimit *);
int setrlimit(int, const struct rlimit *);
int prlimit(pid_t, int, const struct rlimit *, struct rlimit *);
int getrusage(int, struct rusage *);
int getpriority(int, id_t);
int setpriority(int, id_t, int);
#endif
