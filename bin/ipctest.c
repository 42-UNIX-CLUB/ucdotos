// SPDX-License-Identifier: GPL-2.0-or-later
/* ipctest: POSIX message queues and System V message queues and semaphores.
 *
 *   ipctest              every check; last line "ipctest: N checks, M failed"
 *   ipctest fuzz SEED N  three workers make N random IPC calls each, then the heap must
 *                        come back to its size from before (kernel/ipc.c leaks nothing)
 *
 * It re-runs itself as helper children ("ipctest child-NAME ..."). It also builds on
 * Linux with the host compiler, so its expectations can be checked against Linux:
 *   cc -O2 -o ipctest bin/ipctest.c && ./ipctest
 * Checks that depend on being root or not look at geteuid(). */
#define _GNU_SOURCE /* glibc: MSG_EXCEPT, semtimedop, the *_STAT_ANY commands */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <mqueue.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <sys/sysinfo.h>
#ifndef SI_MESGQ
#define SI_MESGQ (-3)
#endif

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)
static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
static void sleep_ms(int ms) { struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&ts, 0); }
static long heap_used(void) { struct sysinfo si; return sysinfo(&si) ? -1 : (long)si.bufferram; }
union semun { int val; struct semid_ds *buf; unsigned short *array; struct seminfo *__buf; };
static const char *self = "/bin/ipctest";

static pid_t child4(const char *mode, const char *a, const char *b, const char *c, const char *d) {
  char name[64];
  snprintf(name, sizeof name, "child-%s", mode);
  char *av[] = {"ipctest", name, (char *)a, (char *)b, (char *)c, (char *)d, 0};
  pid_t pid;
  extern char **environ;
  return posix_spawn(&pid, self, 0, 0, av, environ) ? -1 : pid;
}
static pid_t child(const char *mode, const char *a, const char *b, const char *c) { return child4(mode, a, b, c, 0); }
static int reap(pid_t pid) { int st; return waitpid(pid, &st, 0) == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1; }
/* until the process sleeps in a system call (or 2 s pass) */
static int is_sleeping(pid_t pid) {
#ifdef __wasm__
  struct procinfo pi; /* state 3: sleeping in a system call */
  for (int i = 0; __syscall2(SYS_procinfo, i, &pi) == 0; i++) if (pi.pid == pid) return pi.state == 3;
  return 0;
#else
  char path[64], buf[256];
  snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
  int fd = open(path, O_RDONLY);
  if (fd < 0) return 0;
  int n = read(fd, buf, sizeof buf - 1);
  close(fd);
  if (n <= 0) return 0;
  buf[n] = 0;
  char *p = strrchr(buf, ')');
  return p && p[1] == ' ' && p[2] == 'S';
#endif
}
static int wait_sleeping(pid_t pid) {
  for (int i = 0; i < 2000; i++) { if (is_sleeping(pid)) return 1; sleep_ms(1); }
  return 0;
}
static struct timespec abs_in(int ms) {
  struct timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  t.tv_nsec += (ms % 1000) * 1000000L; t.tv_sec += ms / 1000 + t.tv_nsec / 1000000000L; t.tv_nsec %= 1000000000L;
  return t;
}
static volatile int got_sig, got_code, got_val, got_pid;
static void on_info(int s, siginfo_t *si, void *u) {
  (void)u; got_sig = s; got_code = si->si_code; got_pid = si->si_pid;
#ifdef __wasm__
  got_val = si->si_status; /* where Linux's si_value sits; this libc has no si_value field yet */
#else
  got_val = si->si_value.sival_int;
#endif
}
static void on_plain(int s) { got_sig = s; }
static volatile double nap_ms;
static void on_nap(int s) { (void)s; double t0 = now_ms(); struct timespec t = {0, 10000000L}; nanosleep(&t, 0); nap_ms = now_ms() - t0; }
static void handler(int sig, int info, int flags) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  if (info) { sa.sa_sigaction = on_info; sa.sa_flags = SA_SIGINFO | flags; } else { sa.sa_handler = on_plain; sa.sa_flags = flags; }
  sigaction(sig, &sa, 0);
}

/* ---------------- helper children ---------------- */
static int run_child(int argc, char **argv) {
  const char *m = argv[1] + 6;
  const char *a = argc > 2 ? argv[2] : "", *b = argc > 3 ? argv[3] : "0";
  if (!strcmp(m, "mqrecv")) { /* blocks until a message comes */
    mqd_t q = mq_open(a, O_RDONLY);
    char buf[8192]; unsigned prio = 0;
    ssize_t n = mq_receive(q, buf, sizeof buf, &prio);
    return n == 5 && !memcmp(buf, "hello", 5) && prio == 7 ? 0 : 1;
  }
  if (!strcmp(m, "mqsend")) { mqd_t q = mq_open(a, O_WRONLY); return mq_send(q, "late", 4, atoi(b)) == 0 ? 0 : 1; }
  if (!strcmp(m, "mqnotify")) { /* someone else holds the registration */
    mqd_t q = mq_open(a, O_RDONLY);
    struct sigevent ev; memset(&ev, 0, sizeof ev); ev.sigev_notify = SIGEV_NONE;
    return mq_notify(q, &ev) < 0 && errno == EBUSY ? 0 : 1;
  }
  if (!strcmp(m, "msgrcv")) {
    char buf[64];
    if (argc > 4) handler(SIGUSR1, 0, SA_RESTART);
    ssize_t n = msgrcv(atoi(a), buf, sizeof buf - sizeof(long), atol(b), 0);
    if (n >= 0) return *(long *)buf == atol(b) ? 0 : 1;
    return errno == EIDRM ? 2 : errno == EINTR ? 3 : 4;
  }
  if (!strcmp(m, "semop")) { /* argv: id, num, op, [undo|sig] */
    struct sembuf op = {(unsigned short)atoi(b), (short)atoi(argv[4]), 0};
    if (argc > 5 && !strcmp(argv[5], "undo")) op.sem_flg = SEM_UNDO;
    if (argc > 5 && !strcmp(argv[5], "sig")) handler(SIGUSR1, 0, SA_RESTART);
    if (semop(atoi(a), &op, 1) == 0) return 0;
    return errno == EIDRM ? 2 : errno == EINTR ? 3 : 4;
  }
  if (!strcmp(m, "sleepshare")) { /* a SA_RESTART handler sleeps 10 ms while mq_timedreceive waits */
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_nap; sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, 0);
    mqd_t q = mq_open(a, O_RDONLY);
    char buf[8192];
    struct timespec t = abs_in(300);
    double t0 = now_ms();
    ssize_t r = mq_timedreceive(q, buf, sizeof buf, 0, &t);
    double total = now_ms() - t0;
    printf("  info  handler nanosleep(10 ms) took %.1f ms; mq_timedreceive returned %ld (%s) after %.1f ms\n", nap_ms, (long)r, r < 0 ? strerror(errno) : "ok", total);
    return nap_ms < 50 && r < 0 && errno == ETIMEDOUT && total >= 280 ? 0 : 1;
  }
  if (!strcmp(m, "semop2")) { struct sembuf o[2] = {{0, (short)atoi(b), 0}, {0, (short)atoi(argv[4]), 0}}; return semop(atoi(a), o, 2) == 0 ? 0 : 4; }
  if (!strcmp(m, "killparent")) { sleep_ms(atoi(a)); kill(getppid(), SIGUSR1); return 0; }
  if (!strcmp(m, "pingpong")) { /* wait on 0, post 1, N times */
    int id = atoi(a), n = atoi(b);
    struct sembuf p = {0, -1, 0}, v = {1, 1, 0};
    for (int i = 0; i < n; i++) if (semop(id, &p, 1) || semop(id, &v, 1)) return 1;
    return 0;
  }
  return 99;
}

