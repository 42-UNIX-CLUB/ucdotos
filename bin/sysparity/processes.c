// SPDX-License-Identifier: GPL-2.0-or-later
/* sysparity cases: processes and resources (waitid, getsid, limits, usage, priorities,
 * the scheduler calls, prctl, personality). */
#include "sp.h"
#ifndef __wasm__
#include <sys/resource.h>
#include <sys/prctl.h>
#include <sched.h>
#endif
#ifndef P_ALL
#define P_ALL 0
#define P_PID 1
#define P_PGID 2
#endif
#ifndef WEXITED
#define WEXITED 4
#endif
#ifndef WSTOPPED
#define WSTOPPED 2
#endif
#ifndef WNOWAIT
#define WNOWAIT 0x01000000
#endif
#ifndef CLD_EXITED
#define CLD_EXITED 1
#define CLD_KILLED 2
#endif
#ifndef RLIMIT_NOFILE
#define RLIMIT_CPU 0
#define RLIMIT_NOFILE 7
#endif
#ifndef RUSAGE_SELF
#define RUSAGE_SELF 0
#define RUSAGE_CHILDREN (-1)
#endif
#ifndef PRIO_PROCESS
#define PRIO_PROCESS 0
#endif
#ifndef SCHED_OTHER
#define SCHED_OTHER 0
#define SCHED_FIFO 1
#define SCHED_RR 2
#endif
#ifndef PR_SET_PDEATHSIG
#define PR_SET_PDEATHSIG 1
#define PR_GET_PDEATHSIG 2
#define PR_SET_NAME 15
#define PR_GET_NAME 16
#define PR_GET_NO_NEW_PRIVS 39
#define PR_SET_NO_NEW_PRIVS 38
#endif
struct sp_rlimit64 { unsigned long long cur, max; };

/* ---- waitid ---- */
static void waitid_exit(void) {
  long pid = sp_child("exit", "3");
  T_ok("spawn", pid);
  unsigned char si[128];
  memset(si, 0, sizeof si);
  long r = sc(SYS_waitid, P_PID, pid, si, WEXITED, 0);
  T_ret("ret", r);
  T_val("signo", ((int *)si)[0]);
  T_val("code", ((int *)si)[2]);
  T_bool("pid_matches", SI_INT(si, 0) == pid);
  T_val("status", SI_INT(si, 2));
}
static void waitid_killed(void) {
  long pid = sp_child("pause", 0);
  T_ok("spawn", pid);
  struct timespec ts = {0, 20000000};
  nanosleep(&ts, 0);
  T_ret("kill", sc(SYS_kill, pid, SIGTERM));
  unsigned char si[128];
  memset(si, 0, sizeof si);
  T_ret("ret", sc(SYS_waitid, P_PID, pid, si, WEXITED, 0));
  T_val("code", ((int *)si)[2]);
  T_val("status", SI_INT(si, 2));
}
static void waitid_nohang(void) {
  long pid = sp_child("sleep", "300");
  unsigned char si[128];
  memset(si, 0xff, sizeof si);
  T_ret("ret", sc(SYS_waitid, P_PID, pid, si, WEXITED | WNOHANG, 0));
  T_val("pid_zeroed", SI_INT(si, 0));
  sc(SYS_kill, pid, SIGKILL);
  sp_reap(pid, 0);
}
static void waitid_nowait(void) {
  long pid = sp_child("exit", "5");
  unsigned char si[128];
  T_ret("peek", sc(SYS_waitid, P_PID, pid, si, WEXITED | WNOWAIT, 0));
  T_val("peek_status", SI_INT(si, 2));
  memset(si, 0, sizeof si);
  T_ret("take", sc(SYS_waitid, P_PID, pid, si, WEXITED, 0));
  T_val("take_status", SI_INT(si, 2));
  T_ret("again", sc(SYS_waitid, P_PID, pid, si, WEXITED, 0));
}
static void waitid_errors(void) {
  unsigned char si[128];
  T_ret("no_children", sc(SYS_waitid, P_ALL, 0, si, WEXITED, 0));
  T_ret("bad_idtype", sc(SYS_waitid, 7, 0, si, WEXITED, 0));
  T_ret("no_options", sc(SYS_waitid, P_ALL, 0, si, 0, 0));
  T_ret("bad_options", sc(SYS_waitid, P_ALL, 0, si, WEXITED | 0x100, 0));
}

/* ---- wait4 with rusage ---- */
static void wait4_rusage(void) {
  long pid = sp_child("exit", "0");
  long ru[64];
  int st = -1;
  T_bool("pid_matches", sc(SYS_wait4, pid, &st, 0, ru) == pid);
  T_val("status", st);
}

