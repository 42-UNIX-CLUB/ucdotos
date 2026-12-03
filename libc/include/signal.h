// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SIGNAL_H
#define _SIGNAL_H
#include <stddef_extra.h>
#include <sys/syscall.h>
/* Signals are delivered at system call boundaries: a handler runs when the program
 * next enters the kernel (a loop without system calls never sees one). See
 * libc/src/signal.c and ARCHITECTURE.md section 5. */
typedef int sig_atomic_t;
typedef unsigned long long sigset_t;
typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)
#define SIGHUP 1
#ifndef SIGINT
#define SIGINT 2
#endif
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGIOT 6
#define SIGBUS 7
#define SIGFPE 8
#ifndef SIGKILL
#define SIGKILL 9
#endif
#define SIGUSR1 10
#ifndef SIGSEGV
#define SIGSEGV 11
#endif
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#ifndef SIGTERM
#define SIGTERM 15
#endif
#define SIGSTKFLT 16
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define SIGTSTP 20
#define SIGTTIN 21
#define SIGTTOU 22
#define SIGURG 23
#define SIGXCPU 24
#define SIGXFSZ 25
#define SIGVTALRM 26
#define SIGPROF 27
#define SIGWINCH 28
#define SIGIO 29
#define SIGPOLL 29
#define SIGPWR 30
#define SIGSYS 31
#define NSIG 65
#define _NSIG 65
#define SA_NOCLDSTOP 1
#define SA_NOCLDWAIT 2
#define SA_SIGINFO 4
#define SA_ONSTACK 0x08000000
#define SA_RESTART 0x10000000
#define SA_NODEFER 0x40000000
#define SA_RESETHAND 0x80000000
#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
/* real-time signals: the kernel queues 32 to 64; 32 and 33 are left free for a thread
 * library, as glibc does */
#define SIGRTMIN 34
#define SIGRTMAX 64
#ifndef _UCOS_SIGEVENT /* union sigval and struct sigevent: <time.h> needs them too (POSIX) */
#define _UCOS_SIGEVENT
union sigval { int sival_int; void *sival_ptr; };
struct sigevent {
  int sigev_notify;
  int sigev_signo;
  union sigval sigev_value;
  void (*sigev_notify_function)(union sigval);
  void *sigev_notify_attributes;
  int _pad[11];
};
#define SIGEV_SIGNAL 0
#define SIGEV_NONE 1
#define SIGEV_THREAD 2
#endif
/* Linux's siginfo_t on a 32-bit machine (128 bytes) */
typedef struct {
  int si_signo, si_errno, si_code;
  union {
    int _pad[29];
    struct { pid_t pid; uid_t uid; union sigval value; } _rt;        /* kill, sigqueue */
    struct { pid_t pid; uid_t uid; int status; long utime, stime; } _chld;
    struct { int tid, overrun; union sigval value; } _timer;
    struct { void *addr; } _fault;
    struct { long band; int fd; } _poll;
  } _sifields;
} siginfo_t;
#define si_pid _sifields._rt.pid
#define si_uid _sifields._rt.uid
#define si_value _sifields._rt.value
#define si_int _sifields._rt.value.sival_int
#define si_ptr _sifields._rt.value.sival_ptr
#define si_status _sifields._chld.status
#define si_utime _sifields._chld.utime
#define si_stime _sifields._chld.stime
#define si_timerid _sifields._timer.tid
#define si_overrun _sifields._timer.overrun
#define si_addr _sifields._fault.addr
#define si_band _sifields._poll.band
#define si_fd _sifields._poll.fd
/* Linux's stack_t; SS_ONSTACK, SS_DISABLE, MINSIGSTKSZ and SIGSTKSZ come from abi.h */
typedef struct { void *ss_sp; int ss_flags; size_t ss_size; } stack_t;
/* The third argument of an SA_SIGINFO handler. There are no machine registers to show on
 * WebAssembly, so uc_mcontext is empty. uc_sigmask is the mask the handler interrupted;
 * a change to it is the mask the program gets back when the handler returns. */
typedef struct { unsigned long __unused[4]; } mcontext_t;
typedef struct ucontext_t {
  unsigned long uc_flags;
  struct ucontext_t *uc_link;
  stack_t uc_stack;
  sigset_t uc_sigmask;
  mcontext_t uc_mcontext;
} ucontext_t;
struct sigaction {
  union { sighandler_t sa_handler; void (*sa_sigaction)(int, siginfo_t *, void *); };
  sigset_t sa_mask;
  int sa_flags;
  void (*sa_restorer)(void);
};
sighandler_t signal(int, sighandler_t);
int sigaction(int, const struct sigaction *, struct sigaction *);
int kill(pid_t, int);
int raise(int);
int sigemptyset(sigset_t *);
int sigfillset(sigset_t *);
int sigaddset(sigset_t *, int);
int sigdelset(sigset_t *, int);
int sigismember(const sigset_t *, int);
int sigprocmask(int, const sigset_t *, sigset_t *);
int sigpending(sigset_t *);
int sigsuspend(const sigset_t *);
int killpg(pid_t, int);
int pause(void);
int siginterrupt(int, int);
struct timespec;
int sigtimedwait(const sigset_t *, siginfo_t *, const struct timespec *);
int sigwaitinfo(const sigset_t *, siginfo_t *);
int sigwait(const sigset_t *, int *);
int sigqueue(pid_t, int, union sigval);
int sigaltstack(const stack_t *, stack_t *);
void psignal(int, const char *);
void psiginfo(const siginfo_t *, const char *);
int sighold(int);
int sigrelse(int);
int sigignore(int);
int sigpause(int);
int sigisemptyset(const sigset_t *);
int sigandset(sigset_t *, const sigset_t *, const sigset_t *);
int sigorset(sigset_t *, const sigset_t *, const sigset_t *);
/* si_code values. SI_USER, SI_KERNEL, SI_QUEUE, SI_TIMER and the other SI_ come from abi.h */
#define ILL_ILLOPC 1
#define ILL_ILLOPN 2
#define ILL_ILLADR 3
#define ILL_ILLTRP 4
#define ILL_PRVOPC 5
#define ILL_PRVREG 6
#define ILL_COPROC 7
#define ILL_BADSTK 8
#define FPE_INTDIV 1
#define FPE_INTOVF 2
#define FPE_FLTDIV 3
#define FPE_FLTOVF 4
#define FPE_FLTUND 5
#define FPE_FLTRES 6
#define FPE_FLTINV 7
#define FPE_FLTSUB 8
#define SEGV_MAPERR 1
#define SEGV_ACCERR 2
#define BUS_ADRALN 1
#define BUS_ADRERR 2
#define BUS_OBJERR 3
#define TRAP_BRKPT 1
#define TRAP_TRACE 2
#define POLL_IN 1
#define POLL_OUT 2
#define POLL_MSG 3
#define POLL_ERR 4
#define POLL_PRI 5
#define POLL_HUP 6
#define CLD_EXITED 1
#define CLD_KILLED 2
#define CLD_DUMPED 3
#define CLD_STOPPED 5
#define CLD_CONTINUED 6
#define CLD_TRAPPED 4
#endif
