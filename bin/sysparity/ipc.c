// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: ipc (POSIX message queues, System V message queues, semaphores and
 * shared memory). IPC objects are global: every case uses IPC_PRIVATE or a name or key
 * made from its pid, and removes what it made before it returns. */
#include "sp.h"
#ifndef __wasm__
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#endif
#ifndef IPC_PRIVATE
#define IPC_PRIVATE 0
#endif
#ifndef IPC_CREAT
#define IPC_CREAT 01000
#define IPC_EXCL 02000
#define IPC_NOWAIT 04000
#endif
#ifndef IPC_RMID
#define IPC_RMID 0
#define IPC_SET 1
#define IPC_STAT 2
#endif
#ifndef MSG_NOERROR
#define MSG_NOERROR 010000
#endif
#ifndef MSG_EXCEPT
#define MSG_EXCEPT 020000
#endif
#ifndef GETPID
#define GETPID 11
#define GETVAL 12
#define GETALL 13
#define GETNCNT 14
#define GETZCNT 15
#define SETVAL 16
#define SETALL 17
#endif
#ifndef SEM_UNDO
#define SEM_UNDO 0x1000
#endif
#ifndef SIGEV_SIGNAL
#define SIGEV_SIGNAL 0
#define SIGEV_NONE 1
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 04000
#endif

/* Linux's structures. Long fields are 8 bytes on x86_64 and 4 on wasm32; times are one
 * long on x86_64 and two 32-bit halves on a 32-bit asm-generic machine. */
struct sp_mq_attr { long flags, maxmsg, msgsize, curmsgs, reserved[4]; };
struct sp_ipc_perm { int key; unsigned uid, gid, cuid, cgid, mode; unsigned short seq, pad; unsigned long u1, u2; };
struct sp_msqid_ds {
  struct sp_ipc_perm perm;
  unsigned long times[SP_LP64 ? 3 : 6];
  unsigned long cbytes, qnum, qbytes;
  int lspid, lrpid;
  unsigned long u4, u5;
};
struct sp_semid_ds {
  struct sp_ipc_perm perm;
  unsigned long times[4]; /* x86_64: otime, unused, ctime, unused; 32-bit: otime, high, ctime, high */
  unsigned long nsems, u3, u4;
};
struct sp_sembuf { unsigned short num; short op, flg; };
struct sp_msg { long type; char text[256]; };

/* ---- helpers ---- */
static long mqopen(const char *tag, int flags, int mode, long maxmsg, long msgsize, char *name) {
  /* the raw call takes the name without the leading slash (glibc strips it) */
  snprintf(name, 64, "sp_ipc_%ld_%s", sc(SYS_getpid), tag);
  if (maxmsg <= 0 && msgsize <= 0) return sc(SYS_mq_open, name, flags, mode, 0);
  struct sp_mq_attr a;
  memset(&a, 0, sizeof a);
  a.maxmsg = maxmsg;
  a.msgsize = msgsize;
  return sc(SYS_mq_open, name, flags, mode, &a);
}
static void abstime(struct timespec *ts, long ms) {
  clock_gettime(CLOCK_REALTIME, ts);
  ts->tv_sec += ms / 1000;
  ts->tv_nsec += (ms % 1000) * 1000000L;
  if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; }
}
static void msleep(long ms) { struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&ts, 0); }
static long semget_n(int n) { return sc(SYS_semget, IPC_PRIVATE, n, IPC_CREAT | 0600); }
static long semctl4(long id, int num, int cmd, long arg) { return sc(SYS_semctl, id, num, cmd, arg); }
static long semop1(long id, int num, int op, int flg) {
  struct sp_sembuf b = {(unsigned short)num, (short)op, (short)flg};
  return sc(SYS_semop, id, &b, 1);
}
static long msgsend(long id, long type, const char *text, int flg) {
  struct sp_msg m;
  m.type = type;
  size_t n = strlen(text);
  memcpy(m.text, text, n);
  return sc(SYS_msgsnd, id, &m, n, flg);
}
/* a key unlikely to be in use: from the pid, with a per-case salt */
static long ipckey(int salt) { return 0x53500000L | ((sc(SYS_getpid) & 0xffff) << 4) | (salt & 15); }
static volatile int got_alarm;
static void on_alarm(int s) { (void)s; got_alarm = 1; }
static void alarm_ms(long ms) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_alarm;
  sigaction(SIGALRM, &sa, 0);
  struct itimerval it;
  memset(&it, 0, sizeof it);
  it.it_value.tv_sec = ms / 1000;
  it.it_value.tv_usec = (ms % 1000) * 1000;
  setitimer(ITIMER_REAL, &it, 0);
}

/* ---- mq_open ---- */
static void mq_open_create(void) {
  char nm[64];
  long fd = mqopen("c", O_RDWR | O_CREAT | O_EXCL, 0600, 4, 64, nm);
  T_ok("create", fd);
  T_ret("excl_again", mqopen("c", O_RDWR | O_CREAT | O_EXCL, 0600, 4, 64, nm));
  long fd2 = mqopen("c", O_RDONLY, 0, 0, 0, nm);
  T_ok("open_existing", fd2);
  T_bool("distinct_fds", fd2 != fd);
  long fd3 = mqopen("c", O_RDWR | O_CREAT, 0600, 0, 0, nm); /* O_CREAT without O_EXCL on an existing queue */
  T_ok("creat_existing", fd3);
  struct sp_mq_attr a;
  memset(&a, 0, sizeof a);
  sc(SYS_mq_getsetattr, fd2, 0, &a);
  T_val("maxmsg", a.maxmsg);
  T_val("msgsize", a.msgsize);
  if (fd >= 0) sc(SYS_close, fd);
  if (fd2 >= 0) sc(SYS_close, fd2);
  if (fd3 >= 0) sc(SYS_close, fd3);
  T_ret("unlink", sc(SYS_mq_unlink, nm));
}
static void mq_open_errors(void) {
  char nm[64];
  T_ret("missing", mqopen("m", O_RDWR, 0, 0, 0, nm));
  T_ret("maxmsg_over_limit", mqopen("m", O_RDWR | O_CREAT, 0600, 11, 64, nm));
  T_ret("maxmsg_huge", mqopen("m", O_RDWR | O_CREAT, 0600, 100000, 64, nm));
  T_ret("maxmsg_zero", mqopen("m", O_RDWR | O_CREAT, 0600, 0, 64, nm));
  T_ret("msgsize_neg", mqopen("m", O_RDWR | O_CREAT, 0600, 4, -1, nm));
  T_ret("still_missing", sc(SYS_mq_unlink, nm));
  T_ret("slash_inside", sc(SYS_mq_open, "sp_ipc_a/b", O_RDWR | O_CREAT, 0600, 0));
  T_ret("empty_name", sc(SYS_mq_open, "", O_RDWR | O_CREAT, 0600, 0));
  T_ret("bad_pointer", sc(SYS_mq_open, SP_BADPTR, O_RDWR | O_CREAT, 0600, 0));
}
static void mq_open_mode(void) {
  char nm[64];
  long fd = mqopen("p", O_RDWR | O_CREAT | O_EXCL, 0400, 2, 16, nm);
  T_ok("create_readonly_mode", fd);
  T_ret("open_write", mqopen("p", O_WRONLY, 0, 0, 0, nm));
  long r = mqopen("p", O_RDONLY, 0, 0, 0, nm);
  T_ok("open_read", r);
  if (r >= 0) sc(SYS_close, r);
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}

