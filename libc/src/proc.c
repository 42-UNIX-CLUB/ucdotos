// SPDX-License-Identifier: GPL-2.0-or-later
/* Processes and resources: waitid, wait3, wait4, getsid, resource limits and usage,
 * times, priorities and nice, scheduling, CPU sets, prctl, personality, getlogin and
 * fexecve. The kernel side is kernel/resource.c and kernel/proc.c. */
#include <sys/resource.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/personality.h>
#include <sched.h>
#include <ulimit.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int waitid(idtype_t type, id_t id, siginfo_t *info, int options) {
  return __sysret(__syscall6(SYS_waitid, type, id, (long)info, options, 0, 0));
}
pid_t wait4(pid_t pid, int *status, int options, struct rusage *ru) {
  return __sysret(__syscall4(SYS_wait4, pid, status, options, ru));
}
pid_t wait3(int *status, int options, struct rusage *ru) { return wait4(-1, status, options, ru); }
pid_t getsid(pid_t pid) { return __sysret(__syscall1(SYS_getsid, pid)); }

int prlimit(pid_t pid, int res, const struct rlimit *nw, struct rlimit *old) {
  return __sysret(__syscall4(SYS_prlimit64, pid, res, nw, old));
}
int getrlimit(int res, struct rlimit *r) { return prlimit(0, res, 0, r); }
int setrlimit(int res, const struct rlimit *r) { return prlimit(0, res, r, 0); }
int getrusage(int who, struct rusage *ru) {
  struct k_rusage k;
  long r = __syscall2(SYS_getrusage, who, &k);
  if (r < 0) return __sysret(r);
  memset(ru, 0, sizeof *ru);
  ru->ru_utime.tv_sec = k.utime_sec; ru->ru_utime.tv_usec = k.utime_usec;
  ru->ru_stime.tv_sec = k.stime_sec; ru->ru_stime.tv_usec = k.stime_usec;
  ru->ru_maxrss = k.maxrss; ru->ru_minflt = k.minflt; ru->ru_majflt = k.majflt;
  ru->ru_inblock = k.inblock; ru->ru_oublock = k.oublock; ru->ru_nsignals = k.nsignals;
  ru->ru_nvcsw = k.nvcsw; ru->ru_nivcsw = k.nivcsw;
  return 0;
}
clock_t times(struct tms *t) {
  /* The return value counts ticks since boot and is never negative in practice (it would
   * need 248 days of uptime), so no -1 can be confused with an error here. */
  long r = __syscall1(SYS_times, t);
  if (r < 0 && r > -4096) return __sysret(r);
  return r;
}

/* The kernel returns 20 - nice (1 to 40), so that no valid answer looks like an error. */
int getpriority(int which, id_t who) {
  long r = __syscall2(SYS_getpriority, which, who);
  if (r < 0) return __sysret(r);
  return 20 - (int)r;
}
int setpriority(int which, id_t who, int prio) { return __sysret(__syscall3(SYS_setpriority, which, who, prio)); }
int nice(int inc) {
  int save = errno;
  errno = 0;
  int cur = getpriority(PRIO_PROCESS, 0);
  if (cur == -1 && errno) return -1;
  errno = save;
  if (setpriority(PRIO_PROCESS, 0, cur + inc) < 0) {
    if (errno == EACCES) errno = EPERM; /* POSIX's errno for a refused nice() */
    return -1;
  }
  return getpriority(PRIO_PROCESS, 0);
}