/* ---------------- POSIX message queues ---------------- */
static void test_mq(void) {
  printf("POSIX message queues\n");
  int root = geteuid() == 0;
  const char *Q = "/ipctest-q";
  mq_unlink(Q);
  errno = 0;
  CHECK("mq_open: a name without a leading slash is EINVAL", mq_open("ipctest", O_RDWR | O_CREAT, 0600, 0) < 0 && errno == EINVAL);
  CHECK("mq_open: a slash inside the name is EACCES", mq_open("/a/b", O_RDWR | O_CREAT, 0600, 0) < 0 && errno == EACCES);
  char longname[300]; longname[0] = '/'; memset(longname + 1, 'n', 260); longname[261] = 0;
  CHECK("mq_open: a name over 255 bytes is ENAMETOOLONG", mq_open(longname, O_RDWR | O_CREAT, 0600, 0) < 0 && errno == ENAMETOOLONG);
  CHECK("mq_open: no such queue without O_CREAT is ENOENT", mq_open(Q, O_RDWR) < 0 && errno == ENOENT);
  struct mq_attr bad = {0, 0, 16, 0, {0}};
  CHECK("mq_open: mq_maxmsg 0 is EINVAL", mq_open(Q, O_RDWR | O_CREAT, 0600, &bad) < 0 && errno == EINVAL);
  if (!root) { struct mq_attr big = {0, 11, 16, 0, {0}}; CHECK("mq_open: more than msg_max (10) unprivileged is EINVAL", mq_open(Q, O_RDWR | O_CREAT, 0600, &big) < 0 && errno == EINVAL); }
  mqd_t q = mq_open(Q, O_RDWR | O_CREAT | O_EXCL, 0600, 0);
  CHECK("mq_open: O_CREAT | O_EXCL makes a queue", q >= 0);
  CHECK("mq_open: O_EXCL on an existing queue is EEXIST", mq_open(Q, O_RDWR | O_CREAT | O_EXCL, 0600, 0) < 0 && errno == EEXIST);
  CHECK("mq_open: the descriptor is close-on-exec", fcntl(q, F_GETFD) == FD_CLOEXEC);
  struct mq_attr at;
  CHECK("mq_getattr: defaults 10 messages of 8192 bytes", mq_getattr(q, &at) == 0 && at.mq_maxmsg == 10 && at.mq_msgsize == 8192 && at.mq_curmsgs == 0 && at.mq_flags == 0);
  /* priorities: highest first, oldest first within one priority */
  static const struct { const char *s; unsigned p; } in[] = {{"a", 1}, {"b", 5}, {"c", 5}, {"d", 0}, {"e", 31}};
  int ok = 1;
  for (int i = 0; i < 5; i++) ok &= mq_send(q, in[i].s, 1, in[i].p) == 0;
  CHECK("mq_send: five messages", ok);
  CHECK("mq_getattr: mq_curmsgs is 5", mq_getattr(q, &at) == 0 && at.mq_curmsgs == 5);
  { char line[128] = {0}; int n = read(q, line, sizeof line - 1);
    CHECK("read on a queue: the status line shows QSIZE:5", n > 0 && !strncmp(line, "QSIZE:5 ", 8)); }
  char buf[8192], order[6] = {0}; unsigned prios[5];
  CHECK("mq_receive: a buffer below mq_msgsize is EMSGSIZE", mq_receive(q, buf, 100, 0) < 0 && errno == EMSGSIZE);
  for (int i = 0; i < 5; i++) { if (mq_receive(q, buf, sizeof buf, &prios[i]) != 1) ok = 0; order[i] = buf[0]; }
  CHECK("mq_receive: order by priority, then age (e b c a d)", ok && !strcmp(order, "ebcad"));
  CHECK("mq_receive: priorities reported (31 5 5 1 0)", prios[0] == 31 && prios[1] == 5 && prios[2] == 5 && prios[3] == 1 && prios[4] == 0);
  CHECK("mq_send: a message over mq_msgsize is EMSGSIZE", mq_send(q, buf, 8193, 0) < 0 && errno == EMSGSIZE);
  CHECK("mq_send: priority 32768 is EINVAL", mq_send(q, "x", 1, 32768) < 0 && errno == EINVAL);
  CHECK("mq_send: a zero-length message", mq_send(q, "", 0, 3) == 0 && mq_receive(q, buf, sizeof buf, 0) == 0);
  /* non-blocking and attributes */
  struct mq_attr nb = {O_NONBLOCK, 0, 0, 0, {0}}, old;
  CHECK("mq_setattr: O_NONBLOCK on, old flags 0", mq_setattr(q, &nb, &old) == 0 && old.mq_flags == 0);
  CHECK("mq_receive: empty and non-blocking is EAGAIN", mq_receive(q, buf, sizeof buf, 0) < 0 && errno == EAGAIN);
  for (int i = 0; i < 10; i++) ok &= mq_send(q, "f", 1, 0) == 0;
  CHECK("mq_send: full and non-blocking is EAGAIN", ok && mq_send(q, "f", 1, 0) < 0 && errno == EAGAIN);
  CHECK("mq_send: a bad pointer on a full queue is EFAULT, not EAGAIN", mq_send(q, (char *)0xfffffff0ul, 1, 0) < 0 && errno == EFAULT); /* past the end of memory: low addresses are valid in wasm */
  struct pollfd pf = {q, POLLIN | POLLOUT, 0};
  CHECK("poll: a full queue is readable, not writable", poll(&pf, 1, 0) == 1 && pf.revents == POLLIN);
  for (int i = 0; i < 10; i++) mq_receive(q, buf, sizeof buf, 0);
  pf.revents = 0;
  CHECK("poll: an empty queue is writable, not readable", poll(&pf, 1, 0) == 1 && pf.revents == POLLOUT);
  struct mq_attr bl = {0, 0, 0, 0, {0}};
  CHECK("mq_setattr: flags other than O_NONBLOCK are EINVAL", (bl.mq_flags = 1, mq_setattr(q, &bl, 0) < 0 && errno == EINVAL));
  bl.mq_flags = 0;
  mq_setattr(q, &bl, 0);
  /* timeouts */
  struct timespec t = abs_in(60);
  double t0 = now_ms();
  CHECK("mq_timedreceive: times out with ETIMEDOUT", mq_timedreceive(q, buf, sizeof buf, 0, &t) < 0 && errno == ETIMEDOUT);
  CHECK("mq_timedreceive: ...after about 60 ms", now_ms() - t0 >= 50);
  t.tv_sec -= 5;
  t0 = now_ms();
  CHECK("mq_timedreceive: a past deadline fails at once", mq_timedreceive(q, buf, sizeof buf, 0, &t) < 0 && errno == ETIMEDOUT && now_ms() - t0 < 30);
  struct timespec badt = {0, 2000000000L};
  mq_send(q, "z", 1, 0);
  CHECK("mq_timedreceive: a bad timespec is EINVAL even with a message waiting", mq_timedreceive(q, buf, sizeof buf, 0, &badt) < 0 && errno == EINVAL);
  CHECK("mq_timedreceive: ...and the message is still there", mq_receive(q, buf, sizeof buf, 0) == 1);
  /* blocking between processes */
  pid_t c = child("mqrecv", Q, 0, 0);
  CHECK("blocked receiver: it sleeps", c > 0 && wait_sleeping(c));
  pf.events = POLLIN; pf.revents = 0;
  CHECK("blocked receiver: poll in the sender sees no message", poll(&pf, 1, 0) == 0);
  mq_send(q, "hello", 5, 7);
  CHECK("blocked receiver: woken with the message and its priority", reap(c) == 0);
  for (int i = 0; i < 10; i++) mq_send(q, "f", 1, 0);
  c = child("mqsend", Q, "9", 0);
  CHECK("blocked sender: it sleeps on a full queue", c > 0 && wait_sleeping(c));
  unsigned pr = 0;
  mq_receive(q, buf, sizeof buf, &pr);
  CHECK("blocked sender: room made, its send completes", reap(c) == 0);
  CHECK("blocked sender: its priority 9 message comes first", mq_receive(q, buf, sizeof buf, &pr) == 4 && pr == 9 && !memcmp(buf, "late", 4));
  for (int i = 0; i < 9; i++) mq_receive(q, buf, sizeof buf, 0);
  /* mq_notify */
  handler(SIGUSR2, 1, SA_RESTART);
  struct sigevent ev; memset(&ev, 0, sizeof ev);
  ev.sigev_notify = SIGEV_SIGNAL; ev.sigev_signo = SIGUSR2; ev.sigev_value.sival_int = 1234;
  CHECK("mq_notify: register for SIGUSR2", mq_notify(q, &ev) == 0);
  CHECK("mq_notify: a second registration is EBUSY", mq_notify(q, &ev) < 0 && errno == EBUSY);
  c = child("mqnotify", Q, 0, 0);
  CHECK("mq_notify: another process gets EBUSY too", reap(c) == 0);
  got_sig = 0;
  c = child("mqsend", Q, "2", 0);
  reap(c);
  CHECK("mq_notify: the signal came when a message reached the empty queue", got_sig == SIGUSR2);
  CHECK("mq_notify: si_code is SI_MESGQ, si_pid the sender", got_code == SI_MESGQ && got_pid == c);
  CHECK("mq_notify: the value travels with it", got_val == 1234);
  CHECK("mq_notify: the registration was used up", mq_notify(q, &ev) == 0);
  got_sig = 0;
  mq_send(q, "x", 1, 0); /* not empty before: no signal */
  getpid();
  CHECK("mq_notify: no signal when the queue was not empty", got_sig == 0);
  mq_receive(q, buf, sizeof buf, 0); mq_receive(q, buf, sizeof buf, 0);
  CHECK("mq_notify: NULL removes the registration", mq_notify(q, 0) == 0 && mq_notify(q, &ev) == 0 && mq_notify(q, 0) == 0);
  c = child("mqrecv", Q, 0, 0);
  wait_sleeping(c);
  mq_notify(q, &ev);
  got_sig = 0;
  mq_send(q, "hello", 5, 7);
  CHECK("mq_notify: no signal while a receiver was waiting", reap(c) == 0 && got_sig == 0);
  mq_notify(q, 0);
  { int d = dup(q);
    CHECK("mq_notify: register, then close a duplicate", mq_notify(q, &ev) == 0 && close(d) == 0);
    CHECK("mq_notify: closing any descriptor of the queue dropped the registration", mq_notify(q, &ev) == 0 && mq_notify(q, 0) == 0); }
  CHECK("mq_send: priority is checked before the descriptor (EINVAL)", mq_send(99, "x", 1, 32768) < 0 && errno == EINVAL);
  { /* a timed call inside a handler must not take over the deadline of the call it interrupted */
    pid_t sc = child("sleepshare", Q, 0, 0);
    wait_sleeping(sc);
    sleep_ms(30);
    kill(sc, SIGUSR1);
    CHECK("a handler's nanosleep during mq_timedreceive sleeps its own 10 ms", reap(sc) == 0); }
  /* errors on descriptors */
  mqd_t ro = mq_open(Q, O_RDONLY);
  CHECK("mq_send on a read-only descriptor is EBADF", ro >= 0 && mq_send(ro, "x", 1, 0) < 0 && errno == EBADF);
  CHECK("mq_send on a descriptor that is not a queue is EBADF", mq_send(1, "x", 1, 0) < 0 && errno == EBADF);
  CHECK("mq_getattr on a bad descriptor is EBADF", mq_getattr(99, &at) < 0 && errno == EBADF);
  /* unlink: the name goes, the queue stays while open */
  mq_send(q, "kept", 4, 0);
  CHECK("mq_unlink: removes the name", mq_unlink(Q) == 0);
  CHECK("mq_unlink: the name is gone (ENOENT)", mq_open(Q, O_RDONLY) < 0 && errno == ENOENT && mq_unlink(Q) < 0 && errno == ENOENT);
  CHECK("mq_unlink: an open descriptor still works", mq_receive(ro, buf, sizeof buf, 0) == 4 && !memcmp(buf, "kept", 4));
  mqd_t q2 = mq_open(Q, O_RDWR | O_CREAT | O_EXCL, 0600, 0);
  CHECK("mq_unlink: the name can be made again, empty", q2 >= 0 && mq_getattr(q2, &at) == 0 && at.mq_curmsgs == 0);
  mq_close(q); mq_close(ro); mq_close(q2); mq_unlink(Q);
  /* RLIMIT_MSGQUEUE: 819200 bytes per user, charged at creation */
  mqd_t many[12]; int made = 0; char nm[32];
  for (int i = 0; i < 12; i++) { snprintf(nm, sizeof nm, "/ipctest-r%d", i); many[i] = mq_open(nm, O_RDWR | O_CREAT, 0600, 0); if (many[i] >= 0) made++; else break; }
  CHECK("RLIMIT_MSGQUEUE: nine default queues fit, the tenth is EMFILE", made == 9 && errno == EMFILE);
  for (int i = 0; i < made; i++) { snprintf(nm, sizeof nm, "/ipctest-r%d", i); mq_close(many[i]); mq_unlink(nm); }
  CHECK("RLIMIT_MSGQUEUE: given back when they go", (q = mq_open(Q, O_RDWR | O_CREAT, 0600, 0)) >= 0);
  mq_close(q); mq_unlink(Q);
}

