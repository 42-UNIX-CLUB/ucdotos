// SPDX-License-Identifier: GPL-2.0-or-later
/* ipcbench: what each way of talking between two processes costs.
 *
 *   ipcbench [--json] [--rounds=N] [--batch=N]   (in a browser: --batch=2000, the clock ticks every 0.1 ms)
 *
 * Round trip: the parent sends a 64-byte message, the child sends it back, repeated in
 * batches; the best batch and the first (cold) batch are reported per round trip, as
 * docs/PERFORMANCE.md asks. Stream: the child sends N messages one way and the parent
 * times how long they take to arrive. Mechanisms: a pair of pipes, a unix stream socket,
 * two POSIX queues, one System V queue (the message type tells the direction) and a pair
 * of System V semaphores (no data: the pure cost of waking the other side).
 * It also builds on Linux: cc -O2 -o ipcbench bin/ipcbench.c */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <spawn.h>
#include <mqueue.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/sysinfo.h>

#define MSG 64
static int BATCH = 200, rounds = 2000, json;
static int micro_only;
static long mq_depth = 10; /* Linux's default and the unprivileged ceiling; root may ask for more */
static const char *self = "/bin/ipcbench";
static const char *SOCK = "/tmp/ipcbench.sock";
static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }
static pid_t partner(const char *mode, const char *a, const char *b, const char *n) {
  char *av[] = {"ipcbench", (char *)mode, (char *)a, (char *)b, (char *)n, 0};
  extern char **environ;
  pid_t pid;
  return posix_spawn(&pid, self, 0, 0, av, environ) ? -1 : pid;
}
static int full_read(int fd, char *p, int n) { int got = 0; while (got < n) { int r = read(fd, p + got, n - got); if (r <= 0) return -1; got += r; } return got; }
static int full_write(int fd, const char *p, int n) { int put = 0; while (put < n) { int r = write(fd, p + put, n - put); if (r <= 0) return -1; put += r; } return put; }

/* ---- one round trip of each kind: the parent's side ---- */
enum { PIPE, SOCKU, MQ, SYSV, SEM, NKINDS };
static const char *kname[] = {"pipe", "unix socket", "POSIX queue", "System V queue", "System V semaphore"};
static int fd_a, fd_b, sem_id, msq_id;
static mqd_t mq_a, mq_b;
struct sysv { long type; char text[4096]; };
static __attribute__((noinline)) int trip(int kind, char *buf) {
  static struct sysv m;
  switch (kind) {
  case PIPE: case SOCKU: return full_write(fd_a, buf, MSG) == MSG && full_read(fd_b, buf, MSG) == MSG;
  case MQ: return mq_send(mq_a, buf, MSG, 0) == 0 && mq_receive(mq_b, buf, 8192, 0) == MSG;
  case SYSV: m.type = 1; memcpy(m.text, buf, MSG); return msgsnd(msq_id, &m, MSG, 0) == 0 && msgrcv(msq_id, &m, MSG, 2, 0) == MSG;
  case SEM: { struct sembuf v = {0, 1, 0}, p = {1, -1, 0}; return semop(sem_id, &v, 1) == 0 && semop(sem_id, &p, 1) == 0; }
  }
  return 0;
}
static __attribute__((noinline)) int batch(int kind, char *buf, int n) { int ok = 1; for (int i = 0; i < n && ok; i++) ok = trip(kind, buf); return ok; }