/* ---- mq_unlink ---- */
static void mq_unlink_basic(void) {
  char nm[64];
  long fd = mqopen("u", O_RDWR | O_CREAT | O_EXCL, 0600, 2, 16, nm);
  T_ret("unlink", sc(SYS_mq_unlink, nm));
  T_ret("again", sc(SYS_mq_unlink, nm));
  T_ret("open_after", mqopen("u", O_RDWR, 0, 0, 0, nm));
  /* the open descriptor still works after the name is gone */
  T_ret("send_after", sc(SYS_mq_timedsend, fd, "x", 1, 0, 0));
  char b[16];
  T_ret("recv_after", sc(SYS_mq_timedreceive, fd, b, sizeof b, 0, 0));
  if (fd >= 0) sc(SYS_close, fd);
  T_ret("empty_name", sc(SYS_mq_unlink, ""));
}

/* ---- mq_timedsend / mq_timedreceive ---- */
static void mq_send_priority(void) {
  char nm[64];
  long fd = mqopen("s", O_RDWR | O_CREAT | O_EXCL, 0600, 8, 32, nm);
  T_ret("send_p1", sc(SYS_mq_timedsend, fd, "one", 3, 1, 0));
  T_ret("send_p5", sc(SYS_mq_timedsend, fd, "five", 4, 5, 0));
  T_ret("send_p3", sc(SYS_mq_timedsend, fd, "three", 5, 3, 0));
  T_ret("send_p3b", sc(SYS_mq_timedsend, fd, "three-b", 7, 3, 0));
  for (int i = 0; i < 4; i++) {
    char b[32], k[16];
    unsigned pr = 999;
    memset(b, 0, sizeof b);
    long n = sc(SYS_mq_timedreceive, fd, b, sizeof b, &pr, 0);
    snprintf(k, sizeof k, "recv%d", i);
    T_ret(k, n);
    snprintf(k, sizeof k, "prio%d", i);
    T_val(k, pr);
    snprintf(k, sizeof k, "text%d", i);
    T_str(k, b);
  }
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}
static void mq_send_errors(void) {
  char nm[64], b[64];
  long fd = mqopen("e", O_RDWR | O_CREAT | O_EXCL | O_NONBLOCK, 0600, 2, 16, nm);
  T_ret("too_long", sc(SYS_mq_timedsend, fd, b, 17, 0, 0));
  T_ret("prio_max", sc(SYS_mq_timedsend, fd, "x", 1, 32768, 0));
  T_ret("bad_pointer", sc(SYS_mq_timedsend, fd, SP_BADPTR, 1, 0, 0));
  T_ret("prio_top", sc(SYS_mq_timedsend, fd, "x", 1, 32767, 0));
  T_ret("fill", sc(SYS_mq_timedsend, fd, "y", 1, 0, 0));
  T_ret("full_nonblock", sc(SYS_mq_timedsend, fd, "z", 1, 0, 0));
  T_ret("bad_fd", sc(SYS_mq_timedsend, 999, "x", 1, 0, 0));
  T_ret("not_a_queue", sc(SYS_mq_timedsend, 0, "x", 1, 0, 0));
  long ro = mqopen("e", O_RDONLY, 0, 0, 0, nm);
  T_ret("readonly_fd", sc(SYS_mq_timedsend, ro, "x", 1, 0, 0));
  if (ro >= 0) sc(SYS_close, ro);
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}
static void mq_send_timeout(void) {
  char nm[64];
  long fd = mqopen("t", O_RDWR | O_CREAT | O_EXCL, 0600, 1, 16, nm);
  T_ret("fill", sc(SYS_mq_timedsend, fd, "a", 1, 0, 0));
  struct timespec past = {0, 0};
  T_ret("full_past_timeout", sc(SYS_mq_timedsend, fd, "b", 1, 0, &past));
  struct timespec bad = {0, 1000000000L};
  T_ret("full_bad_timeout", sc(SYS_mq_timedsend, fd, "b", 1, 0, &bad));
  struct timespec ts;
  abstime(&ts, 30);
  T_ret("full_30ms", sc(SYS_mq_timedsend, fd, "b", 1, 0, &ts));
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}
static void mq_recv_errors(void) {
  char nm[64], b[64];
  long fd = mqopen("r", O_RDWR | O_CREAT | O_EXCL, 0600, 2, 32, nm);
  struct timespec past = {0, 0};
  T_ret("empty_past_timeout", sc(SYS_mq_timedreceive, fd, b, sizeof b, 0, &past));
  struct timespec ts;
  abstime(&ts, 30);
  T_ret("empty_30ms", sc(SYS_mq_timedreceive, fd, b, sizeof b, 0, &ts));
  sc(SYS_mq_timedsend, fd, "hello", 5, 0, 0);
  T_ret("small_buffer", sc(SYS_mq_timedreceive, fd, b, 31, 0, 0));
  T_ret("exact_buffer", sc(SYS_mq_timedreceive, fd, b, 32, 0, 0));
  T_ret("bad_fd", sc(SYS_mq_timedreceive, 999, b, sizeof b, 0, 0));
  long wo = mqopen("r", O_WRONLY | O_NONBLOCK, 0, 0, 0, nm);
  T_ret("writeonly_fd", sc(SYS_mq_timedreceive, wo, b, sizeof b, 0, 0));
  long nb = mqopen("r", O_RDONLY | O_NONBLOCK, 0, 0, 0, nm);
  T_ret("empty_nonblock", sc(SYS_mq_timedreceive, nb, b, sizeof b, 0, 0));
  if (wo >= 0) sc(SYS_close, wo);
  if (nb >= 0) sc(SYS_close, nb);
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}
static void mq_recv_wakeup(void) {
  /* a child sends after 50 ms while we wait with a 3 s timeout */
  char nm[64], arg[80];
  long fd = mqopen("w", O_RDWR | O_CREAT | O_EXCL, 0600, 2, 32, nm);
  T_ok("create", fd);
  snprintf(arg, sizeof arg, "%s", nm);
  long pid = sp_child("ipc_mqsend", arg);
  struct timespec ts;
  abstime(&ts, 3000);
  char b[32];
  memset(b, 0, sizeof b);
  unsigned pr = 0;
  T_ret("recv", sc(SYS_mq_timedreceive, fd, b, sizeof b, &pr, &ts));
  T_str("text", b);
  T_val("prio", pr);
  int st = -1;
  sp_reap(pid, &st);
  T_val("child", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}

/* ---- mq_getsetattr ---- */
static void mq_getsetattr_basic(void) {
  char nm[64];
  long fd = mqopen("a", O_RDWR | O_CREAT | O_EXCL, 0600, 5, 100, nm);
  sc(SYS_mq_timedsend, fd, "ab", 2, 0, 0);
  sc(SYS_mq_timedsend, fd, "cd", 2, 0, 0);
  struct sp_mq_attr a;
  memset(&a, 0xff, sizeof a);
  T_ret("get", sc(SYS_mq_getsetattr, fd, 0, &a));
  T_val("flags", a.flags);
  T_val("maxmsg", a.maxmsg);
  T_val("msgsize", a.msgsize);
  T_val("curmsgs", a.curmsgs);
  struct sp_mq_attr n, old;
  memset(&n, 0, sizeof n);
  memset(&old, 0, sizeof old);
  n.flags = O_NONBLOCK;
  n.maxmsg = 99; /* ignored: only the flags change */
  T_ret("set_nonblock", sc(SYS_mq_getsetattr, fd, &n, &old));
  T_val("old_flags", old.flags);
  memset(&a, 0, sizeof a);
  sc(SYS_mq_getsetattr, fd, 0, &a);
  T_bool("now_nonblock", a.flags == O_NONBLOCK);
  T_val("maxmsg_unchanged", a.maxmsg);
  char b[100];
  sc(SYS_mq_timedreceive, fd, b, sizeof b, 0, 0);
  sc(SYS_mq_timedreceive, fd, b, sizeof b, 0, 0);
  T_ret("empty_now_eagain", sc(SYS_mq_timedreceive, fd, b, sizeof b, 0, 0));
  n.flags = 0;
  T_ret("clear", sc(SYS_mq_getsetattr, fd, &n, 0));
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}
static void mq_getsetattr_errors(void) {
  char nm[64];
  long fd = mqopen("x", O_RDWR | O_CREAT | O_EXCL, 0600, 2, 16, nm);
  struct sp_mq_attr a;
  memset(&a, 0, sizeof a);
  T_ret("bad_fd", sc(SYS_mq_getsetattr, 999, 0, &a));
  T_ret("not_a_queue", sc(SYS_mq_getsetattr, 0, 0, &a));
  a.flags = O_NONBLOCK | 1;
  T_ret("bad_flags", sc(SYS_mq_getsetattr, fd, &a, 0));
  T_ret("bad_pointer", sc(SYS_mq_getsetattr, fd, 0, SP_BADPTR));
  T_ret("both_null", sc(SYS_mq_getsetattr, fd, 0, 0));
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}

/* ---- mq_notify ---- */
static void make_sigevent(unsigned char *ev, int signo, int notify) {
  memset(ev, 0, 64);
  int off = SP_LP64 ? 8 : 4; /* after union sigval */
  memcpy(ev + off, &signo, 4);
  memcpy(ev + off + 4, &notify, 4);
}
static void mq_notify_register(void) {
  char nm[64];
  long fd = mqopen("n", O_RDWR | O_CREAT | O_EXCL, 0600, 2, 16, nm);
  unsigned char ev[64];
  make_sigevent(ev, SIGUSR1, SIGEV_SIGNAL);
  T_ret("register", sc(SYS_mq_notify, fd, ev));
  T_ret("again_busy", sc(SYS_mq_notify, fd, ev));
  T_ret("unregister", sc(SYS_mq_notify, fd, 0));
  T_ret("unregister_again", sc(SYS_mq_notify, fd, 0));
  T_ret("register_none", (make_sigevent(ev, 0, SIGEV_NONE), sc(SYS_mq_notify, fd, ev)));
  sc(SYS_mq_notify, fd, 0);
  make_sigevent(ev, 99, SIGEV_SIGNAL);
  T_ret("bad_signal", sc(SYS_mq_notify, fd, ev));
  make_sigevent(ev, SIGUSR1, 77);
  T_ret("bad_notify", sc(SYS_mq_notify, fd, ev));
  T_ret("bad_fd", sc(SYS_mq_notify, 999, 0));
  T_ret("not_a_queue", sc(SYS_mq_notify, 0, 0));
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}
static volatile int usr1_count, usr1_code, usr1_pid;
static void on_usr1(int s, siginfo_t *si, void *uc) {
  (void)s; (void)uc;
  usr1_count++;
  usr1_code = ((int *)si)[2];
  usr1_pid = SI_INT(si, 0);
}
static void mq_notify_signal(void) {
  char nm[64];
  long fd = mqopen("g", O_RDWR | O_CREAT | O_EXCL, 0600, 2, 16, nm);
  /* a handler first, so a signal that arrives is never fatal to the run */
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_sigaction = on_usr1;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGUSR1, &sa, 0);
  usr1_count = 0;
  unsigned long long set = 1ULL << (SIGUSR1 - 1), pend = 0;
  sc(SYS_rt_sigprocmask, SIG_BLOCK, &set, 0, 8);
  unsigned char ev[64];
  make_sigevent(ev, SIGUSR1, SIGEV_SIGNAL);
  T_ret("register", sc(SYS_mq_notify, fd, ev));
  sc(SYS_rt_sigpending, &pend, 8);
  T_bool("pending_before", (pend & set) != 0);
  T_ret("send", sc(SYS_mq_timedsend, fd, "hi", 2, 0, 0));
  pend = 0;
  sc(SYS_rt_sigpending, &pend, 8);
  T_bool("pending_after_send", (pend & set) != 0);
  /* unblock: the handler runs at the next kernel entry */
  sc(SYS_rt_sigprocmask, SIG_UNBLOCK, &set, 0, 8);
  sc(SYS_getpid);
  T_val("delivered", usr1_count);
  T_val("si_code", usr1_code); /* SI_MESGQ */
  T_bool("si_pid_self", usr1_pid == sc(SYS_getpid));
  /* the registration is gone after one notification */
  sc(SYS_rt_sigprocmask, SIG_BLOCK, &set, 0, 8);
  T_ret("register_again", sc(SYS_mq_notify, fd, ev));
  /* a send to a queue that is not empty does not notify */
  sc(SYS_mq_timedsend, fd, "2", 1, 0, 0);
  pend = 0;
  sc(SYS_rt_sigpending, &pend, 8);
  T_bool("pending_nonempty", (pend & set) != 0);
  sc(SYS_mq_notify, fd, 0);
  sc(SYS_rt_sigprocmask, SIG_UNBLOCK, &set, 0, 8);
  sc(SYS_getpid);
  if (fd >= 0) sc(SYS_close, fd);
  sc(SYS_mq_unlink, nm);
}