/* ---------------- System V message queues ---------------- */
struct mbuf { long type; char text[64]; };
static void test_msg(void) {
  printf("System V message queues\n");
  int root = geteuid() == 0;
  int a = msgget(IPC_PRIVATE, 0600), b = msgget(IPC_PRIVATE, 0600);
  CHECK("msgget: IPC_PRIVATE gives a new queue each time", a >= 0 && b >= 0 && a != b);
  key_t key = 0x1c0de;
  int k = msgget(key, IPC_CREAT | IPC_EXCL | 0600);
  CHECK("msgget: a key with IPC_CREAT | IPC_EXCL", k >= 0);
  CHECK("msgget: the same key finds it", msgget(key, 0) == k);
  CHECK("msgget: IPC_EXCL again is EEXIST", msgget(key, IPC_CREAT | IPC_EXCL | 0600) < 0 && errno == EEXIST);
  CHECK("msgget: an unknown key without IPC_CREAT is ENOENT", msgget(0x7e57, 0) < 0 && errno == ENOENT);
  struct mbuf m;
  long types[] = {3, 1, 2, 1};
  int ok = 1;
  for (int i = 0; i < 4; i++) { m.type = types[i]; m.text[0] = 'a' + i; ok &= msgsnd(a, &m, 1, 0) == 0; }
  CHECK("msgsnd: four typed messages", ok);
  struct msqid_ds ds;
  CHECK("IPC_STAT: 4 messages, 4 bytes, qbytes 16384, lspid", msgctl(a, IPC_STAT, &ds) == 0 && ds.msg_qnum == 4 && ds.msg_cbytes == 4 && ds.msg_qbytes == 16384 && ds.msg_lspid == getpid() && (ds.msg_perm.mode & 0777) == 0600);
  CHECK("msgrcv type 0: the oldest (type 3)", msgrcv(a, &m, 64, 0, 0) == 1 && m.type == 3 && m.text[0] == 'a');
  CHECK("msgrcv type 1: the first of type 1", msgrcv(a, &m, 64, 1, 0) == 1 && m.type == 1 && m.text[0] == 'b');
  CHECK("msgrcv MSG_EXCEPT 2: the first not of type 2", msgrcv(a, &m, 64, 2, MSG_EXCEPT) == 1 && m.type == 1 && m.text[0] == 'd');
  m.type = 5; msgsnd(a, &m, 1, 0);
  CHECK("msgrcv type -4: the lowest type up to 4 (2)", msgrcv(a, &m, 64, -4, 0) == 1 && m.type == 2);
  CHECK("msgrcv: nothing of that type and IPC_NOWAIT is ENOMSG", msgrcv(a, &m, 64, 9, IPC_NOWAIT) < 0 && errno == ENOMSG);
  m.type = 6; memcpy(m.text, "0123456789", 10); msgsnd(a, &m, 10, 0);
  CHECK("msgrcv: a buffer too small is E2BIG", msgrcv(a, &m, 4, 6, 0) < 0 && errno == E2BIG);
  CHECK("msgrcv: MSG_NOERROR truncates", msgrcv(a, &m, 4, 6, MSG_NOERROR) == 4 && !memcmp(m.text, "0123", 4));
  CHECK("msgrcv: ...and takes the message", msgrcv(a, &m, 64, 6, IPC_NOWAIT) < 0 && errno == ENOMSG);
  msgrcv(a, &m, 64, 5, 0);
  m.type = 0;
  CHECK("msgsnd: type 0 is EINVAL", msgsnd(a, &m, 1, 0) < 0 && errno == EINVAL);
  m.type = 1;
  static char big[8200];
  CHECK("msgsnd: more than MSGMAX (8192) is EINVAL", msgsnd(a, big, 8193, 0) < 0 && errno == EINVAL);
  ds.msg_qbytes = 100;
  CHECK("IPC_SET: qbytes 100", msgctl(a, IPC_SET, &ds) == 0 && msgctl(a, IPC_STAT, &ds) == 0 && ds.msg_qbytes == 100);
  CHECK("msgsnd: 64 bytes fit in 100", msgsnd(a, &m, 64, 0) == 0);
  CHECK("msgsnd: 64 more do not, IPC_NOWAIT is EAGAIN", msgsnd(a, &m, 64, IPC_NOWAIT) < 0 && errno == EAGAIN);
  if (!root) { ds.msg_qbytes = 20000; CHECK("IPC_SET: qbytes above MSGMNB unprivileged is EPERM", msgctl(a, IPC_SET, &ds) < 0 && errno == EPERM); }
  msgrcv(a, &m, 64, 0, 0);
  /* blocking: a reader waiting for type 7 ignores type 5 */
  char ids[16]; snprintf(ids, sizeof ids, "%d", b);
  pid_t c = child("msgrcv", ids, "7", 0);
  CHECK("blocked msgrcv: it sleeps", c > 0 && wait_sleeping(c));
  m.type = 5; msgsnd(b, &m, 1, 0);
  sleep_ms(20);
  CHECK("blocked msgrcv: a type 5 message leaves it waiting", wait_sleeping(c) && msgctl(b, IPC_STAT, &ds) == 0 && ds.msg_qnum == 1);
  m.type = 7; msgsnd(b, &m, 1, 0);
  CHECK("blocked msgrcv: type 7 wakes it", reap(c) == 0);
  c = child("msgrcv", ids, "8", 0);
  wait_sleeping(c);
  CHECK("IPC_RMID: removes the queue", msgctl(b, IPC_RMID, 0) == 0);
  CHECK("IPC_RMID: the waiting reader gets EIDRM", reap(c) == 2);
  CHECK("IPC_RMID: the old id is EINVAL now", msgsnd(b, &m, 1, 0) < 0 && errno == EINVAL);
  snprintf(ids, sizeof ids, "%d", a);
  c = child("msgrcv", ids, "8", "sig");
  wait_sleeping(c);
  kill(c, SIGUSR1);
  CHECK("msgrcv: a handler with SA_RESTART still ends it with EINTR", reap(c) == 3);
  CHECK("IPC_STAT with a NULL buffer is EFAULT", msgctl(a, IPC_STAT, 0) < 0 && errno == EFAULT);
  struct msginfo mi;
  int top = msgctl(0, MSG_INFO, (struct msqid_ds *)&mi);
  CHECK("MSG_INFO: queues in use and the highest index", top >= 0 && mi.msgpool >= 2 && mi.msgmax == 8192 && mi.msgmnb == 16384);
  int found = 0;
  for (int i = 0; i <= top; i++) { int id = msgctl(i, MSG_STAT, &ds); if (id == a) found = 1; }
  CHECK("MSG_STAT: walking the indexes finds the queue", found);
  /* permissions: owner read only */
  int ro = msgget(IPC_PRIVATE, 0400);
  m.type = 1;
  if (root) CHECK("permissions: root may write a 0400 queue", msgsnd(ro, &m, 1, 0) == 0);
  else CHECK("permissions: writing a 0400 queue is EACCES", msgsnd(ro, &m, 1, 0) < 0 && errno == EACCES);
  msgctl(ro, IPC_RMID, 0);
  msgctl(a, IPC_RMID, 0); msgctl(k, IPC_RMID, 0);
}

