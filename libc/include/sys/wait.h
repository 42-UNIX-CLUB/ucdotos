// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_WAIT_H
#define _SYS_WAIT_H
#include <stddef_extra.h>
#include <sys/syscall.h>
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WTERMSIG(s) ((s)&0x7f)
#define WIFEXITED(s) (WTERMSIG(s) == 0)
#define WIFSIGNALED(s) (WTERMSIG(s) != 0 && WTERMSIG(s) != 0x7f)
pid_t wait(int *);
pid_t waitpid(pid_t, int *, int);
/* stopped and continued children (waitpid with WUNTRACED, WCONTINUED) */
#define WIFSTOPPED(s) (((s) & 0xff) == 0x7f)
#define WSTOPSIG(s) WEXITSTATUS(s)
#define WIFCONTINUED(s) ((s) == 0xffff)
#define WCOREDUMP(s) 0
/* waitid (P_ALL, P_PID, P_PGID, WEXITED, WSTOPPED, WNOWAIT come from abi/abi.h) and the BSD
 * wait3 and wait4 (libc/src/proc.c) */
#include <signal.h>
typedef int idtype_t;
int waitid(idtype_t, id_t, siginfo_t *, int);
struct rusage;
pid_t wait3(int *, int, struct rusage *);
pid_t wait4(pid_t, int *, int, struct rusage *);
#endif