/* ---- msgget ---- */
static void msgget_basic(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  T_ok("private", id);
  long id2 = sc(SYS_msgget, IPC_PRIVATE, 0600);
  T_ok("private_no_creat", id2);
  T_bool("private_distinct", id != id2);
  long k = ipckey(1);
  long kid = sc(SYS_msgget, k, IPC_CREAT | IPC_EXCL | 0600);
  T_ok("key_create", kid);
  T_ret("key_excl_again", sc(SYS_msgget, k, IPC_CREAT | IPC_EXCL | 0600));
  T_bool("key_open_same", sc(SYS_msgget, k, 0) == kid);
  T_bool("key_creat_same", sc(SYS_msgget, k, IPC_CREAT | 0600) == kid);
  T_ret("missing_key", sc(SYS_msgget, ipckey(2), 0600));
  if (id >= 0) sc(SYS_msgctl, id, IPC_RMID, 0);
  if (id2 >= 0) sc(SYS_msgctl, id2, IPC_RMID, 0);
  if (kid >= 0) sc(SYS_msgctl, kid, IPC_RMID, 0);
  T_ret("key_gone", sc(SYS_msgget, k, 0));
}
static void msgget_perm(void) {
  long k = ipckey(3);
  long kid = sc(SYS_msgget, k, IPC_CREAT | IPC_EXCL | 0400);
  T_ok("create_0400", kid);
  T_bool("read_open", sc(SYS_msgget, k, 0400) == kid);
  T_ret("write_open", sc(SYS_msgget, k, 0200));
  T_ret("send_denied", msgsend(kid, 1, "x", IPC_NOWAIT));
  if (kid >= 0) sc(SYS_msgctl, kid, IPC_RMID, 0);
}

