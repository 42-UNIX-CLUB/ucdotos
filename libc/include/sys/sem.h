// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_SEM_H
#define _SYS_SEM_H
/* System V semaphore sets: several counters changed in one atomic step, undone at exit
 * with SEM_UNDO. The caller defines union semun, as POSIX says. */
#include <sys/ipc.h>
#include <time.h>
struct semid_ds {
  struct ipc_perm sem_perm;
  time_t sem_otime, sem_ctime;
  unsigned long sem_nsems;
};
struct sembuf { unsigned short sem_num; short sem_op, sem_flg; };
struct seminfo { int semmap, semmni, semmns, semmnu, semmsl, semopm, semume, semusz, semvmx, semaem; };
int semget(key_t key, int nsems, int flags);
int semop(int id, struct sembuf *ops, size_t nops);
int semtimedop(int id, struct sembuf *ops, size_t nops, const struct timespec *timeout);
int semctl(int id, int num, int cmd, ...);
/* On wasm32 a union passed through "..." travels as a pointer to a copy, a plain int as
 * itself, and many programs pass an int for SETVAL. This macro turns either into one
 * 32-bit word, so both work. (semctl)(...) still reaches the function, which reads a
 * union semun as POSIX describes. */
int __semctl_word(int id, int num, int cmd, ...);
#if defined(__clang__) && !defined(__cplusplus)
#define semctl(id, num, cmd, ...) __semctl_word((id), (num), (cmd) __VA_OPT__(, __builtin_bit_cast(long, ((void)0, (__VA_ARGS__)))))
#endif
#endif
