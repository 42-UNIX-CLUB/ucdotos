// SPDX-License-Identifier: GPL-2.0-or-later
/* Stand-ins for the first lines of the kernel's syscall_pid (kernel/syscall.c): today's,
 * and option (b) of threads.md 5.2, which finds the running task through one more load. */
struct proc { int pid, ppid, sleeping; unsigned nsys; int pad[60]; };
static struct proc procs[64];
static struct proc *cur;
unsigned char running_task[64];
__attribute__((export_name("init"))) void init(void) { for (int i = 0; i < 64; i++) { procs[i].pid = i; procs[i].ppid = 1; running_task[i] = i; } }
__attribute__((export_name("set_task"))) void set_task(int pid, int tid) { running_task[pid] = tid; }
__attribute__((noinline)) static long slow(long nr) { return -38 - nr; }
#define BODY \
  cur = p; p->sleeping = 0; \
  if (__builtin_expect((++p->nsys & 255) == 0, 0) && nr == 999) return 0; \
  switch (nr) { case 173: return p->ppid; case 172: return p->pid; } \
  return slow(nr);
__attribute__((export_name("sys_base"))) long sys_base(int pid, long nr, long a, long b, long c, long d, long e, long f) { struct proc *p = &procs[pid]; BODY }
__attribute__((export_name("sys_b"))) long sys_b(int pid, long nr, long a, long b, long c, long d, long e, long f) { struct proc *p = &procs[running_task[pid]]; BODY }