/* ---- the child: echo or stream ---- */
static int run_partner(int argc, char **argv) {
  const char *m = argv[1];
  int n = atoi(argv[4]);
  static char buf[8192];
  static struct sysv s;
  if (!strcmp(m, "echo-pipe")) { int r = atoi(argv[2]), w = atoi(argv[3]); for (int i = 0; i < n; i++) if (full_read(r, buf, MSG) < 0 || full_write(w, buf, MSG) < 0) return 1; return 0; }
  if (!strcmp(m, "echo-sock") || !strcmp(m, "stream-sock")) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX; strcpy(a.sun_path, SOCK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) return 2;
    int sz = atoi(argv[3]);
    if (m[0] == 's') { for (int i = 0; i < n; i++) if (full_write(fd, buf, sz) < 0) return 1; return 0; }
    for (int i = 0; i < n; i++) if (full_read(fd, buf, MSG) < 0 || full_write(fd, buf, MSG) < 0) return 1;
    return 0;
  }
  if (!strcmp(m, "echo-mq")) { mqd_t a = mq_open(argv[2], O_RDONLY), b = mq_open(argv[3], O_WRONLY);
    for (int i = 0; i < n; i++) if (mq_receive(a, buf, sizeof buf, 0) < 0 || mq_send(b, buf, MSG, 0)) return 1; return 0; }
  if (!strcmp(m, "echo-sysv")) { int id = atoi(argv[2]);
    for (int i = 0; i < n; i++) { if (msgrcv(id, &s, MSG, 1, 0) < 0) return 1; s.type = 2; if (msgsnd(id, &s, MSG, 0)) return 1; } return 0; }
  if (!strcmp(m, "echo-sem")) { int id = atoi(argv[2]); struct sembuf p = {0, -1, 0}, v = {1, 1, 0};
    for (int i = 0; i < n; i++) if (semop(id, &p, 1) || semop(id, &v, 1)) return 1; return 0; }
  int sz = atoi(argv[3]);
  if (!strcmp(m, "stream-pipe")) { int w = atoi(argv[2]); for (int i = 0; i < n; i++) if (full_write(w, buf, sz) < 0) return 1; return 0; }
  if (!strcmp(m, "stream-mq")) { mqd_t b = mq_open(argv[2], O_WRONLY); for (int i = 0; i < n; i++) if (mq_send(b, buf, sz, 0)) return 1; return 0; }
  if (!strcmp(m, "stream-sysv")) { int id = atoi(argv[2]); s.type = 1; for (int i = 0; i < n; i++) if (msgsnd(id, &s, sz, 0)) return 1; return 0; }
  return 99;
}

static int nres;
static void result(const char *name, const char *unit, double v) {
  if (json) printf("%s{\"name\": \"%s\", \"unit\": \"%s\", \"value\": %.3f}", nres++ ? ",\n" : "", name, unit, v);
  else printf("  %-44s %10.2f %s\n", name, v, unit);
}

static pid_t setup(int kind, int total) {
  char a[32], b[32], n[32];
  snprintf(n, sizeof n, "%d", total);
  int p1[2], p2[2];
  switch (kind) {
  case PIPE:
    pipe(p1); pipe(p2);
    snprintf(a, sizeof a, "%d", p1[0]); snprintf(b, sizeof b, "%d", p2[1]);
    { pid_t c = partner("echo-pipe", a, b, n); close(p1[0]); close(p2[1]); fd_a = p1[1]; fd_b = p2[0]; return c; }
  case SOCKU: {
    unlink(SOCK);
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un ad; memset(&ad, 0, sizeof ad); ad.sun_family = AF_UNIX; strcpy(ad.sun_path, SOCK);
    bind(l, (struct sockaddr *)&ad, sizeof ad); listen(l, 1);
    pid_t c = partner("echo-sock", "", "64", n);
    fd_a = fd_b = accept(l, 0, 0);
    close(l);
    return c;
  }
  case MQ: {
    struct mq_attr at = {0, 10, 8192, 0, {0}};
    mq_unlink("/ipcb-a"); mq_unlink("/ipcb-b");
    mq_a = mq_open("/ipcb-a", O_WRONLY | O_CREAT, 0600, &at); mq_b = mq_open("/ipcb-b", O_RDONLY | O_CREAT, 0600, &at);
    return partner("echo-mq", "/ipcb-a", "/ipcb-b", n);
  }
  case SYSV: msq_id = msgget(IPC_PRIVATE, 0600); snprintf(a, sizeof a, "%d", msq_id); return partner("echo-sysv", a, "", n);
  case SEM: sem_id = semget(IPC_PRIVATE, 2, 0600); snprintf(a, sizeof a, "%d", sem_id); return partner("echo-sem", a, "", n);
  }
  return -1;
}
static void teardown(int kind, pid_t c) {
  int st;
  waitpid(c, &st, 0);
  switch (kind) {
  case PIPE: close(fd_a); close(fd_b); break;
  case SOCKU: close(fd_a); unlink(SOCK); break;
  case MQ: mq_close(mq_a); mq_close(mq_b); mq_unlink("/ipcb-a"); mq_unlink("/ipcb-b"); break;
  case SYSV: msgctl(msq_id, IPC_RMID, 0); break;
  case SEM: semctl(sem_id, 0, IPC_RMID); break;
  }
}