/* ---- msgsnd / msgrcv ---- */
static void msgsnd_basic(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  T_ret("send", msgsend(id, 1, "hello", 0));
  T_ret("type_zero", msgsend(id, 0, "x", 0));
  T_ret("type_negative", msgsend(id, -5, "x", 0));
  struct sp_msg m = {1, ""};
  T_ret("size_zero", sc(SYS_msgsnd, id, &m, 0, 0));
  T_ret("size_negative", sc(SYS_msgsnd, id, &m, -1, 0));
  T_ret("bad_id", msgsend(0x7ffffff, 1, "x", 0));
  T_ret("bad_pointer", sc(SYS_msgsnd, id, SP_BADPTR, 4, 0));
  struct sp_msqid_ds ds;
  memset(&ds, 0, sizeof ds);
  sc(SYS_msgctl, id, IPC_STAT, &ds);
  T_val("qnum", (long)ds.qnum);
  T_val("cbytes", (long)ds.cbytes);
  sc(SYS_msgctl, id, IPC_RMID, 0);
}
static void msgsnd_full(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  struct sp_msqid_ds ds;
  memset(&ds, 0, sizeof ds);
  T_ret("stat", sc(SYS_msgctl, id, IPC_STAT, &ds));
  ds.qbytes = 100;
  T_ret("lower_qbytes", sc(SYS_msgctl, id, IPC_SET, &ds));
  char big[64];
  memset(big, 'a', sizeof big - 1);
  big[63] = 0;
  T_ret("send_63", msgsend(id, 1, big, IPC_NOWAIT));
  T_ret("send_full_nowait", msgsend(id, 1, big, IPC_NOWAIT));
  T_ret("send_small_fits", msgsend(id, 1, "0123456789", IPC_NOWAIT));
  /* blocked send interrupted by a signal: System V calls are never restarted */
  got_alarm = 0;
  alarm_ms(50);
  T_ret("send_full_interrupted", msgsend(id, 1, big, 0));
  T_bool("alarm_ran", got_alarm);
  sc(SYS_msgctl, id, IPC_RMID, 0);
}
static void msgrcv_types(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  msgsend(id, 3, "three", 0);
  msgsend(id, 1, "one", 0);
  msgsend(id, 2, "two", 0);
  msgsend(id, 4, "four", 0);
  msgsend(id, 1, "one-b", 0);
  struct sp_msg m;
  memset(&m, 0, sizeof m);
  T_ret("neg2", sc(SYS_msgrcv, id, &m, sizeof m.text, -2, 0));
  T_val("neg2_type", m.type);
  T_str("neg2_text", m.text);
  memset(&m, 0, sizeof m);
  T_ret("pos2", sc(SYS_msgrcv, id, &m, sizeof m.text, 2, 0));
  T_val("pos2_type", m.type);
  memset(&m, 0, sizeof m);
  T_ret("zero", sc(SYS_msgrcv, id, &m, sizeof m.text, 0, 0));
  T_val("zero_type", m.type);
  T_str("zero_text", m.text);
  memset(&m, 0, sizeof m);
  T_ret("except4", sc(SYS_msgrcv, id, &m, sizeof m.text, 4, MSG_EXCEPT));
  T_val("except4_type", m.type);
  T_ret("pos9_nowait", sc(SYS_msgrcv, id, &m, sizeof m.text, 9, IPC_NOWAIT));
  memset(&m, 0, sizeof m);
  T_ret("neg9", sc(SYS_msgrcv, id, &m, sizeof m.text, -9, 0));
  T_val("neg9_type", m.type);
  T_ret("empty_nowait", sc(SYS_msgrcv, id, &m, sizeof m.text, 0, IPC_NOWAIT));
  sc(SYS_msgctl, id, IPC_RMID, 0);
}
static void msgrcv_size(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  msgsend(id, 1, "abcdefgh", 0);
  struct sp_msg m;
  memset(&m, 0, sizeof m);
  T_ret("too_small", sc(SYS_msgrcv, id, &m, 4, 0, IPC_NOWAIT));
  T_ret("still_queued", sc(SYS_msgrcv, id, &m, 4, 0, IPC_NOWAIT | MSG_NOERROR));
  T_str("truncated", m.text);
  T_ret("now_empty", sc(SYS_msgrcv, id, &m, 4, 0, IPC_NOWAIT | MSG_NOERROR));
  T_ret("size_negative", sc(SYS_msgrcv, id, &m, -1, 0, IPC_NOWAIT));
  T_ret("bad_id", sc(SYS_msgrcv, 0x7ffffff, &m, 8, 0, IPC_NOWAIT));
  msgsend(id, 1, "x", 0);
  T_ret("bad_pointer", sc(SYS_msgrcv, id, SP_BADPTR, 8, 0, IPC_NOWAIT));
  sc(SYS_msgctl, id, IPC_RMID, 0);
}
static void msgrcv_block(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  T_ok("msgget", id);
  struct sp_msg m;
  /* interrupted by a signal handler: EINTR */
  got_alarm = 0;
  alarm_ms(30);
  T_ret("interrupted", sc(SYS_msgrcv, id, &m, sizeof m.text, 0, 0));
  T_bool("alarm_ran", got_alarm);
  /* woken by a child's send (the alarm is a 3 s safety net) */
  char arg[24];
  snprintf(arg, sizeof arg, "%ld", id);
  long pid = sp_child("ipc_msgsend", arg);
  alarm_ms(3000);
  memset(&m, 0, sizeof m);
  T_ret("woken", sc(SYS_msgrcv, id, &m, sizeof m.text, 7, 0));
  T_str("text", m.text);
  int st = -1;
  sp_reap(pid, &st);
  T_val("child", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
  struct sp_msqid_ds ds;
  memset(&ds, 0, sizeof ds);
  sc(SYS_msgctl, id, IPC_STAT, &ds);
  T_bool("lspid_child", ds.lspid == pid);
  T_bool("lrpid_self", ds.lrpid == sc(SYS_getpid));
  sc(SYS_msgctl, id, IPC_RMID, 0);
}

/* ---- msgctl ---- */
static void msgctl_stat(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0640);
  struct sp_msqid_ds ds;
  memset(&ds, 0, sizeof ds);
  T_ret("stat_empty", sc(SYS_msgctl, id, IPC_STAT, &ds));
  T_val("qnum0", (long)ds.qnum);
  T_val("mode", ds.perm.mode & 0777);
  T_bool("cuid_self", ds.perm.cuid == (unsigned)sc(SYS_getuid));
  T_bool("uid_self", ds.perm.uid == (unsigned)sc(SYS_getuid));
  T_bool("key_private", ds.perm.key == 0);
  T_val("lspid0", ds.lspid);
  msgsend(id, 1, "abc", 0);
  msgsend(id, 2, "defgh", 0);
  memset(&ds, 0, sizeof ds);
  sc(SYS_msgctl, id, IPC_STAT, &ds);
  T_val("qnum2", (long)ds.qnum);
  T_val("cbytes", (long)ds.cbytes);
  T_bool("lspid_self", ds.lspid == sc(SYS_getpid));
  T_ret("stat_bad_pointer", sc(SYS_msgctl, id, IPC_STAT, SP_BADPTR));
  T_ret("bad_cmd", sc(SYS_msgctl, id, 77, &ds));
  sc(SYS_msgctl, id, IPC_RMID, 0);
}
static void msgctl_set(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  struct sp_msqid_ds ds;
  memset(&ds, 0, sizeof ds);
  sc(SYS_msgctl, id, IPC_STAT, &ds);
  ds.perm.mode = 0644;
  T_ret("set_mode", sc(SYS_msgctl, id, IPC_SET, &ds));
  memset(&ds, 0, sizeof ds);
  sc(SYS_msgctl, id, IPC_STAT, &ds);
  T_val("mode_now", ds.perm.mode & 0777);
  ds.qbytes = 1UL << 30;
  T_ret("raise_qbytes", sc(SYS_msgctl, id, IPC_SET, &ds));
  sc(SYS_msgctl, id, IPC_STAT, &ds);
  ds.perm.uid = 0;
  T_ret("give_to_root", sc(SYS_msgctl, id, IPC_SET, &ds));
  sc(SYS_msgctl, id, IPC_RMID, 0);
}
static void msgctl_rmid(void) {
  long id = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600);
  msgsend(id, 1, "x", 0);
  T_ret("rmid", sc(SYS_msgctl, id, IPC_RMID, 0));
  T_ret("rmid_again", sc(SYS_msgctl, id, IPC_RMID, 0));
  struct sp_msqid_ds ds;
  T_ret("stat_after", sc(SYS_msgctl, id, IPC_STAT, &ds));
  T_ret("send_after", msgsend(id, 1, "x", IPC_NOWAIT));
  struct sp_msg m;
  T_ret("recv_after", sc(SYS_msgrcv, id, &m, 8, 0, IPC_NOWAIT));
  T_ret("negative_id", sc(SYS_msgctl, -1, IPC_STAT, &ds));
}