/* ---------------- System V semaphores ---------------- */
static void test_sem(void) {
  printf("System V semaphores\n");
  CHECK("semget: nsems 0 when creating is EINVAL", semget(IPC_PRIVATE, 0, 0600) < 0 && errno == EINVAL);
  CHECK("semget: nsems over SEMMSL (32000) is EINVAL", semget(IPC_PRIVATE, 32001, 0600) < 0 && errno == EINVAL);
  int s = semget(IPC_PRIVATE, 3, 0600);
  CHECK("semget: a set of 3", s >= 0);
  key_t key = 0x5e3a;
  int ks = semget(key, 2, IPC_CREAT | 0600);
  CHECK("semget: an existing key asked for more semaphores is EINVAL", ks >= 0 && semget(key, 3, 0) < 0 && errno == EINVAL);
  CHECK("semget: fewer is fine", semget(key, 1, 0) == ks);
  union semun u;
  CHECK("new semaphores start at 0", semctl(s, 0, GETVAL) == 0 && semctl(s, 2, GETVAL) == 0);
  u.val = 5;
  CHECK("SETVAL then GETVAL", semctl(s, 1, SETVAL, u) == 0 && semctl(s, 1, GETVAL) == 5 && semctl(s, 1, GETPID) == getpid());
  u.val = 6;
  CHECK("SETVAL through the function itself, with a union semun", (semctl)(s, 1, SETVAL, u) == 0 && (semctl)(s, 1, GETVAL) == 6);
  CHECK("SETVAL with a plain int, as much code does", semctl(s, 1, SETVAL, 5) == 0 && semctl(s, 1, GETVAL) == 5);
  u.val = 40000;
  CHECK("SETVAL above SEMVMX is ERANGE", semctl(s, 1, SETVAL, u) < 0 && errno == ERANGE);
  unsigned short all[3] = {1, 2, 3}, back[3] = {0};
  u.array = all;
  CHECK("SETALL", semctl(s, 0, SETALL, u) == 0);
  u.array = back;
  CHECK("GETALL", semctl(s, 0, GETALL, u) == 0 && back[0] == 1 && back[1] == 2 && back[2] == 3);
  CHECK("GETVAL on semaphore 3 of 3 is EINVAL", semctl(s, 3, GETVAL) < 0 && errno == EINVAL);
  struct sembuf two[2] = {{0, -1, IPC_NOWAIT}, {1, -5, IPC_NOWAIT}};
  CHECK("semop: all or nothing (EAGAIN)", semop(s, two, 2) < 0 && errno == EAGAIN);
  CHECK("semop: ...nothing changed", semctl(s, 0, GETVAL) == 1 && semctl(s, 1, GETVAL) == 2);
  struct sembuf seq[2] = {{2, 1, 0}, {2, -4, 0}};
  CHECK("semop: operations see the earlier ones of the same call", semop(s, seq, 2) == 0 && semctl(s, 2, GETVAL) == 0);
  struct sembuf over = {0, 32767, 0};
  CHECK("semop: above SEMVMX is ERANGE", semop(s, &over, 1) < 0 && errno == ERANGE);
  struct sembuf far = {3, 1, 0};
  CHECK("semop: semaphore 3 of 3 is EFBIG", semop(s, &far, 1) < 0 && errno == EFBIG);
  static struct sembuf many[501];
  CHECK("semop: 501 operations is E2BIG", semop(s, many, 501) < 0 && errno == E2BIG);
  CHECK("semop: 0 operations is EINVAL", semop(s, many, 0) < 0 && errno == EINVAL);
  struct sembuf z = {0, 0, IPC_NOWAIT};
  CHECK("semop: wait for zero with IPC_NOWAIT is EAGAIN", semop(s, &z, 1) < 0 && errno == EAGAIN);
  { /* with a handler installed the libc calls sigtake between a wait and its retry: the
     * timeout must still end the wait (an earlier build waited for ever here) */
    handler(SIGUSR1, 0, SA_RESTART);
    struct timespec t20 = {0, 20000000L};
    struct sembuf d2 = {2, -1, 0};
    double s0 = now_ms();
    CHECK("semtimedop with a signal handler installed: times out (EAGAIN)", semtimedop(s, &d2, 1, &t20) < 0 && errno == EAGAIN && now_ms() - s0 >= 15 && now_ms() - s0 < 1000);
  }
  { /* a semtimedop cut short by a signal, then a new one on the same set: the new one has
     * its own timeout, not what was left of the old one */
    handler(SIGUSR1, 0, SA_RESTART);
    struct timespec t200 = {0, 200000000L}, t40 = {0, 40000000L};
    struct sembuf d2 = {2, -1, 0};
    pid_t kc = child("killparent", "30", 0, 0);
    double s0 = now_ms();
    int r1 = semtimedop(s, &d2, 1, &t200), e1 = errno;
    reap(kc);
    double s1 = now_ms();
    int r2 = semtimedop(s, &d2, 1, &t40), e2 = errno;
    double s2 = now_ms();
    CHECK("semtimedop cut short by a signal: EINTR", r1 < 0 && e1 == EINTR && s1 - s0 < 190);
    CHECK("...the next semtimedop waits its own 40 ms (EAGAIN)", r2 < 0 && e2 == EAGAIN && s2 - s1 >= 30 && s2 - s1 < 190);
  }
  struct timespec t = {0, 40000000L};
  struct sembuf dn = {2, -1, 0};
  double t0 = now_ms();
  CHECK("semtimedop: times out with EAGAIN after about 40 ms", semtimedop(s, &dn, 1, &t) < 0 && errno == EAGAIN && now_ms() - t0 >= 30);
  struct timespec badt = {0, -1};
  CHECK("semtimedop: a bad timespec is EINVAL", semtimedop(s, &dn, 1, &badt) < 0 && errno == EINVAL);
  /* waiting processes: GETNCNT, GETZCNT, wake-ups */
  char ids[16]; snprintf(ids, sizeof ids, "%d", s);
  pid_t c = child("semop", ids, "0", "0");
  CHECK("wait for zero: the child sleeps", c > 0 && wait_sleeping(c));
  CHECK("GETZCNT is 1 while it waits", semctl(s, 0, GETZCNT) == 1);
  u.val = 0;
  semctl(s, 0, SETVAL, u);
  CHECK("wait for zero: SETVAL 0 wakes it", reap(c) == 0 && semctl(s, 0, GETZCNT) == 0);
  c = child("semop", ids, "2", "-2");
  wait_sleeping(c);
  CHECK("GETNCNT is 1 while it waits for 2", semctl(s, 2, GETNCNT) == 1);
  struct sembuf up1 = {2, 1, 0};
  semop(s, &up1, 1);
  sleep_ms(20);
  CHECK("a post of 1 is not enough for a wait of 2", wait_sleeping(c) && semctl(s, 2, GETVAL) == 1);
  semop(s, &up1, 1);
  CHECK("a second post wakes it, and it took both", reap(c) == 0 && semctl(s, 2, GETVAL) == 0);
  /* selective wake-up: a waiter whose array adds to its semaphore before taking from it */
  { int w = semget(IPC_PRIVATE, 1, 0600); char wid[16]; snprintf(wid, sizeof wid, "%d", w);
    pid_t cw = child4("semop2", wid, "1", "-3", 0); /* {0: +1, 0: -3}: proceeds at value 2 */
    CHECK("a waiter with {+1, -3} on one semaphore sleeps at 0", cw > 0 && wait_sleeping(cw));
    u.val = 1; semctl(w, 0, SETVAL, u);
    sleep_ms(20);
    CHECK("...and still sleeps at 1", wait_sleeping(cw) && semctl(w, 0, GETVAL) == 1);
    u.val = 2; semctl(w, 0, SETVAL, u);
    CHECK("...and is woken at 2, leaving 0", reap(cw) == 0 && semctl(w, 0, GETVAL) == 0);
    semctl(w, 0, IPC_RMID); }
  /* SEM_UNDO */
  u.val = 3; semctl(s, 1, SETVAL, u);
  c = child4("semop", ids, "1", "-2", "undo");
  CHECK("SEM_UNDO: the child took 2", reap(c) == 0);
  CHECK("SEM_UNDO: ...and its exit gave them back", semctl(s, 1, GETVAL) == 3);
  c = child4("semop", ids, "1", "4", "undo");
  reap(c);
  CHECK("SEM_UNDO: a post of 4 is taken back at exit", semctl(s, 1, GETVAL) == 3);
  u.val = 0; semctl(s, 2, SETVAL, u);
  c = child4("semop", ids, "2", "-1", "sig");
  wait_sleeping(c);
  kill(c, SIGUSR1);
  CHECK("semop: a handler with SA_RESTART still ends it with EINTR", reap(c) == 3);
  c = child4("semop", ids, "2", "-1", "sig"); /* with a handler: the libc calls sigtake before each retry */
  wait_sleeping(c);
  CHECK("IPC_RMID on a set", semctl(s, 0, IPC_RMID) == 0);
  CHECK("IPC_RMID: the waiting process gets EIDRM", reap(c) == 2);
  CHECK("IPC_RMID: the old id is EINVAL now", semctl(s, 0, GETVAL) < 0 && errno == EINVAL);
  /* a ping-pong of 2000 rounds: every wake-up must arrive */
  int pp = semget(IPC_PRIVATE, 2, 0600);
  snprintf(ids, sizeof ids, "%d", pp);
  c = child("pingpong", ids, "2000", 0);
  struct sembuf v0 = {0, 1, 0}, p1 = {1, -1, 0};
  int ok = 1;
  for (int i = 0; i < 2000 && ok; i++) ok = semop(pp, &v0, 1) == 0 && semop(pp, &p1, 1) == 0;
  CHECK("ping-pong: 2000 rounds between two processes", ok && reap(c) == 0);
  struct semid_ds sd;
  u.buf = &sd;
  CHECK("IPC_STAT: nsems and mode", semctl(pp, 0, IPC_STAT, u) == 0 && sd.sem_nsems == 2 && (sd.sem_perm.mode & 0777) == 0600 && sd.sem_otime > 0);
  sd.sem_perm.mode = 0640;
  CHECK("IPC_SET: mode 0640", semctl(pp, 0, IPC_SET, u) == 0 && semctl(pp, 0, IPC_STAT, u) == 0 && (sd.sem_perm.mode & 0777) == 0640);
  struct seminfo si;
  u.__buf = &si;
  CHECK("SEM_INFO: sets in use", semctl(0, 0, SEM_INFO, u) >= 0 && si.semusz >= 2 && si.semvmx == 32767);
  u.buf = 0;
  CHECK("semctl IPC_STAT with a NULL buffer is EFAULT", semctl(pp, 0, IPC_STAT, u) < 0 && errno == EFAULT);
  semctl(pp, 0, IPC_RMID); semctl(ks, 0, IPC_RMID);
#ifdef __wasm__
  /* the kernel's memory never shrinks: all IPC objects share a budget (16 MiB), so a user
   * cannot fill it with sets of 32000 semaphores; Linux itself would allow far more */
  static int big[200]; int nb = 0;
  while (nb < 200 && (big[nb] = semget(IPC_PRIVATE, 32000, 0600)) >= 0) nb++;
  CHECK("budget: sets of 32000 semaphores stop with ENOSPC before 200", nb < 200 && nb > 50 && errno == ENOSPC);
  for (int i = 0; i < nb; i++) semctl(big[i], 0, IPC_RMID);
  CHECK("budget: given back, a set can be made again", (s = semget(IPC_PRIVATE, 32000, 0600)) >= 0 && semctl(s, 0, IPC_RMID) == 0);
#endif
}

