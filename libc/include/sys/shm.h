// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_SHM_H
#define _SYS_SHM_H
/* System V shared memory. The kernel answers ENOSYS for now: memory shared between
 * processes does not exist yet (docs/syscalls/ipc.md, section 5). */
#include <sys/ipc.h>
#define SHMLBA 65536 /* the WebAssembly page */
typedef unsigned long shmatt_t;
struct shmid_ds {
  struct ipc_perm shm_perm;
  size_t shm_segsz;
  pid_t shm_lpid, shm_cpid;
  shmatt_t shm_nattch;
  time_t shm_atime, shm_dtime, shm_ctime;
};
int shmget(key_t key, size_t size, int flags);
void *shmat(int id, const void *addr, int flags);
int shmdt(const void *addr);
int shmctl(int id, int cmd, struct shmid_ds *buf);
#endif
