// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_IPC_H
#define _SYS_IPC_H
/* System V IPC: the parts every kind shares. The IPC_* values come from abi/abi.h. */
#include <stddef_extra.h>
#include <sys/syscall.h>
typedef int key_t;
struct ipc_perm {
  key_t __key;
  uid_t uid;
  gid_t gid;
  uid_t cuid;
  gid_t cgid;
  mode_t mode;
  unsigned short __seq;
};
key_t ftok(const char *path, int id);
#endif