/* ---- getsid ---- */
static void getsid_basic(void) {
  long self = sc(SYS_getsid, 0);
  T_ok("self", self);
  T_bool("zero_is_self", self == sc(SYS_getsid, sc(SYS_getpid)));
  T_ret("missing", sc(SYS_getsid, 999999));
  long pid = sp_child("sleep", "200");
  T_bool("child_inherits", sc(SYS_getsid, pid) == self);
  sc(SYS_kill, pid, SIGKILL);
  sp_reap(pid, 0);
}
static void getsid_new_session(void) {
  long pid = sp_child("setsid", "200");
  struct timespec ts = {0, 50000000};
  nanosleep(&ts, 0);
  T_bool("child_leads", sc(SYS_getsid, pid) == pid);
  int st;
  sp_reap(pid, &st);
  T_val("setsid_ok", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
}

/* ---- limits ---- */
static void getrlimit_basic(void) {
  unsigned long r[2] = {0, 0};
  T_ret("ret", sc(SYS_getrlimit, RLIMIT_NOFILE, r));
  T_bool("soft_le_hard", r[0] <= r[1]);
  T_ret("bad_resource", sc(SYS_getrlimit, 99, r));
}
static void setrlimit_soft(void) {
  unsigned long r[2], s[2];
  sc(SYS_getrlimit, RLIMIT_NOFILE, r);
  s[0] = 16; s[1] = r[1];
  T_ret("lower_soft", sc(SYS_setrlimit, RLIMIT_NOFILE, s));
  unsigned long g[2] = {0, 0};
  sc(SYS_getrlimit, RLIMIT_NOFILE, g);
  T_val("soft_now", (long)g[0]);
  /* enforcement: descriptors at or above the soft limit cannot be made */
  long fd = sc(SYS_fcntl, 0, F_DUPFD, 20);
  T_ret("dup_above", fd);
  if (fd >= 0) sc(SYS_close, fd);
  long last = 0;
  for (int i = 0; i < 20 && (last = sc(SYS_dup, 0)) >= 0; i++) {}
  T_ret("dup_until_full", last < 0 ? last : 0);
  T_ret("restore", sc(SYS_setrlimit, RLIMIT_NOFILE, r));
}
static void setrlimit_errors(void) {
  unsigned long r[2], s[2];
  sc(SYS_getrlimit, RLIMIT_NOFILE, r);
  s[0] = r[1]; s[1] = r[1] > 8 ? 8 : r[1]; /* soft above hard (with r[1] > 8) */
  T_ret("soft_above_hard", sc(SYS_setrlimit, RLIMIT_NOFILE, s));
  s[0] = r[0]; s[1] = r[1] + 1;
  T_ret("raise_hard", r[1] + 1 ? sc(SYS_setrlimit, RLIMIT_NOFILE, s) : -EPERM);
  T_ret("bad_resource", sc(SYS_setrlimit, 99, r));
}
static void prlimit64_basic(void) {
  struct sp_rlimit64 old = {0, 0}, nw;
  T_ret("get", sc(SYS_prlimit64, 0, RLIMIT_NOFILE, 0, &old));
  T_bool("soft_le_hard", old.cur <= old.max);
  nw.cur = 12; nw.max = old.max;
  struct sp_rlimit64 prev = {0, 0};
  T_ret("set", sc(SYS_prlimit64, 0, RLIMIT_NOFILE, &nw, &prev));
  T_bool("prev_is_old", prev.cur == old.cur && prev.max == old.max);
  struct sp_rlimit64 now = {0, 0};
  sc(SYS_prlimit64, 0, RLIMIT_NOFILE, 0, &now);
  T_val("soft_now", (long long)now.cur);
  T_ret("restore", sc(SYS_prlimit64, 0, RLIMIT_NOFILE, &old, 0));
  T_ret("init_process", sc(SYS_prlimit64, 1, RLIMIT_NOFILE, 0, &now));
  T_ret("missing_pid", sc(SYS_prlimit64, 999999, RLIMIT_NOFILE, 0, &now));
  T_ret("bad_resource", sc(SYS_prlimit64, 0, 99, 0, &now));
}
static void prlimit64_child(void) {
  long pid = sp_child("sleep", "200");
  struct sp_rlimit64 l = {0, 0};
  T_ret("read_child", sc(SYS_prlimit64, pid, RLIMIT_NOFILE, 0, &l));
  T_bool("soft_le_hard", l.cur <= l.max);
  sc(SYS_kill, pid, SIGKILL);
  sp_reap(pid, 0);
}

/* ---- usage ---- */
static void getrusage_basic(void) {
  long ru[64];
  T_ret("self", sc(SYS_getrusage, RUSAGE_SELF, ru));
  T_ret("children", sc(SYS_getrusage, RUSAGE_CHILDREN, ru));
  T_ret("thread", sc(SYS_getrusage, 1, ru));
  T_ret("bad_who", sc(SYS_getrusage, 5, ru));
  T_ret("bad_pointer", sc(SYS_getrusage, RUSAGE_SELF, SP_BADPTR));
}
static void times_basic(void) {
  long t[4] = {-1, -1, -1, -1};
  long r = sc(SYS_times, t);
  T_ok("ret", r);
  T_bool("fields_set", t[0] >= 0 && t[1] >= 0 && t[2] >= 0 && t[3] >= 0);
  T_ok("null_ok", sc(SYS_times, 0));
}

/* ---- priorities ---- */
static void getpriority_basic(void) {
  long p = sc(SYS_getpriority, PRIO_PROCESS, 0); /* 20 - nice; the nice value itself depends on the launcher */
  T_ok("raw_self", p);
  T_bool("in_range", p >= 1 && p <= 40);
  T_ret("bad_which", sc(SYS_getpriority, 9, 0));
  T_ret("missing", sc(SYS_getpriority, PRIO_PROCESS, 999999));
}
static void setpriority_lower(void) {
  long before = sc(SYS_getpriority, PRIO_PROCESS, 0);
  long pid = sp_child("sleep", "300");
  T_ret("set_child_10", sc(SYS_setpriority, PRIO_PROCESS, pid, 10));
  T_ret("child_raw", sc(SYS_getpriority, PRIO_PROCESS, pid));
  T_ret("clamp_99", sc(SYS_setpriority, PRIO_PROCESS, pid, 99));
  T_ret("child_raw_clamped", sc(SYS_getpriority, PRIO_PROCESS, pid));
  T_ret("self_unchanged", sc(SYS_getpriority, PRIO_PROCESS, 0) == before ? 0 : -1);
  sc(SYS_kill, pid, SIGKILL);
  sp_reap(pid, 0);
}

/* ---- scheduler ---- */
static void sched_policy(void) {
  long pol = sc(SYS_sched_getscheduler, 0); /* OTHER, BATCH or IDLE: a priority daemon on the host may move us between them */
  T_ok("getscheduler", pol);
  T_bool("normal_class", pol == SCHED_OTHER || pol == 3 || pol == 5);
  T_ret("missing", sc(SYS_sched_getscheduler, 999999));
  int prm = -1;
  T_ret("getparam", sc(SYS_sched_getparam, 0, &prm));
  T_val("priority", prm);
  T_ret("max_fifo", sc(SYS_sched_get_priority_max, SCHED_FIFO));
  T_ret("min_fifo", sc(SYS_sched_get_priority_min, SCHED_FIFO));
  T_ret("max_other", sc(SYS_sched_get_priority_max, SCHED_OTHER));
  T_ret("max_bad", sc(SYS_sched_get_priority_max, 42));
  prm = 0;
  T_ret("set_other", sc(SYS_sched_setscheduler, 0, SCHED_OTHER, &prm));
  prm = 5;
  T_ret("other_with_prio", sc(SYS_sched_setscheduler, 0, SCHED_OTHER, &prm));
  T_ret("bad_policy", sc(SYS_sched_setscheduler, 0, 42, &prm));
  prm = 0;
  T_ret("setparam", sc(SYS_sched_setparam, 0, &prm));
}
static void sched_rr(void) {
  struct timespec ts = {-1, -1};
  T_ret("rr_interval", sc(SYS_sched_rr_get_interval, 0, &ts));
  T_bool("filled", ts.tv_sec >= 0 && ts.tv_nsec >= 0);
  T_ret("missing", sc(SYS_sched_rr_get_interval, 999999, &ts));
}
static void sched_affinity(void) {
  unsigned long m[16];
  memset(m, 0, sizeof m);
  long r = sc(SYS_sched_getaffinity, 0, sizeof m, m);
  T_ok("get", r);
  T_bool("cpu0", (m[0] & 1) != 0);
  T_ret("too_small", sc(SYS_sched_getaffinity, 0, 1, m));
  unsigned long one = 1;
  T_ret("set_cpu0", sc(SYS_sched_setaffinity, 0, sizeof one, &one));
  unsigned long none = 0;
  T_ret("set_empty", sc(SYS_sched_setaffinity, 0, sizeof none, &none));
}

/* ---- prctl, personality ---- */
static void prctl_name(void) {
  char nm[32] = "";
  T_ret("set", sc(SYS_prctl, PR_SET_NAME, "spname", 0, 0, 0));
  T_ret("get", sc(SYS_prctl, PR_GET_NAME, nm, 0, 0, 0));
  T_str("name", nm);
  T_ret("set_long", sc(SYS_prctl, PR_SET_NAME, "abcdefghijklmnopqrstuvwxyz", 0, 0, 0));
  memset(nm, 0, sizeof nm);
  sc(SYS_prctl, PR_GET_NAME, nm, 0, 0, 0);
  T_str("truncated", nm);
}
static void prctl_misc(void) {
  int sig = -1;
  T_ret("set_pdeathsig", sc(SYS_prctl, PR_SET_PDEATHSIG, SIGUSR1, 0, 0, 0));
  T_ret("get_pdeathsig", sc(SYS_prctl, PR_GET_PDEATHSIG, &sig, 0, 0, 0));
  T_val("pdeathsig", sig);
  T_ret("bad_pdeathsig", sc(SYS_prctl, PR_SET_PDEATHSIG, 99, 0, 0, 0));
  sc(SYS_prctl, PR_SET_PDEATHSIG, 0, 0, 0, 0);
  T_ret("nnp_before", sc(SYS_prctl, PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0));
  T_ret("nnp_bad_args", sc(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 1, 0, 0));
  T_ret("bad_option", sc(SYS_prctl, 99999, 0, 0, 0, 0));
}
static void personality_basic(void) {
  T_ret("query", sc(SYS_personality, 0xffffffffUL));
  T_ret("set_linux", sc(SYS_personality, 0));
  T_ret("query_again", sc(SYS_personality, 0xffffffffUL));
}

const struct tcase cases_processes[] = {
  {"waitid", "exit", waitid_exit},
  {"waitid", "killed", waitid_killed},
  {"waitid", "nohang", waitid_nohang},
  {"waitid", "nowait", waitid_nowait},
  {"waitid", "errors", waitid_errors},
  {"wait4", "rusage", wait4_rusage},
  {"getsid", "basic", getsid_basic},
  {"getsid", "new_session", getsid_new_session},
  {"getrlimit", "basic", getrlimit_basic},
  {"setrlimit", "soft", setrlimit_soft},
  {"setrlimit", "errors", setrlimit_errors},
  {"prlimit64", "basic", prlimit64_basic},
  {"prlimit64", "child", prlimit64_child},
  {"getrusage", "basic", getrusage_basic},
  {"times", "basic", times_basic},
  {"getpriority", "basic", getpriority_basic},
  {"setpriority", "lower", setpriority_lower},
  {"sched_getscheduler", "policy", sched_policy},
  {"sched_rr_get_interval", "basic", sched_rr},
  {"sched_getaffinity", "basic", sched_affinity},
  {"prctl", "name", prctl_name},
  {"prctl", "misc", prctl_misc},
  {"personality", "basic", personality_basic},
  {0, 0, 0},
};

/* ---- benchmarks ---- */
SP_BATCH static int b_getsid(long n) { for (long i = 0; i < n; i++) sp_sink += sc(SYS_getsid, 0); return 0; }
SP_BATCH static int b_getrlimit(long n) { unsigned long r[2]; for (long i = 0; i < n; i++) if (sc(SYS_getrlimit, RLIMIT_NOFILE, r)) return -1; return 0; }
SP_BATCH static int b_prlimit(long n) { struct sp_rlimit64 l; for (long i = 0; i < n; i++) if (sc(SYS_prlimit64, 0, RLIMIT_NOFILE, 0, &l)) return -1; return 0; }
SP_BATCH static int b_getrusage(long n) { long ru[64]; for (long i = 0; i < n; i++) if (sc(SYS_getrusage, RUSAGE_SELF, ru)) return -1; return 0; }
SP_BATCH static int b_times(long n) { long t[4]; for (long i = 0; i < n; i++) sp_sink += sc(SYS_times, t); return 0; }
SP_BATCH static int b_getpriority(long n) { for (long i = 0; i < n; i++) sp_sink += sc(SYS_getpriority, PRIO_PROCESS, 0); return 0; }
SP_BATCH static int b_sched(long n) { for (long i = 0; i < n; i++) sp_sink += sc(SYS_sched_getscheduler, 0); return 0; }
SP_BATCH static int b_prctl(long n) { char nm[32]; for (long i = 0; i < n; i++) if (sc(SYS_prctl, PR_GET_NAME, nm, 0, 0, 0)) return -1; return 0; }
const struct tbench bench_processes[] = {
  {"getsid", "getsid(0)", 0, b_getsid, 0},
  {"getrlimit", "getrlimit NOFILE", 0, b_getrlimit, 0},
  {"prlimit64", "prlimit64 get NOFILE", 0, b_prlimit, 0},
  {"getrusage", "getrusage SELF", 0, b_getrusage, 0},
  {"times", "times", 0, b_times, 0},
  {"getpriority", "getpriority self", 0, b_getpriority, 0},
  {"sched_getscheduler", "sched_getscheduler", 0, b_sched, 0},
  {"prctl", "prctl GET_NAME", 0, b_prctl, 0},
  {0, 0, 0, 0, 0},
};
const struct tchild children_processes[] = {{0, 0}};