/* one way: the child sends n messages of sz bytes; microseconds per message */
static double stream(int kind, int sz, int n) {
  char a[32], b[32], ns[32];
  static char buf[8192];
  static struct sysv s;
  snprintf(ns, sizeof ns, "%d", n); snprintf(b, sizeof b, "%d", sz);
  pid_t c = -1;
  int fd = -1, id = -1;
  mqd_t q = -1;
  double t0 = 0, t1 = 0;
  int ok = 1;
  if (kind == PIPE) {
    int p[2]; pipe(p); snprintf(a, sizeof a, "%d", p[1]);
    c = partner("stream-pipe", a, b, ns); close(p[1]); fd = p[0];
    t0 = now_us(); for (int i = 0; i < n && ok; i++) ok = full_read(fd, buf, sz) == sz; t1 = now_us();
    close(fd);
  } else if (kind == SOCKU) {
    unlink(SOCK);
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un ad; memset(&ad, 0, sizeof ad); ad.sun_family = AF_UNIX; strcpy(ad.sun_path, SOCK);
    bind(l, (struct sockaddr *)&ad, sizeof ad); listen(l, 1);
    c = partner("stream-sock", "", b, ns);
    fd = accept(l, 0, 0); close(l);
    t0 = now_us(); for (int i = 0; i < n && ok; i++) ok = full_read(fd, buf, sz) == sz; t1 = now_us();
    close(fd); unlink(SOCK);
  } else if (kind == MQ) {
    struct mq_attr at = {0, mq_depth, mq_depth > 10 ? 4096 : 8192, 0, {0}}; /* 128 x 4096 stays under RLIMIT_MSGQUEUE */
    mq_unlink("/ipcb-s");
    q = mq_open("/ipcb-s", O_RDONLY | O_CREAT, 0600, &at);
    c = partner("stream-mq", "/ipcb-s", b, ns);
    t0 = now_us(); for (int i = 0; i < n && ok; i++) ok = mq_receive(q, buf, sizeof buf, 0) == sz; t1 = now_us();
    mq_close(q); mq_unlink("/ipcb-s");
  } else if (kind == SYSV) {
    id = msgget(IPC_PRIVATE, 0600); snprintf(a, sizeof a, "%d", id);
    c = partner("stream-sysv", a, b, ns);
    t0 = now_us(); for (int i = 0; i < n && ok; i++) ok = msgrcv(id, &s, sz, 0, 0) == sz; t1 = now_us();
    msgctl(id, IPC_RMID, 0);
  }
  int st;
  waitpid(c, &st, 0);
  return ok ? (t1 - t0) / n : -1;
}