/* ---- semget ---- */
static void semget_basic(void) {
  long id = semget_n(3);
  T_ok("private", id);
  struct sp_semid_ds ds;
  memset(&ds, 0, sizeof ds);
  T_ret("stat", semctl4(id, 0, IPC_STAT, (long)&ds));
  T_val("nsems", (long)ds.nsems);
  T_val("mode", ds.perm.mode & 0777);
  T_bool("cuid_self", ds.perm.cuid == (unsigned)sc(SYS_getuid));
  T_ret("initial_val", semctl4(id, 2, GETVAL, 0));
  long k = ipckey(4);
  long kid = sc(SYS_semget, k, 2, IPC_CREAT | IPC_EXCL | 0600);
  T_ok("key_create", kid);
  T_ret("key_excl_again", sc(SYS_semget, k, 2, IPC_CREAT | IPC_EXCL | 0600));
  T_bool("key_open_zero", sc(SYS_semget, k, 0, 0) == kid);
  T_bool("key_open_fewer", sc(SYS_semget, k, 1, 0) == kid);
  T_ret("key_open_more", sc(SYS_semget, k, 3, 0));
  T_ret("missing_key", sc(SYS_semget, ipckey(5), 1, 0600));
  if (id >= 0) semctl4(id, 0, IPC_RMID, 0);
  if (kid >= 0) semctl4(kid, 0, IPC_RMID, 0);
}
static void semget_errors(void) {
  T_ret("nsems_over", sc(SYS_semget, IPC_PRIVATE, 100000, IPC_CREAT | 0600));
  T_ret("nsems_zero", sc(SYS_semget, IPC_PRIVATE, 0, IPC_CREAT | 0600));
  T_ret("nsems_neg", sc(SYS_semget, IPC_PRIVATE, -1, IPC_CREAT | 0600));
}