/* ---------------- fuzz: garbage arguments, then nothing may be left ----------------
 * Inside UC.OS the workers make raw system calls, so bad pointers reach the kernel and
 * not the libc's conversions (which would fault in the worker, as glibc would). A worker
 * may block for good (a semaphore nobody posts): the supervisor kills it after a while.
 * A worker killed by signal 11 means a trap, which is a failure. */
static unsigned long long rs;
static unsigned rnd(void) { rs = rs * 6364136223846793005ull + 1442695040888963407ull; return (unsigned)(rs >> 33); }
static long pick(long *ids, int n) {
  switch (rnd() % 8) {
  case 0: return -1;
  case 1: return 0;
  case 2: return (long)rnd();
  default: return n ? ids[rnd() % n] : 0;
  }
}
#ifdef __wasm__
#define RAW(nr, a, b, c, d, e) __syscall6(nr, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#else
#include <sys/syscall.h>
#define RAW(nr, a, b, c, d, e) syscall(nr, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))
#define SYS_msgget __NR_msgget
#define SYS_msgsnd __NR_msgsnd
#define SYS_msgrcv __NR_msgrcv
#define SYS_msgctl __NR_msgctl
#define SYS_semget __NR_semget
#define SYS_semop __NR_semop
#define SYS_semtimedop __NR_semtimedop
#define SYS_semctl __NR_semctl
#define SYS_mq_open __NR_mq_open
#define SYS_mq_unlink __NR_mq_unlink
#define SYS_mq_timedsend __NR_mq_timedsend
#define SYS_mq_timedreceive __NR_mq_timedreceive
#define SYS_mq_notify __NR_mq_notify
#endif
static unsigned fuzz_mask = 0x3fff; /* which kinds of call (bit n = case n), for narrowing a failure down */
static int fuzz_worker(unsigned long long seed, long iters) {
  rs = seed;
  signal(SIGUSR1, SIG_IGN); signal(SIGUSR2, SIG_IGN); /* the only signals mq_notify asks for here */
  static char buf[9000];
  long ids[16]; int n = 0;
  int qs[4]; int nq = 0;
  for (long it = 0; it < iters; it++) {
    unsigned what = rnd() % 14, fl = rnd() % 4 ? IPC_NOWAIT : 0;
    if (!(fuzz_mask >> what & 1)) continue;
    char *p = rnd() % 16 ? buf : (char *)(long)rnd(); /* a bad pointer now and then */
    long len = rnd() % 4 ? (long)(rnd() % 128) : (long)rnd();
    long r = 0;
    struct timespec t = {0, (long)(rnd() % 3000000)};
    char nm[16];
    snprintf(nm, sizeof nm, "fz%u", rnd() % 6);
    switch (what) {
    case 0: if (n >= 16) break; /* bounded: the id tables grow and never shrink, which is not a leak */
      r = RAW(SYS_msgget, rnd() % 3 ? IPC_PRIVATE : (key_t)(rnd() % 8 + 1), IPC_CREAT | 0600, 0, 0, 0); if (r >= 0) ids[n++] = r; break;
    case 1: *(long *)buf = rnd() % 5; r = RAW(SYS_msgsnd, pick(ids, n), p, len, fl | IPC_NOWAIT, 0); break;
    case 2: r = RAW(SYS_msgrcv, pick(ids, n), p, len, (long)(rnd() % 7) - 3, fl | IPC_NOWAIT | (rnd() % 2 ? MSG_NOERROR : 0) | (rnd() % 3 ? 0 : MSG_EXCEPT)); break;
    case 3: r = RAW(SYS_msgctl, pick(ids, n), rnd() % 16 | (rnd() % 2 ? 0x100 : 0), p, 0, 0); break;
    case 4: if (n >= 16) break;
      r = RAW(SYS_semget, rnd() % 3 ? IPC_PRIVATE : (key_t)(rnd() % 8 + 100), rnd() % 6, IPC_CREAT | 0600, 0, 0); if (r >= 0) ids[n++] = r; break;
    case 5: { struct sembuf *o = (struct sembuf *)buf; int k = rnd() % 6;
      for (int i = 0; i < k; i++) { o[i].sem_num = rnd() % 6; o[i].sem_op = (short)(rnd() % 7) - 3; o[i].sem_flg = (rnd() % 2 ? IPC_NOWAIT : 0) | (rnd() % 2 ? SEM_UNDO : 0); }
      if (rnd() % 2) { for (int i = 0; i < k; i++) o[i].sem_flg |= IPC_NOWAIT; r = RAW(SYS_semop, pick(ids, n), o, k, 0, 0); }
      else r = RAW(SYS_semtimedop, pick(ids, n), rnd() % 16 ? (char *)o : p, k, rnd() % 8 ? (char *)&t : p, 0); /* a bad pointer: EFAULT, no wait */
      break; }
    case 6: r = RAW(SYS_semctl, pick(ids, n), rnd() % 6, rnd() % 22, rnd() % 3 ? (long)p : (long)(rnd() % 40000), 0); break;
    case 7: { struct mq_attr a = {0, 1 + rnd() % 10, 1 + rnd() % 200, 0, {0}};
      r = RAW(SYS_mq_open, nm, /* a random name would persist and is not listed anywhere */ (rnd() % 3) | O_CREAT | O_NONBLOCK | (rnd() % 4 ? 0 : O_EXCL), 0600, rnd() % 2 ? (char *)&a : rnd() % 2 ? 0 : p, 0);
      if (r >= 0) { if (nq < 4) qs[nq++] = (int)r; else close((int)r); } break; }
    case 8: r = nq ? RAW(SYS_mq_timedsend, qs[rnd() % nq], p, len, rnd() % 40000, rnd() % 2 ? (char *)&t : 0) : 0; break;
    case 9: { unsigned pr; r = nq ? RAW(SYS_mq_timedreceive, qs[rnd() % nq], p, len, rnd() % 2 ? (char *)&pr : 0, rnd() % 2 ? (char *)&t : 0) : 0; break; }
    case 10: { struct sigevent ev; memset(&ev, 0, sizeof ev); ev.sigev_notify = rnd() % 4; ev.sigev_signo = rnd() % 2 ? SIGUSR1 : SIGUSR2;
      r = nq ? RAW(SYS_mq_notify, qs[rnd() % nq], rnd() % 3 ? (char *)&ev : 0, 0, 0, 0) : 0; break; }
    case 11: r = RAW(SYS_mq_unlink, nm, 0, 0, 0, 0); break;
    case 12: if (nq) { int i = rnd() % nq; close(qs[i]); qs[i] = qs[--nq]; } break;
    case 13: { long nr = 180 + rnd() % 14; /* not mq_notify (random signals), not shm (ENOSYS) */
      if (nr == 184) nr = 185;
      if (nr == 180) nr = 181; /* nor mq_open: a queue under a random name stays, as on Linux */
      r = RAW(nr, (long)rnd(), (long)rnd(), (long)rnd(), (long)rnd(), (long)rnd()); break; }
    }
    (void)r;
  }
  return 0;
}
static int fuzz(unsigned long long seed, long iters) {
  /* warm up: the id tables grow (they never shrink), so the heap check sees only leaks */
  static long warm[2][1024];
  for (int i = 0; i < 1024; i++) { warm[0][i] = msgget(IPC_PRIVATE, 0600); warm[1][i] = semget(IPC_PRIVATE, 1, 0600); }
  for (int i = 0; i < 1024; i++) { msgctl(warm[0][i], IPC_RMID, 0); semctl(warm[1][i], 0, IPC_RMID); }
  long before = heap_used();
  pid_t w[3];
  char sd[3][32], it[32];
  snprintf(it, sizeof it, "%ld", iters);
  char mk[16];
  snprintf(mk, sizeof mk, "%x", fuzz_mask);
  for (int i = 0; i < 3; i++) { snprintf(sd[i], sizeof sd[i], "%llu", seed * 3 + i); w[i] = child("fuzz", sd[i], it, mk); }
  int crashed = 0, stuck = 0, left = 3;
  double deadline = now_ms() + 30000 + iters / 10;
  while (left) {
    int st;
    pid_t r = waitpid(-1, &st, WNOHANG);
    if (r > 0) { left--; if (WIFSIGNALED(st) && WTERMSIG(st) != SIGKILL) crashed++; else if (WIFSIGNALED(st)) stuck++; else if (WEXITSTATUS(st)) crashed++; continue; }
    if (now_ms() > deadline) { for (int i = 0; i < 3; i++) kill(w[i], SIGKILL); deadline = now_ms() + 1e9; }
    sleep_ms(20);
  }
  /* remove everything the workers made */
  struct msginfo mi;
  int top = msgctl(0, MSG_INFO, (struct msqid_ds *)&mi);
  for (int i = 0; i <= top; i++) { struct msqid_ds d; int id = msgctl(i, MSG_STAT_ANY, &d); if (id >= 0) msgctl(id, IPC_RMID, 0); }
  struct seminfo si; union semun u; u.__buf = &si;
  top = semctl(0, 0, SEM_INFO, u);
  for (int i = 0; i <= top; i++) { struct semid_ds d; u.buf = &d; int id = semctl(i, 0, SEM_STAT_ANY, u); if (id >= 0) semctl(id, 0, IPC_RMID); }
  for (int i = 0; i < 6; i++) { char nm[16]; snprintf(nm, sizeof nm, "/fz%d", i); mq_unlink(nm); }
  long after = heap_used();
  int pass = !crashed && after == before;
  printf("ipctest fuzz: seed %llu, %ld calls x 3, crashed %d, stuck and killed %d, kernel heap %ld -> %ld\n", seed, iters, crashed, stuck, before, after);
  printf("ipctest fuzz: %s\n", pass ? "PASS" : "FAIL");
  return !pass;
}