/* ---- micro: the costs inside the kernel that grow with queue length or waiters ---- */
static long heap_used(void) { struct sysinfo si; return sysinfo(&si) ? -1 : (long)si.bufferram; }
static __attribute__((noinline)) int typed_round(int id, long want, int n) {
  static struct sysv m;
  for (int i = 0; i < n; i++) { /* take the one matching message, put it back at the end */
    if (msgrcv(id, &m, MSG, want, IPC_NOWAIT) != MSG) return 0;
    m.type = want > 0 ? want : -want;
    if (msgsnd(id, &m, MSG, IPC_NOWAIT)) return 0;
  }
  return 1;
}
static unsigned long long sleeper_calls(pid_t *p, int n) { /* how often the sleepers were woken: each wake is a retry */
  unsigned long long t = 0;
#ifdef __wasm__
  struct procinfo pi;
  for (int i = 0; __syscall2(SYS_procinfo, i, &pi) == 0; i++) for (int j = 0; j < n; j++) if (pi.pid == p[j]) t += pi.syscalls;
#else
  (void)p; (void)n;
#endif
  return t;
}
static __attribute__((noinline)) int sysv_pair(int id, int n) {
  static struct sysv m;
  m.type = 1;
  for (int i = 0; i < n; i++) if (msgsnd(id, &m, MSG, 0) || msgrcv(id, &m, MSG, 0, 0) != MSG) return 0;
  return 1;
}
static __attribute__((noinline)) int mq_pair(mqd_t q, int n) {
  static char b[64];
  for (int i = 0; i < n; i++) if (mq_send(q, b, 64, 0) || mq_receive(q, b, 64, 0) != 64) return 0;
  return 1;
}
static __attribute__((noinline)) int post_wait(int id, int n) {
  struct sembuf v = {0, 1, 0}, p = {0, -1, 0};
  for (int i = 0; i < n; i++) if (semop(id, &v, 1) || semop(id, &p, 1)) return 0;
  return 1;
}
static void micro(void) {
  static struct sysv m;
  static const int depth[] = {1, 64, 1024};
  for (int d = 0; d < 3; d++) {
    int id = msgget(IPC_PRIVATE, 0600);
    struct msqid_ds ds; msgctl(id, IPC_STAT, &ds); ds.msg_qbytes = 1 << 20; msgctl(id, IPC_SET, &ds);
    for (int i = 0; i < depth[d] - 1; i++) { m.type = 5; msgsnd(id, &m, MSG, 0); }
    m.type = 3; msgsnd(id, &m, MSG, 0); /* the one we want, last */
    for (int pass = 0; pass < 2; pass++) {
      long want = pass ? -3 : 3; /* -3: lowest type up to 3, the whole queue is looked at */
      double best = 1e18;
      for (int b = 0; b < 20; b++) { double t0 = now_us(); if (!typed_round(id, want, 200)) break; double us = (now_us() - t0) / 200; if (us < best) best = us; }
      char name[96];
      snprintf(name, sizeof name, "msgrcv type %s3 + msgsnd, %d queued", pass ? "-" : "", depth[d]);
      result(name, "us", best);
    }
    msgctl(id, IPC_RMID, 0);
  }
  /* kernel bytes per queued 64-byte message */
  int id = msgget(IPC_PRIVATE, 0600);
  struct msqid_ds ds; msgctl(id, IPC_STAT, &ds); ds.msg_qbytes = 1 << 20; msgctl(id, IPC_SET, &ds);
  m.type = 1; msgsnd(id, &m, MSG, 0); msgrcv(id, &m, MSG, 0, 0); /* warm */
  long h0 = heap_used();
  for (int i = 0; i < 1000; i++) msgsnd(id, &m, MSG, 0);
  long h1 = heap_used();
  msgctl(id, IPC_RMID, 0);
  result("kernel bytes per queued 64-byte message, System V", "B", (h1 - h0) / 1000.0);
  struct mq_attr at = {0, 1000, 64, 0, {0}};
  mq_unlink("/ipcb-m");
  mqd_t q = mq_open("/ipcb-m", O_RDWR | O_CREAT, 0600, &at);
  static char buf[64];
  for (int i = 0; i < 1000; i++) mq_send(q, buf, 64, 0); /* grow the heap array first */
  for (int i = 0; i < 1000; i++) mq_receive(q, buf, 64, 0);
  h0 = heap_used();
  for (int i = 0; i < 1000; i++) mq_send(q, buf, 64, 0);
  h1 = heap_used();
  mq_close(q); mq_unlink("/ipcb-m");
  result("kernel bytes per queued 64-byte message, POSIX", "B", (h1 - h0) / 1000.0);
  { /* send then receive 64 bytes in one process: the kernel's own cost, no switch */
    int id = msgget(IPC_PRIVATE, 0600);
    struct mq_attr at = {0, 10, 64, 0, {0}};
    mq_unlink("/ipcb-p");
    mqd_t q = mq_open("/ipcb-p", O_RDWR | O_CREAT, 0600, &at);
    double bm = 1e18, bq = 1e18;
    for (int b = 0; b < 20; b++) {
      double t0 = now_us(); if (!sysv_pair(id, 1000)) break; double us = (now_us() - t0) / 1000; if (us < bm) bm = us;
      t0 = now_us(); if (!mq_pair(q, 1000)) break; us = (now_us() - t0) / 1000; if (us < bq) bq = us;
    }
    msgctl(id, IPC_RMID, 0); mq_close(q); mq_unlink("/ipcb-p");
    result("msgsnd + msgrcv 64 bytes, one process", "us", bm);
    result("mq_send + mq_receive 64 bytes, one process", "us", bq);
  }
  { /* POSIX semaphore option A: sem_post and sem_wait as one semop each, nobody waiting */
    int id = semget(IPC_PRIVATE, 1, 0600);
    double best = 1e18;
    for (int b = 0; b < 20; b++) { double t0 = now_us(); if (!post_wait(id, 1000)) break; double us = (now_us() - t0) / 1000; if (us < best) best = us; }
    semctl(id, 0, IPC_RMID);
    result("semop +1 then semop -1, uncontended (POSIX semaphores on System V)", "us", best);
  }
  /* a semaphore round trip while K other processes sleep on other semaphores of the set */
  static const int idle[] = {0, 1, 16};
  for (int k = 0; k < 3; k++) {
    sem_id = semget(IPC_PRIVATE, 2 + idle[k], 0600);
    char a[32], n[32], who[32];
    snprintf(a, sizeof a, "%d", sem_id);
    pid_t sleepers[16];
    for (int i = 0; i < idle[k]; i++) { snprintf(who, sizeof who, "%d", 2 + i); sleepers[i] = partner("idle-sem", a, who, "1"); }
    struct timespec t = {0, 20000000L}; nanosleep(&t, 0); /* let them fall asleep */
    snprintf(n, sizeof n, "%d", 20 * BATCH);
    int asleep = 0;
    for (int i = 0; i < idle[k]; i++) asleep += semctl(sem_id, 2 + i, GETNCNT);
    unsigned long long calls0 = sleeper_calls(sleepers, idle[k]);
    pid_t c = partner("echo-sem", a, "", n);
    double best = 1e18;
    for (int b = 0; b < 20; b++) { double t0 = now_us(); if (!batch(SEM, buf, BATCH)) break; double us = (now_us() - t0) / BATCH; if (us < best) best = us; }
    unsigned long long calls1 = sleeper_calls(sleepers, idle[k]);
    if (idle[k]) {
      char nm[96];
      snprintf(nm, sizeof nm, "  (%d of %d others asleep; their system calls during %d round trips)", asleep, idle[k], 20 * BATCH);
      result(nm, "calls", (double)(calls1 - calls0));
    }
    int st; waitpid(c, &st, 0);
    semctl(sem_id, 0, IPC_RMID); /* the sleepers get EIDRM and leave */
    for (int i = 0; i < idle[k]; i++) waitpid(sleepers[i], &st, 0);
    char name[96];
    snprintf(name, sizeof name, "semaphore round trip, %d others asleep on the set", idle[k]);
    result(name, "us", best);
  }
}