int sched_yield(void) { return __sysret(__syscall0(SYS_sched_yield)); }
int sched_get_priority_max(int p) { return __sysret(__syscall1(SYS_sched_get_priority_max, p)); }
int sched_get_priority_min(int p) { return __sysret(__syscall1(SYS_sched_get_priority_min, p)); }
int sched_getparam(pid_t pid, struct sched_param *sp) { return __sysret(__syscall2(SYS_sched_getparam, pid, sp)); }
int sched_setparam(pid_t pid, const struct sched_param *sp) { return __sysret(__syscall2(SYS_sched_setparam, pid, sp)); }
int sched_getscheduler(pid_t pid) { return __sysret(__syscall1(SYS_sched_getscheduler, pid)); }
int sched_setscheduler(pid_t pid, int pol, const struct sched_param *sp) {
  /* POSIX returns the previous policy; Linux's call returns 0 */
  long old = __syscall1(SYS_sched_getscheduler, pid);
  if (old < 0) return __sysret(old);
  long r = __syscall3(SYS_sched_setscheduler, pid, pol, sp);
  return r < 0 ? __sysret(r) : (int)(old & ~SCHED_RESET_ON_FORK);
}
int sched_rr_get_interval(pid_t pid, struct timespec *ts) { return __sysret(__syscall2(SYS_sched_rr_get_interval, pid, ts)); }
/* glibc's convention: 0 on success, and the bytes the kernel did not fill are zeroed */
int sched_getaffinity(pid_t pid, size_t size, cpu_set_t *set) {
  long r = __syscall3(SYS_sched_getaffinity, pid, size, set);
  if (r < 0) return __sysret(r);
  if ((size_t)r < size) memset((char *)set + r, 0, size - r);
  return 0;
}
int sched_setaffinity(pid_t pid, size_t size, const cpu_set_t *set) {
  return __sysret(__syscall3(SYS_sched_setaffinity, pid, size, set));
}
int __sched_cpucount(size_t size, const cpu_set_t *set) {
  int n = 0;
  for (size_t i = 0; i < size / sizeof(unsigned long); i++) n += __builtin_popcountl(set->__bits[i]);
  return n;
}
int sched_getcpu(void) { return 0; } /* one CPU */

/* A variadic argument the caller did not pass is garbage on wasm (it is read from the
 * caller's stack). So only the arguments an option takes are read: the
 * PR_SET/GET_NO_NEW_PRIVS options take four (the kernel wants the unused ones 0, as
 * Linux), the others known here one, unknown options four. */
int prctl(int op, ...) {
  unsigned long a = 0, b = 0, c = 0, d = 0;
  int n = op == PR_GET_DUMPABLE ? 0 :
          (op == PR_SET_PDEATHSIG || op == PR_GET_PDEATHSIG || op == PR_SET_DUMPABLE || op == PR_SET_NAME ||
           op == PR_GET_NAME || op == PR_SET_CHILD_SUBREAPER || op == PR_GET_CHILD_SUBREAPER) ? 1 : 4;
  va_list ap;
  va_start(ap, op);
  if (n > 0) a = va_arg(ap, unsigned long);
  if (n > 1) { b = va_arg(ap, unsigned long); c = va_arg(ap, unsigned long); d = va_arg(ap, unsigned long); }
  va_end(ap);
  return __sysret(__syscall6(SYS_prctl, op, (long)a, (long)b, (long)c, (long)d, 0));
}
int personality(unsigned long p) {
  long r = __syscall1(SYS_personality, p);
  /* every value is a valid answer: only the range -4095..-1 is taken as an error, as glibc */
  return r < 0 && r > -4096 ? __sysret(r) : (int)r;
}

/* ulimit (POSIX, obsolescent): the file size limit in 512-byte blocks */
long ulimit(int cmd, ...) {
  struct rlimit r;
  if (getrlimit(RLIMIT_FSIZE, &r) < 0) return -1;
  if (cmd == UL_GETFSIZE) return r.rlim_cur == RLIM_INFINITY || r.rlim_cur / 512 > 0x7fffffff ? 0x7fffffffL : (long)(r.rlim_cur / 512);
  if (cmd != UL_SETFSIZE) { errno = EINVAL; return -1; }
  va_list ap;
  va_start(ap, cmd);
  long v = va_arg(ap, long);
  va_end(ap);
  if (v < 0) { errno = EINVAL; return -1; }
  r.rlim_cur = v == 0x7fffffffL ? RLIM_INFINITY : (rlim_t)v * 512;
  if (r.rlim_cur > r.rlim_max && r.rlim_max != RLIM_INFINITY) { errno = EPERM; return -1; }
  if (setrlimit(RLIMIT_FSIZE, &r) < 0) return -1;
  return v;
}

/* There are no login records (utmp) in UC.OS. As musl does, the login name is $LOGNAME,
 * which init sets for the desktop session. */
char *getlogin(void) {
  char *n = getenv("LOGNAME");
  if (!n || !*n) { errno = ENXIO; return NULL; }
  return n;
}
int getlogin_r(char *buf, size_t size) {
  char *n = getlogin();
  if (!n) return errno;
  if (strlen(n) >= size) return ERANGE;
  strcpy(buf, n);
  return 0;
}

/* Through /proc/self/fd/N, which reaches the open file itself (kernel/procfs.c), so it
 * works after the file was renamed or unlinked. */
int fexecve(int fd, char *const argv[], char *const envp[]) {
  if (fd < 0) { errno = EBADF; return -1; }
  char path[32];
  snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
  return execve(path, argv, envp);
}