int main(int argc, char **argv) {
  if (argc > 4) fuzz_mask = (unsigned)strtoul(argv[4], 0, 16);
  if (argc > 1 && !strncmp(argv[1], "child-fuzz", 10)) return fuzz_worker(strtoull(argv[2], 0, 10), atol(argv[3]));
  if (argc > 1 && !strncmp(argv[1], "child-", 6)) return run_child(argc, argv);
#ifndef __wasm__
  self = "/proc/self/exe";
  { static char me[512]; ssize_t n = readlink("/proc/self/exe", me, sizeof me - 1); if (n > 0) { me[n] = 0; self = me; } }
#endif
  if (argc > 3 && !strcmp(argv[1], "fuzz")) return fuzz(strtoull(argv[2], 0, 10), atol(argv[3]));
  setvbuf(stdout, 0, _IONBF, 0);
  /* warm up the id tables, so the heap check below sees only what the tests leave */
  { static int a[256], b[256]; /* as many as the tests hold at once, at most */
    for (int i = 0; i < 256; i++) { a[i] = msgget(IPC_PRIVATE, 0600); b[i] = semget(IPC_PRIVATE, 1, 0600); }
    for (int i = 0; i < 256; i++) { msgctl(a[i], IPC_RMID, 0); semctl(b[i], 0, IPC_RMID); } }
  long before = heap_used();
  test_mq();
  test_msg();
  test_sem();
  printf("System V shared memory\n");
  CHECK("shmget: ENOSYS until processes can share memory (docs/syscalls/ipc.md)",
#ifdef __wasm__
        shmget(IPC_PRIVATE, 65536, 0600) < 0 && errno == ENOSYS
#else
        1
#endif
  );
  long after = heap_used();
#ifdef __wasm__
  if (after != before) printf("  info  kernel heap %ld before, %ld after\n", before, after);
  CHECK("kernel heap: back to its size from before the tests", after == before);
#else
  (void)after; (void)before;
#endif
  printf("ipctest: %d checks, %d failed\n", checks, fails);
  return fails != 0;
}