int main(int argc, char **argv) {
  if (argc > 4 && !strcmp(argv[1], "idle-sem")) { struct sembuf p = {(unsigned short)atoi(argv[3]), -1, 0}; semop(atoi(argv[2]), &p, 1); return 0; }
  if (argc > 4 && (!strncmp(argv[1], "echo-", 5) || !strncmp(argv[1], "stream-", 7))) return run_partner(argc, argv);
#ifndef __wasm__
  { static char me[512]; ssize_t n = readlink("/proc/self/exe", me, sizeof me - 1); if (n > 0) { me[n] = 0; self = me; } }
#endif
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--json")) json = 1;
    else if (!strncmp(argv[i], "--rounds=", 9)) rounds = atoi(argv[i] + 9);
    else if (!strncmp(argv[i], "--batch=", 8)) BATCH = atoi(argv[i] + 8);
    else if (!strcmp(argv[i], "--micro")) micro_only = 1;
  }
  if (json) printf("{\"results\": [\n");
  if (micro_only) { micro(); if (json) printf("\n]}\n"); return 0; }
  else printf("ipcbench: round trip of a %d-byte message between two processes (best batch, first batch)\n", MSG);
  static char buf[8192];
  int batches = rounds / BATCH;
  for (int k = 0; k < NKINDS; k++) {
    pid_t c = setup(k, batches * BATCH);
    double best = 1e18, first = 0;
    int ok = 1;
    for (int b = 0; b < batches && ok; b++) {
      double t0 = now_us();
      ok = batch(k, buf, BATCH);
      double us = (now_us() - t0) / BATCH;
      if (b == 0) first = us;
      if (us < best) best = us;
    }
    teardown(k, c);
    char name[96];
    snprintf(name, sizeof name, "round trip, %s, best", kname[k]); result(name, "us", ok ? best : -1);
    snprintf(name, sizeof name, "round trip, %s, first batch", kname[k]); result(name, "us", ok ? first : -1);
  }
  if (!json) printf("ipcbench: one way, the child sends, the parent receives (best of 3 runs)\n");
  static const int sizes[] = {64, 4096};
  for (int si = 0; si < 2; si++)
    for (int k = 0; k < SEM; k++) {
      double best = 1e18;
      for (int r = 0; r < 3; r++) { double us = stream(k, sizes[si], 10 * BATCH); if (us >= 0 && us < best) best = us; }
      char name[96];
      snprintf(name, sizeof name, "one way, %d bytes, %s", sizes[si], kname[k]);
      result(name, "us/msg", best < 1e18 ? best : -1);
    }
  { /* what moving bytes between a process's memory and the kernel's costs: a 64 KiB pipe
     * write and read in one process is two such copies plus two cheap calls */
    int p[2];
    pipe(p);
    static char big[65536];
    double best = 1e18;
    for (int b = 0; b < 20; b++) {
      double t0 = now_us();
      for (int i = 0; i < 50; i++) if (write(p[1], big, sizeof big) != (ssize_t)sizeof big || read(p[0], big, sizeof big) != (ssize_t)sizeof big) break;
      double us = (now_us() - t0) / 100; /* per 64 KiB copied */
      if (us < best) best = us;
    }
    close(p[0]); close(p[1]);
    result("copy of 64 KiB between two memories (pipe)", "us", best);
  }
  if (geteuid() == 0) { /* a deeper queue: the sender switches out less often */
    mq_depth = 128;
    for (int si = 0; si < 2; si++) {
      double best = 1e18;
      for (int r = 0; r < 3; r++) { double us = stream(MQ, sizes[si], 10 * BATCH); if (us >= 0 && us < best) best = us; }
      char name[96];
      snprintf(name, sizeof name, "one way, %d bytes, POSIX queue 128 deep", sizes[si]);
      result(name, "us/msg", best < 1e18 ? best : -1);
    }
  }
  if (json) printf("\n]}\n");
  return 0;
}