/* ---- semop / semtimedop ---- */
static void semop_basic(void) {
  long id = semget_n(2);
  T_ret("inc", semop1(id, 0, 1, 0));
  T_ret("val1", semctl4(id, 0, GETVAL, 0));
  T_ret("inc3", semop1(id, 0, 3, 0));
  T_ret("dec2", semop1(id, 0, -2, 0));
  T_ret("val2", semctl4(id, 0, GETVAL, 0));
  T_ret("dec_too_much_nowait", semop1(id, 0, -3, IPC_NOWAIT));
  T_ret("zero_wait_nonzero_nowait", semop1(id, 0, 0, IPC_NOWAIT));
  T_ret("zero_wait_on_zero", semop1(id, 1, 0, 0));
  T_ret("bad_semnum", semop1(id, 5, 1, 0));
  struct sp_sembuf b = {0, 1, 0};
  T_ret("nsops_zero", sc(SYS_semop, id, &b, 0));
  T_ret("bad_pointer", sc(SYS_semop, id, SP_BADPTR, 1));
  T_ret("bad_id", sc(SYS_semop, 0x7ffffff, &b, 1));
  T_bool("getpid_self", semctl4(id, 0, GETPID, 0) == sc(SYS_getpid));
  semctl4(id, 0, IPC_RMID, 0);
}
static void semop_atomic(void) {
  long id = semget_n(2);
  struct sp_sembuf ops[2] = {{0, 1, 0}, {1, -1, IPC_NOWAIT}};
  T_ret("second_blocks", sc(SYS_semop, id, ops, 2));
  T_ret("first_not_applied", semctl4(id, 0, GETVAL, 0));
  semctl4(id, 1, SETVAL, 1);
  T_ret("both_apply", sc(SYS_semop, id, ops, 2));
  T_ret("val0", semctl4(id, 0, GETVAL, 0));
  T_ret("val1", semctl4(id, 1, GETVAL, 0));
  /* the same semaphore twice in one call */
  struct sp_sembuf twice[2] = {{0, -1, 0}, {0, -1, IPC_NOWAIT}};
  T_ret("same_twice_blocks", sc(SYS_semop, id, twice, 2));
  T_ret("val0_after", semctl4(id, 0, GETVAL, 0));
  semctl4(id, 0, IPC_RMID, 0);
}
static void semop_undo(void) {
  long id = semget_n(1);
  T_ok("semget", id);
  char arg[24];
  snprintf(arg, sizeof arg, "%ld", id);
  long pid = sp_child("ipc_semundo", arg);
  int st = -1;
  sp_reap(pid, &st);
  T_val("child", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
  T_ret("undone", semctl4(id, 0, GETVAL, 0));
  T_ret("own_undo", semop1(id, 0, 2, SEM_UNDO));
  T_ret("val", semctl4(id, 0, GETVAL, 0));
  semctl4(id, 0, IPC_RMID, 0);
}
static void semop_rmid_wakes(void) {
  /* a child waits in semtimedop; removing the set wakes it with EIDRM */
  long id = semget_n(1);
  T_ok("semget", id);
  char arg[24];
  snprintf(arg, sizeof arg, "%ld", id);
  long pid = sp_child("ipc_semwait", arg);
  long n = 0;
  for (int i = 0; i < 100 && (n = semctl4(id, 0, GETNCNT, 0)) == 0; i++) msleep(10);
  T_ret("ncnt", n);
  T_ret("rmid", semctl4(id, 0, IPC_RMID, 0));
  int st = -1;
  sp_reap(pid, &st);
  T_str("child", !WIFEXITED(st) ? "killed" : WEXITSTATUS(st) ? errname(WEXITSTATUS(st)) : "ok");
}
static void semtimedop_basic(void) {
  long id = semget_n(1);
  struct sp_sembuf b = {0, -1, 0};
  struct timespec ts = {0, 20000000};
  T_ret("timeout", sc(SYS_semtimedop, id, &b, 1, &ts));
  struct timespec bad = {0, 1000000000L};
  T_ret("bad_timeout", sc(SYS_semtimedop, id, &b, 1, &bad));
  struct timespec negt = {-1, 0};
  T_ret("negative_timeout", sc(SYS_semtimedop, id, &b, 1, &negt));
  struct sp_sembuf inc = {0, 1, 0};
  T_ret("inc", sc(SYS_semtimedop, id, &inc, 1, &ts));
  T_ret("dec", sc(SYS_semtimedop, id, &b, 1, &ts));
  T_ret("null_timeout_nowait", (b.flg = IPC_NOWAIT, sc(SYS_semtimedop, id, &b, 1, 0)));
  semctl4(id, 0, IPC_RMID, 0);
}
static void semtimedop_wakeup(void) {
  /* a child adds one after 50 ms while we wait up to 3 s */
  long id = semget_n(1);
  T_ok("semget", id);
  char arg[24];
  snprintf(arg, sizeof arg, "%ld", id);
  long pid = sp_child("ipc_seminc", arg);
  struct sp_sembuf b = {0, -1, 0};
  struct timespec ts = {3, 0};
  T_ret("woken", sc(SYS_semtimedop, id, &b, 1, &ts));
  int st = -1;
  sp_reap(pid, &st);
  T_val("child", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
  T_ret("val", semctl4(id, 0, GETVAL, 0));
  T_bool("getpid_self", semctl4(id, 0, GETPID, 0) == sc(SYS_getpid));
  semctl4(id, 0, IPC_RMID, 0);
}

/* ---- semctl ---- */
static void semctl_vals(void) {
  long id = semget_n(3);
  T_ret("setval", semctl4(id, 1, SETVAL, 5));
  T_ret("getval", semctl4(id, 1, GETVAL, 0));
  T_bool("setval_sets_pid", semctl4(id, 1, GETPID, 0) == sc(SYS_getpid));
  unsigned short in[3] = {1, 2, 3}, out[3] = {9, 9, 9};
  T_ret("setall", semctl4(id, 0, SETALL, (long)in));
  T_ret("getall", semctl4(id, 0, GETALL, (long)out));
  T_val("all0", out[0]);
  T_val("all1", out[1]);
  T_val("all2", out[2]);
  T_ret("ncnt", semctl4(id, 0, GETNCNT, 0));
  T_ret("zcnt", semctl4(id, 0, GETZCNT, 0));
  T_ret("setval_max", semctl4(id, 0, SETVAL, 32767));
  T_ret("setval_over", semctl4(id, 0, SETVAL, 32768));
  T_ret("setval_neg", semctl4(id, 0, SETVAL, -1));
  unsigned short over[3] = {1, 40000, 1};
  T_ret("setall_over", semctl4(id, 0, SETALL, (long)over));
  T_ret("getval_after_bad_setall", semctl4(id, 0, GETVAL, 0));
  semctl4(id, 0, IPC_RMID, 0);
}
static void semctl_errors(void) {
  long id = semget_n(2);
  T_ret("semnum_out", semctl4(id, 2, GETVAL, 0));
  T_ret("semnum_neg", semctl4(id, -1, SETVAL, 1));
  T_ret("bad_cmd", semctl4(id, 0, 99, 0));
  T_ret("getall_bad_pointer", semctl4(id, 0, GETALL, (long)SP_BADPTR));
  T_ret("stat_bad_pointer", semctl4(id, 0, IPC_STAT, (long)SP_BADPTR));
  T_ret("bad_id", semctl4(0x7ffffff, 0, GETVAL, 0));
  T_ret("rmid", semctl4(id, 0, IPC_RMID, 0));
  T_ret("getval_after", semctl4(id, 0, GETVAL, 0));
  T_ret("rmid_again", semctl4(id, 0, IPC_RMID, 0));
  T_ret("semop_after", semop1(id, 0, 1, 0));
}
static void semctl_counts(void) {
  /* a child waits for a decrement; GETNCNT sees it, SETVAL lets it through */
  long id = semget_n(1);
  T_ok("semget", id);
  char arg[24];
  snprintf(arg, sizeof arg, "%ld", id);
  long pid = sp_child("ipc_semwait", arg);
  long n = 0;
  for (int i = 0; i < 100 && (n = semctl4(id, 0, GETNCNT, 0)) == 0; i++) msleep(10);
  T_ret("ncnt_waiting", n);
  T_ret("zcnt", semctl4(id, 0, GETZCNT, 0));
  T_ret("release", semctl4(id, 0, SETVAL, 1));
  int st = -1;
  sp_reap(pid, &st);
  T_str("child", !WIFEXITED(st) ? "killed" : WEXITSTATUS(st) ? errname(WEXITSTATUS(st)) : "ok");
  T_ret("val", semctl4(id, 0, GETVAL, 0));
  T_ret("ncnt_after", semctl4(id, 0, GETNCNT, 0));
  T_bool("getpid_child", semctl4(id, 0, GETPID, 0) == pid);
  semctl4(id, 0, IPC_RMID, 0);
}
static void semctl_set(void) {
  long id = semget_n(1);
  struct sp_semid_ds ds;
  memset(&ds, 0, sizeof ds);
  semctl4(id, 0, IPC_STAT, (long)&ds);
  ds.perm.mode = 0640;
  T_ret("set_mode", semctl4(id, 0, IPC_SET, (long)&ds));
  memset(&ds, 0, sizeof ds);
  semctl4(id, 0, IPC_STAT, (long)&ds);
  T_val("mode_now", ds.perm.mode & 0777);
  ds.perm.uid = 0;
  T_ret("give_to_root", semctl4(id, 0, IPC_SET, (long)&ds));
  semctl4(id, 0, IPC_RMID, 0);
}

/* ---- shared memory (UC.OS answers ENOSYS today) ---- */
static int addr_err(long r) { return (unsigned long)r > -4096UL; }
static void shm_basic(void) {
  long id = sc(SYS_shmget, IPC_PRIVATE, 4096, IPC_CREAT | 0600);
  T_ok("create", id);
  long a = sc(SYS_shmat, id, 0, 0);
  T_ret("attach", addr_err(a) ? a : 0);
  if (!addr_err(a)) {
    char *p = (char *)a;
    T_bool("zeroed", p[0] == 0 && p[4095] == 0);
    p[0] = 'u'; p[4095] = 'c';
    long b = sc(SYS_shmat, id, 0, 0); /* a second view of the same pages */
    T_ret("attach2", addr_err(b) ? b : 0);
    if (!addr_err(b)) {
      T_bool("shared", ((char *)b)[0] == 'u' && ((char *)b)[4095] == 'c');
      sc(SYS_shmdt, b);
    }
    T_ret("detach", sc(SYS_shmdt, a));
    T_ret("detach_again", sc(SYS_shmdt, a));
  }
  T_ret("rmid", id >= 0 ? sc(SYS_shmctl, id, IPC_RMID, 0) : id);
}
static void shmget_errors(void) {
  long r = sc(SYS_shmget, IPC_PRIVATE, 0, IPC_CREAT | 0600);
  T_ret("size_zero", r);
  if (r >= 0) sc(SYS_shmctl, r, IPC_RMID, 0);
  T_ret("missing_key", sc(SYS_shmget, ipckey(6), 4096, 0600));
  long a = sc(SYS_shmat, 0x7ffffff, 0, 0);
  T_ret("bad_id_attach", addr_err(a) ? a : 0);
}

const struct tcase cases_ipc[] = {
  {"mq_open", "create", mq_open_create},
  {"mq_open", "errors", mq_open_errors},
  {"mq_open", "mode", mq_open_mode},
  {"mq_unlink", "basic", mq_unlink_basic},
  {"mq_timedsend", "priority", mq_send_priority},
  {"mq_timedsend", "errors", mq_send_errors},
  {"mq_timedsend", "timeout", mq_send_timeout},
  {"mq_timedreceive", "errors", mq_recv_errors},
  {"mq_timedreceive", "wakeup", mq_recv_wakeup},
  {"mq_getsetattr", "basic", mq_getsetattr_basic},
  {"mq_getsetattr", "errors", mq_getsetattr_errors},
  {"mq_notify", "register", mq_notify_register},
  {"mq_notify", "signal", mq_notify_signal},
  {"msgget", "basic", msgget_basic},
  {"msgget", "perm", msgget_perm},
  {"msgsnd", "basic", msgsnd_basic},
  {"msgsnd", "full", msgsnd_full},
  {"msgrcv", "types", msgrcv_types},
  {"msgrcv", "size", msgrcv_size},
  {"msgrcv", "block", msgrcv_block},
  {"msgctl", "stat", msgctl_stat},
  {"msgctl", "set", msgctl_set},
  {"msgctl", "rmid", msgctl_rmid},
  {"semget", "basic", semget_basic},
  {"semget", "errors", semget_errors},
  {"semop", "basic", semop_basic},
  {"semop", "atomic", semop_atomic},
  {"semop", "undo", semop_undo},
  {"semop", "rmid_wakes", semop_rmid_wakes},
  {"semtimedop", "basic", semtimedop_basic},
  {"semtimedop", "wakeup", semtimedop_wakeup},
  {"semctl", "vals", semctl_vals},
  {"semctl", "errors", semctl_errors},
  {"semctl", "counts", semctl_counts},
  {"semctl", "set", semctl_set},
  {"shmat", "basic", shm_basic},
  {"shmget", "errors", shmget_errors},
  {0, 0, 0},
};

/* ---- child helpers ---- */
static int c_mqsend(const char *name) {
  msleep(50);
  long fd = sc(SYS_mq_open, name, O_WRONLY, 0, 0);
  if (fd < 0) return 1;
  long r = sc(SYS_mq_timedsend, fd, "from-child", 10, 7, 0);
  return r < 0 ? 2 : 0;
}
static int c_msgsend(const char *arg) {
  msleep(50);
  long id = atol(arg);
  msgsend(id, 3, "wrong-type", 0); /* the parent waits for type 7 only */
  return msgsend(id, 7, "from-child", 0) < 0 ? 1 : 0;
}
static int c_semundo(const char *arg) {
  long r = semop1(atol(arg), 0, 3, SEM_UNDO);
  return r < 0 ? (int)-r : 0;
}
static int c_seminc(const char *arg) {
  msleep(50);
  long r = semop1(atol(arg), 0, 1, 0);
  return r < 0 ? (int)-r : 0;
}
static int c_semwait(const char *arg) {
  struct sp_sembuf b = {0, -1, 0};
  struct timespec ts = {3, 0};
  long r = sc(SYS_semtimedop, atol(arg), &b, 1, &ts);
  return r < 0 ? (int)-r : 0;
}
const struct tchild children_ipc[] = {
  {"ipc_mqsend", c_mqsend},
  {"ipc_msgsend", c_msgsend},
  {"ipc_semundo", c_semundo},
  {"ipc_seminc", c_seminc},
  {"ipc_semwait", c_semwait},
  {0, 0},
};

/* ---- benchmarks ---- */
static long b_mq = -1, b_msg = -1, b_sem = -1;
static char b_mqname[64];
static int bs_mq(void) { b_mq = mqopen("bench", O_RDWR | O_CREAT | O_EXCL, 0600, 4, 64, b_mqname); return b_mq < 0; }
static void bd_mq(void) { if (b_mq >= 0) sc(SYS_close, b_mq); b_mq = -1; sc(SYS_mq_unlink, b_mqname); }
static int bs_msg(void) { b_msg = sc(SYS_msgget, IPC_PRIVATE, IPC_CREAT | 0600); return b_msg < 0; }
static void bd_msg(void) { if (b_msg >= 0) sc(SYS_msgctl, b_msg, IPC_RMID, 0); b_msg = -1; }
static int bs_sem(void) { b_sem = semget_n(1); return b_sem < 0; }
static void bd_sem(void) { if (b_sem >= 0) semctl4(b_sem, 0, IPC_RMID, 0); b_sem = -1; }
SP_BATCH static int b_mqpair(long n) {
  char buf[64];
  memset(buf, 'm', sizeof buf);
  for (long i = 0; i < n; i++) {
    if (sc(SYS_mq_timedsend, b_mq, buf, 64, 0, 0)) return -1;
    if (sc(SYS_mq_timedreceive, b_mq, buf, 64, 0, 0) != 64) return -1;
  }
  return 0;
}
SP_BATCH static int b_mqattr(long n) {
  struct sp_mq_attr a;
  for (long i = 0; i < n; i++) if (sc(SYS_mq_getsetattr, b_mq, 0, &a)) return -1;
  return 0;
}
SP_BATCH static int b_msgpair(long n) {
  struct sp_msg m;
  m.type = 1;
  memset(m.text, 'm', 64);
  for (long i = 0; i < n; i++) {
    if (sc(SYS_msgsnd, b_msg, &m, 64, 0)) return -1;
    if (sc(SYS_msgrcv, b_msg, &m, 64, 0, 0) != 64) return -1;
  }
  return 0;
}
SP_BATCH static int b_sempair(long n) {
  struct sp_sembuf up = {0, 1, 0}, down = {0, -1, 0};
  for (long i = 0; i < n; i++) {
    if (sc(SYS_semop, b_sem, &up, 1)) return -1;
    if (sc(SYS_semop, b_sem, &down, 1)) return -1;
  }
  return 0;
}
SP_BATCH static int b_getval(long n) {
  for (long i = 0; i < n; i++) if (semctl4(b_sem, 0, GETVAL, 0)) return -1;
  return 0;
}
const struct tbench bench_ipc[] = {
  {"mq_timedsend", "mq send+receive 64 B (pair)", bs_mq, b_mqpair, bd_mq},
  {"mq_getsetattr", "mq_getsetattr read", bs_mq, b_mqattr, bd_mq},
  {"msgsnd", "msgsnd+msgrcv 64 B (pair)", bs_msg, b_msgpair, bd_msg},
  {"semop", "semop +1 then -1 (pair)", bs_sem, b_sempair, bd_sem},
  {"semctl", "semctl GETVAL", bs_sem, b_getval, bd_sem},
  {0, 0, 0, 0, 0},
};
