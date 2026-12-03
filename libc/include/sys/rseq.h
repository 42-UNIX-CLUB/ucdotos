// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _SYS_RSEQ_H
#define _SYS_RSEQ_H
#include <sys/syscall.h>
/* rseq(2): the registration area, Linux layout. UC.OS has one CPU and never preempts a
 * program between two system calls, so cpu_id is always 0 and no critical section is ever
 * aborted. There is no wrapper in glibc either; call it through the system call. */
struct rseq {
  u32 cpu_id_start, cpu_id;
  u64 rseq_cs;
  u32 flags, node_id, mm_cid;
} __attribute__((aligned(32)));
#endif
