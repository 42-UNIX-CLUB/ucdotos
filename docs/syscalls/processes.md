# Processes and resources: system calls

Part of the syscall parity work started on 2026-12-01 (one file per area under
`docs/syscalls/`). This file covers process identification, waiting, resource limits and
usage, priorities, scheduling policy, CPU affinity, `prctl` and `personality`, and the C
library around them. Branch `feat/syscalls-processes`.

## 1. Status of every call

Numbers are Linux's generic ones (`abi/abi.h`). "Kernel" is where the call is answered.
Every row marked done has checks in `bin/proctest.c` (`node tools/run.mjs --init=/bin/proctest`;
add `--admin` for the two set-user-ID checks of `PR_SET_NO_NEW_PRIVS`).

| Call (nr) | Status | Kernel | What it does here |
|---|---|---|---|
| `waitid` (95) | done | `kernel/proc.c` | `P_ALL`, `P_PID`, `P_PGID` (id 0 = own group), `WEXITED`, `WSTOPPED`, `WCONTINUED`, `WNOHANG`, `WNOWAIT`, Linux's 5th argument (rusage). Writes the six siginfo fields Linux writes (signo, errno, code, pid, uid, status). `P_PIDFD` gives `EBADF` (`EINVAL` for a negative id), which is what Linux answers for a descriptor that is not a pidfd: none is, until the Linux-only area adds `pidfd_open`. |
| `wait4` (260) | extended | `kernel/proc.c` | Now fills `rusage` (it was ignored) and refuses unknown option bits with `EINVAL`, as Linux. `__WALL`, `__WCLONE`, `__WNOTHREAD` are accepted and mean nothing (one thread per process). Shares one implementation with `waitid`. |
| `getsid` (156) | done | `kernel/resource.c` | Zombies keep their session, as Linux. |
| `getpgid` (155) | fixed | `kernel/syscall.c` | Answered `ESRCH` for a zombie; Linux answers its group. |
| `getrlimit` (163), `setrlimit` (164) | done | `kernel/resource.c` | The 32-bit `struct rlimit`; infinity is `0xffffffff`. The C library uses `prlimit64` instead. |
| `prlimit64` (261) | done | `kernel/resource.c` | Linux's rules: soft above hard is `EINVAL`; raising a hard limit needs root; `RLIMIT_NOFILE` can never go above the table (64, Linux's `nr_open`) even for root; another process needs matching real ids or root. Limits are inherited by spawn and fork and kept by exec. Kept and reported, not enforced (section 5.3). |
| `getrusage` (165) | done | `kernel/resource.c` | `RUSAGE_SELF`, `RUSAGE_CHILDREN`, `RUSAGE_THREAD` (= self). Fills `ru_utime`, `ru_maxrss`, `ru_nvcsw`, `ru_nivcsw` (section 2). |
| `times` (153) | done | `kernel/resource.c` | Ticks of 10 ms (`_SC_CLK_TCK` = 100). Returns ticks since boot, taken from the time the caller last started running instead of a clock read (less than one tick behind; 26 ns instead of 71). |
| `getpriority` (141), `setpriority` (140) | done | `kernel/resource.c` | `PRIO_PROCESS`, `PRIO_PGRP`, `PRIO_USER`. The raw call returns 20 - nice, as Linux; the C library converts. Linux's permission rules (`EPERM` for another user's process, `EACCES` for lowering without `RLIMIT_NICE` or root). Kept, inherited, reported; no effect on running yet (section 5.4). |
| `sched_setscheduler` (119), `sched_setparam` (118), `sched_getscheduler` (120), `sched_getparam` (121) | done | `kernel/resource.c` | `SCHED_OTHER`, `BATCH`, `IDLE`, `FIFO`, `RR`, and `SCHED_RESET_ON_FORK`. `SCHED_DEADLINE` gives `EINVAL` (Linux sets it only through `sched_setattr`). Real-time policies need root or `RLIMIT_RTPRIO`, with Linux's rules: without the limit no change of real-time policy (FIFO to RR included), and no priority above the current one and the limit. The parameter is copied before the process is looked up (`EFAULT` before `ESRCH`), as Linux. Kept, inherited, reported; no effect yet. |
| `sched_get_priority_max` (125), `_min` (126) | done | `kernel/resource.c` | 1 to 99 for FIFO and RR, 0 for the others, as Linux. |
| `sched_rr_get_interval` (127) | done | `kernel/resource.c` | The kernel's real time slice: 8 ms (`SLICE_MS`); 0 for `SCHED_FIFO`. |
| `sched_getaffinity` (123), `sched_setaffinity` (122) | done | `kernel/resource.c` | One CPU. The raw call returns 4 (one `unsigned long`), as Linux with one CPU. A mask without CPU 0 is `EINVAL`. |
| `prctl` (167) | done (part) | `kernel/resource.c` | `PR_SET_NAME`/`PR_GET_NAME` (15 bytes, changes `/proc/PID/comm` and `ps`), `PR_SET_PDEATHSIG`/`GET` (sent when the parent exits, after the new parent is set), `PR_SET_CHILD_SUBREAPER`/`GET` (orphans go to the nearest live subreaper ancestor, dead ones too), `PR_SET_NO_NEW_PRIVS`/`GET` (exec then grants no set-user-ID or set-group-ID), `PR_GET_DUMPABLE`/`SET` (kept; there are no core dumps). As Linux, an exec that changes the effective ids clears the parent-death signal and makes the process not dumpable (`fs.suid_dumpable` 0); any other exec makes it dumpable again. Every other option is `EINVAL`. |
| `personality` (92) | done | `kernel/resource.c` | Kept, inherited, returned; no flag has an effect. `0xffffffff` asks without changing. |
| `execveat` (281) | not built | | `fexecve` works without it (below). Section 6. |

C library (`libc/src/proc.c`, new headers `sys/resource.h`, `sys/times.h`, `sched.h`,
`sys/prctl.h`, `sys/personality.h`; additions to `sys/wait.h` and `unistd.h`):
`waitid wait3 wait4 getsid getrlimit setrlimit prlimit getrusage times getpriority
setpriority nice sched_yield sched_get_priority_max sched_get_priority_min sched_getparam
sched_setparam sched_getscheduler sched_setscheduler sched_rr_get_interval
sched_getaffinity sched_setaffinity sched_getcpu CPU_ZERO CPU_SET CPU_CLR CPU_ISSET
CPU_COUNT prctl personality getlogin getlogin_r fexecve ulimit` (`ulimit.h`), and the type
`id_t`.

- `prctl` reads only the arguments an option takes. A variadic argument that was not passed
  is garbage on wasm, so `prctl(PR_SET_NAME, name)` must not read four. The two
  `NO_NEW_PRIVS` options and unknown options read four, and the kernel wants the unused ones
  0, as Linux (`prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)`; a shorter call is as undefined as on
  Linux).

- `sched_setscheduler` returns the previous policy, as POSIX asks (glibc does too; the raw
  call returns 0).
- `fexecve` goes through `/proc/self/fd/N`, which reaches the open file itself, so it works
  after the file is renamed. Linux names the process after the descriptor number in this
  case too.
- `getlogin` returns `$LOGNAME`, as musl does. There are no login records (utmp). After
  `su`, which sets `LOGNAME`, it names the new user, where POSIX would keep the login
  user. Assumption, reversible: section 5.6.
- `nice` turns `EACCES` into `EPERM`, as POSIX asks.

## 2. What already held the answers, and what is new

The owner asked to reuse what exists instead of duplicating it. What each call reads:

| Answer | Comes from | New? |
|---|---|---|
| CPU time | `proc->cpu_ms`, measured by the host around every run (`proc_account`), the same figure `procinfo.cpu_us`, `CLOCK_PROCESS_CPUTIME_ID` and `ps` use | no |
| Memory high-water mark | the shim's `s()` (pages of the process's memory), the same figure `procinfo.mem_pages` uses. wasm memory never shrinks, so the current size is the peak, except after `pmigrate` | a peak kept at each read and at exit |
| Session, group, parent | `proc->sid`, `pgid`, `ppid` (job control) | no |
| Children's totals | added up by `wait` when it collects a child, as Linux (a child freed because `SIGCHLD` is ignored is not counted, as Linux) | yes: `cu_cpu_ms`, `cpeak_pages`, `cnvcsw`, `cnivcsw` |
| Voluntary and involuntary switches | `block_raw()` (a process parks) and `preempt()` (the 8 ms slice took the CPU back) | yes: two counters |
| Limits, nice, policy, prctl state | nothing existed | yes: 304 bytes per process slot |
| Name | `proc->name` (what `procinfo`, `ps`, `/proc/PID/comm` show) | no |
| Process count, descriptor count | `NPROC`, `NFD` | reported as the limits' defaults |

Not reused on purpose: `sysinfo` reports the whole machine, not a process.

### 2.1 A bug found on the way: the last run before exit was not counted

The host adds a run's CPU time when the process parks. A process that exits never parks
again: the host throws before accounting. Every process lost its last stretch of CPU
time, up to one 8 ms slice, in `procinfo.cpu_us` (so in `ps` and `htop`) as well. Found
because a child that computed 40 ms was reported as 32.1 ms in five runs out of five.
Fixed in `proc_exit` (the run in progress is added when the exiting process is the
running one), and `proc_account` now clears `resumed_at`, so "running" is known exactly
and a parked process killed from a host event is never charged for its sleep.

### 2.2 Defaults of the limits (assumption: they tell the truth about this machine)

| Limit | Soft / hard | Why |
|---|---|---|
| `RLIMIT_NOFILE` | 64 / 64 | `NFD`. Linux's default is 1024 / 4096; a program that reads 64 sees the real table. |
| `RLIMIT_NPROC` | 63 / 63 | `NPROC` - 1 (slot 0 is never used), and `sysconf(_SC_CHILD_MAX)` already said 63. |
| `RLIMIT_STACK` | 1 MiB / infinity | The program stack is fixed at link time (`-z stack-size=1048576`). Raising the soft limit changes nothing. |
| `RLIMIT_CORE` | 0 / infinity | There are no core dumps. |
| `RLIMIT_MSGQUEUE` | 819200 / 819200 | Linux's default; the IPC area decides what it means. |
| `RLIMIT_NICE`, `RLIMIT_RTPRIO` | 0 / 0 | Linux's defaults. |
| every other | infinity / infinity | |

## 3. Tests and measurements

### 3.1 Tests

| Suite | Result on this branch |
|---|---|
| `proctest` (new) | 102 checks, 0 failed; 106 with `--admin` |
| kernel `ktest` | 344 checks, 0 failed |
| kernel, admin session | 62 checks, 0 failed |
| C library `libctest` | 335 checks, 0 failed |
| shell `sh-tests` | 250 passed |
| `make test` (all ten suites, `processes` among them) | all passed |
| `kfuzz regress` | 7 seeds, PASS |
| `kfuzz` new seeds, 20,000 calls, 4 workers | 8001 to 8006: PASS on this build and on the base build. 7001 to 7009: see below |

All on 2026-12-01 under Node, final tree of the branch, load average 0.7 to 2.

**kfuzz runs that end without a verdict.** With the new case 61, some runs never print
PASS or FAIL: the supervisor stops in its 20 ms `usleep` and never comes back. Then node
either exits once every worker has gone (no verdict) or hangs (seen once, 40 minutes).
A diagnostic build that logs every supervisor step shows the last step is always the
`usleep`, never the blocking read in `drain()`. To separate the kernel from the fuzzer, the
same new `kfuzz` binary ran on the base kernel (`main` at `b46a945`) and on this branch's
kernel, seeds 7001, 7003, 7005, 7009, four rounds each, alternating: no verdict in 4 of
16 runs on the base kernel (2 hangs, 2 exits), and 5 of 16 on this kernel (all exits). The
old `kfuzz` on the base kernel gave a verdict in 11 of 11 runs, but it makes a different
sequence of calls. So the stall exists without this branch's kernel code and is exposed by
the new call sequence. Part of the cause, found by the time session with a debug print in
`proc_exit` and then counted: the supervisor (pid 1) is
killed by `SIGHUP` (exit code 257) while it is parked in `usleep`. When a pty's master
closes, `hangup()` in `kernel/tty.c` sends `SIGHUP` to the session of the pty's foreground
group. A worker that skipped `setsid` (about 20%) can open a pty whose foreground group is
the supervisor's, so a later close by another worker hangs up the supervisor's session.
`hangup()` calls `sig_send` directly, so the rule that a uid-1000 process cannot signal
pid 1 does not apply. On Linux a hangup reaches a session only through its controlling
terminal. Node then exits when only parked workers are left, or hangs when one still
holds a timer, which matches both endings seen. The count, also by the time session: in 30
runs, 12 stalled and 5 of those were pid 1 killed by this `SIGHUP`; with a no-op `SIGHUP` handler in the
supervisor, stalls fell to 2 of 30. So the hangup explains part of the stall and the rest
is unexplained. The files branch fixes `hangup()` in `kernel/tty.c` (hangup on Linux's
terms); the other options were the kfuzz supervisor catching `SIGHUP` and workers always
calling `setsid`. The remaining stalls are not investigated.

The `--debug` runs of the base build (seeds 7001 to 7007) each ended with
`kfuzz: FAIL ... 1 names left behind` (`/tmp/kfuz`, 160 or 176 bytes of heap). The
same seeds without `--debug` passed on base. Not investigated.

`kfuzz` has a new case (61) with every call of this area. Adding a case changes the call
sequence of every seed (the case is drawn from `below(62)` instead of `below(61)`), as the
earlier additions did.

### 3.2 Cost

Node, `tools/bench/ab.mjs` (sysbench, alternating runs, best and median), load average
0.7 to 2.1.

| Row | base `main` best / median | this branch best / median | median ratio |
|---|---|---|---|
| `getppid` | 7.95 / 8.74 ns | 7.93 / 8.65 ns | 0.99 |
| read 64 B | 30.7 / 33.0 ns | 30.7 / 32.9 ns | 1.00 |
| write 64 B | 13.6 / 14.8 ns | 13.8 / 15.0 ns | 1.02 |
| pipe | 55.7 / 58.7 ns | 55.4 / 59.0 ns | 1.01 |
| open + close | 127 / 137 ns | 127 / 136 ns | 0.99 |
| `stat` | 96.7 / 104 ns | 97.1 / 104 ns | 1.00 |
| `clock_gettime` | 71.4 / 75.1 ns | 69.9 / 76.1 ns | 1.01 |
| spawn + wait `true` (10 runs) | 50.4 / 57.6 us | 51.8 / 60.3 us | 1.05 |
| spawn + wait `true` (16 runs, repeated) | 50.4 / 58.8 us | 51.9 / 59.7 us | 1.02 |
| spawn + wait `sh -c :` (16 runs) | 68.9 / 90.1 us | 71.8 / 91.8 us | 1.02 |

The hot path is unchanged (`syscall_pid` was not touched). Spawn is about 1.5 us (3%)
slower on the best batch in all three measurements, with byte-identical programs. What
this branch adds per spawn and wait: a 256-byte copy of the limits, a few fields, one
shim call for the memory size and one clock read at exit. That should be under 0.3 us, so
most of the 1.5 us is not explained (code layout in the engine is a guess, not checked).

The calls of this area (`proctest bench`, best of 30 batches of 20,000 / the first 200
calls, three runs agreeing within 1 ns):

| Call | best | cold | what it costs |
|---|---|---|---|
| `getppid` (reference) | 6.9 ns | 79 to 101 ns | |
| `getsid` | 12.5 ns | 650 ns | |
| `getpriority(PRIO_PROCESS)` | 13.5 ns | 85 ns | a direct lookup (it scanned the 63 slots before: 67 ns in the tester's run) |
| `getpriority(PRIO_PGRP)` | 50 ns | 64 to 70 ns | a scan of the table, as Linux walks the group |
| `getrlimit` | 22.5 ns | 89 ns | the 16-byte copy out through the shim |
| `sched_getparam` | 22.9 ns | 76 to 93 ns | |
| `times` | 26.4 ns | 98 to 117 ns | no clock read: it uses the time the process last started running, less than one 10 ms tick behind. With one clock read it was 70.7 ns, with two (first version) 121 ns in the tester's run |
| `getrusage(RUSAGE_SELF)` | 85 ns | 456 to 502 ns | one clock read (60 to 100 ns, from JavaScript) for the run in progress, plus the memory-size shim call. Kept: `getrusage` reports microseconds, and without the read a loop would see its own CPU time move only in 8 ms steps. A clock page the C library reads without a call (time area) would remove it |
| `waitid` with no children | 64.7 ns | 551 to 576 ns | a scan of the table for children, as `wait4` always did |

Enforcement prototype (section 5.3): `RLIMIT_NOFILE` in `fd_alloc` and `dup3`,
`RLIMIT_NPROC` at spawn, `RLIMIT_CPU` at the time-slice check, built from this branch and
compared with it (10 runs): every row's best equal within 2% (getppid 8.75 / 8.74 ns, open +
close 126 / 126 ns, spawn 51.3 / 51.7 us) and medians within the noise in both directions
(pipe 0.93, read 0.95, open + close 1.04, spawn 0.98). The prototype is not wired into the
kernel. Its source, how each number was produced, and a behaviour check made on 2026-12-04
(which found three differences from Linux: `F_DUPFD` past the limit, no check at clone, and
a `SIGXCPU` storm past the soft CPU limit) are in `research/prototypes/limit-enforcement/`.

## 4. Linux distributions in the browser: what this area means for `lx`

Distribution programs run through `lx` (riscv64), which has its own system call layer
(`bin/lx/sys.c`, `sys_proc.c`) on top of this kernel. Today, for this area:

| Call | `lx` now | With this branch |
|---|---|---|
| `getsid` | asks the kernel, falls back to `getpgid` on `ENOSYS` | the kernel answers: right with no change to `lx` |
| `waitid` | built on `wait4` with `WNOHANG` only: no `WNOWAIT`, no stopped or continued children, si_status guessed from a wait status | the kernel has all of it; `lx` could pass the call through (the guest's siginfo has 64-bit offsets, so the six fields need moving) |
| `wait4` | passes only `WNOHANG` (`hb_wait4`: `options & 1`), zeroes rusage | the kernel takes `WUNTRACED`, `WCONTINUED` and fills rusage |
| `prlimit64`, `getrlimit`, `setrlimit` | fixed answers (stack 8 MiB, 64 descriptors), `setrlimit` ignored | the kernel keeps real, inherited limits; the guest's `struct rlimit64` is the kernel's layout |
| `getrusage`, `times` | own CPU time only, children always 0 | the kernel has children's totals, peaks and switch counts |
| `getpriority`, `setpriority` | always 20, set ignored | kept by the kernel |
| `sched_*` | answers 0 for everything | the kernel keeps policies; `sched_getaffinity` agrees (one CPU) |
| `prctl` | `PR_SET_NAME` ignored, `PR_GET_NAME` returns the engine's name; `PDEATHSIG`, `SUBREAPER`, `NO_NEW_PRIVS` ignored | the kernel acts on all four; a name set by a guest could show in `ps` |
| `personality` | (not listed in `lx`) | the kernel keeps it |

So the kernel is now the better place for all of these, and native wasm programs need them
too (`make`, shells, `time`, any program that calls `getrlimit` or `sysconf`). Passing them
through from `lx` is a change in `bin/lx/`, which this branch does not touch.

What a distribution needs beyond this area, from what is visible here: process counts
(section 5.2), pids that are not reused at once (section 5.1), `/proc/PID/stat`, `statm`
and `/proc/stat`, which `ps`, `top` and `procps` read and which `procfs` does not have
(section 6), and `pidfd_open` and `waitid(P_PIDFD)` (systemd uses them; Linux-only area).

## 5. Options for the owners

No recommendation is made. Measurements are in section 3.2.

### 5.1 How pids are allocated

Today: pid = slot index; the lowest free slot is taken, skipping numbers still used as a
live group or session id. A pid is reused at once. Consequences seen: the shell's wrong
status for a reused pid (STATUS.md section 2); `kill` of a remembered pid can reach a new
process (with 63 numbers and immediate reuse this happens within one burst of spawns);
stale wake-ups (harmless, by design).

| Option | What changes | Cost |
|---|---|---|
| A. Keep | nothing | the problems above stay |
| B. Cycle inside the 64 slots | `pid_alloc` starts after the last pid handed out | a few lines in `pid_alloc`; reuse comes after 63 spawns instead of at once. A `make` build spawns hundreds per second, so it narrows the window, does not close it |
| C. Separate the pid from the slot | pids count up to a maximum (Linux's default `pid_max` is 32768) and wrap, skipping live ones; the slot stays an index. The trampoline would pass the slot, not the pid, so `syscall_pid` stays one array index (no cost on the hot path). Every place that takes a pid from a program needs a pid-to-slot lookup: a scan of 64 slots, or a 32768-entry map (32 KB of kernel memory at one byte per pid with 64 slots) | about 58 uses of `procs[...]` and 28 of `fscred[...]` to review across 10 kernel files, the host's pid-keyed tables in `boot/host.mjs`, and `procfs` names. Touches the same files the other areas are editing |

### 5.2 How big the process table is

Today: 64 slots, fixed; `waitq` is one 64-bit mask, which is why (17 wait queues are
declared in kernel structures: pipes 2, sockets 3, terminals 3, network sockets 2, one per
process, and others).

Facts for the choice:
- A slot costs 3,304 bytes of kernel memory (`struct proc` 3,168 after this branch, was
  2,864; `struct fscred` 136). 64 slots = 207 KB.
- A process costs at least 1,152 KiB of wasm memory (18 pages: the 1 MiB stack and data),
  measured with `ps` for `sh`, `sleep` and `ps` alike, plus its instance. 64 processes
  hold at least 72 MiB; 256 at least 288 MiB; 1,024 at least 1.1 GiB. Memory, not the
  table, is the ceiling a browser tab hits first.
- `lx` processes are bigger: the guest's memory lives inside the engine's memory (not
  measured here).

| Option | What changes | Cost |
|---|---|---|
| A. 64, fixed | nothing | `RLIMIT_NPROC` and `_SC_CHILD_MAX` say 63; `forktest` sees `EAGAIN` after 62 children |
| B. Larger fixed (128, 256, 1024) | `waitq` becomes an array of 64-bit words; `wq_wake` walks the words | per wait queue 16, 32 or 128 bytes instead of 8; per slot 3,304 bytes (256 slots = 846 KB, 1024 = 3.4 MB of kernel memory at boot); loops over the table (`kill -1`, `id_in_use`, `sysinfo`, wait) grow linearly |
| C. Growable | slots allocated on demand (pointer table), wait queues as growable bitmaps or lists | kernel memory follows the live count; one more load on the hot path (`procs[pid]` becomes a pointer read) unless the trampoline passes the slot pointer; more code in the most central file |
| D. Shrink `struct proc` first | the 65 `k_sigaction` entries (1,560 bytes) and the three siginfo arrays (780 bytes) are 74% of a slot; moved to a block allocated when a process installs its first handler | makes B or C cheaper; touches the signals area |

### 5.3 Which resource limits to enforce, and how

Today every limit is kept, inherited and reported with Linux's rules, and none is
enforced beyond what the tables already enforce (64 descriptors and 63 processes are hard
facts anyway). What enforcing each one would mean on wasm:

| Limit | How it could be enforced here | Cost measured or estimated |
|---|---|---|
| `RLIMIT_NOFILE` | compare in `fd_alloc` (`EMFILE`), `F_DUPFD` (`EINVAL`) and `dup2`/`dup3` (`EBADF`). A cross-system tester found exactly this difference from Linux (soft limit 16: `dup` past 16 and `F_DUPFD` at 20 still succeed here) | prototype: open + close best 126 / 126 ns, median +4% (noise level); one compare |
| `RLIMIT_NPROC` | count the caller's real uid at spawn and clone (`EAGAIN`; root exempt, as Linux) | prototype: spawn + wait best 51.7 / 51.3 us (not measurable); a loop over 64 slots against a 50 us spawn |
| `RLIMIT_CPU` | at the time-slice check (every 256th call, already reads the clock): `SIGXCPU` at the soft limit, `SIGKILL` at the hard one. A loop with no system call is never checked (the known limit of slicing) | prototype: `getppid` 8.75 / 8.74 ns (the check is off the hot path) |
| `RLIMIT_AS`, `RLIMIT_DATA` | a program grows its own memory with `memory.grow`, with no system call, so the kernel never sees it. (a) the C library's `malloc` checks the limit: cooperative, a program can bypass it, and a change by another process is not seen; (b) programs import their memory and the host gives it a `maximum` from the limit at spawn and exec: the engine enforces it for free, but only from the next exec, and every program must be linked with `--import-memory`; (c) not enforced | (a) one compare per memory growth; (b) a link and host change, no runtime cost |
| `RLIMIT_STACK` | fixed at link time; cannot change for a running or new program without relinking | report only |
| `RLIMIT_FSIZE` | in the regular file write path (`SIGXFSZ`, `EFBIG`): the files area | one compare per write |
| `RLIMIT_CORE`, `MEMLOCK`, `RSS`, `LOCKS` | nothing to enforce (no cores, no swap; Linux ignores `RSS` and `LOCKS`) | none |
| `RLIMIT_SIGPENDING`, `MSGQUEUE`, `RTPRIO`, `RTTIME`, `NICE` | belong with queued signals (signals area), message queues (IPC area) and a scheduler (5.4) | |

The choice per limit: enforce as above, enforce some, or keep reporting only.

### 5.4 What priorities and policies can do

The kernel does not pick who runs. A process runs until it blocks or its 8 ms slice ends;
then the host's event loop resumes whichever promise is ready. Nice values and policies are
now kept and reported, and change nothing. Options:

| Option | What it does | Cost |
|---|---|---|
| A. Keep and report only (now) | programs that set them work; nothing is faster or slower | none |
| B. Slice length by priority | `SLICE_MS` scaled per process (for example nice 19 runs 2 ms, nice -20 runs 16 ms; FIFO never sliced) at the existing check | one load and compare in `slice_over`, which runs every 256th call; the 8 ms slice itself is a decision of the owners (DECISIONS.md), so changing it per process needs their word |
| C. A run queue in the host | the host resumes ready processes in priority order instead of promise order | a change in `boot/host.mjs` (firmware), and JSPI decides when a resumed stack actually runs |
| D. Wait for the Worker model | with processes in Workers, priorities could decide which ones get a Worker; browsers expose no thread priorities | depends on WORKER-PROCESSES.md |

### 5.5 System time

All CPU time is reported as user time (`ru_stime` and `tms_stime` are 0). The kernel
runs on the caller's thread and the host measures one figure. Splitting it needs a clock
read at every kernel entry and exit (about 100 to 200 ns each, PERFORMANCE.md), which is
more than a cheap call costs. Options: keep (now); measure kernel time only for calls that
block or take the slow path; estimate it.

### 5.6 Where `getlogin` gets its answer

`$LOGNAME` (now, as musl). Others: the owner of the controlling terminal; a login uid kept
by the kernel per session (set by init or a future login program, as Linux's
`/proc/self/loginuid`), which would survive `su`.

## 6. Not built, and dependencies on other areas

- `execveat` (281): `fexecve` works through `/proc/self/fd`; a kernel call would need
  `sys_execve` split so that it takes an inode, plus `AT_EMPTY_PATH`. Not in any area's
  list; it is exec, so it would sit here.
- `/proc/PID/stat`, `statm`, `limits`, `/proc/stat`, `/proc/loadavg`: what `ps`, `top` and
  procps read. `/proc/PID/limits` could now be generated from the limits.
- `waitid(P_PIDFD)`: needs `pidfd_open` (Linux-only area).
- `RLIMIT_SIGPENDING` with queued real-time signals: signals area.
- `RLIMIT_MSGQUEUE`: IPC area.
- `RLIMIT_FSIZE` enforcement: files area.
- Per-thread values (`RUSAGE_THREAD`, `gettid`, per-thread nice) once threads exist:
  threads area. Today a thread is the process.
- `sched_yield` (124) returns 0 without yielding. A program that spins on `sched_yield`
  keeps the CPU until its 8 ms slice ends. Excluded from this area by the work split;
  noted for whoever takes it.
- Init (pid 1) frees an orphan that is already dead at once, instead of adopting it and
  waiting for it (older than this branch; Linux hands it to init, which reaps it). A
  subreaper does adopt it, unless it ignores `SIGCHLD` or set `SA_NOCLDWAIT`, in which case
  it is freed too. The visible difference: init never sees such an orphan in `wait`.
- `ru_maxrss` after `pmigrate`: the peak is kept from before the move only if it was read
  before (at exit or by `getrusage`).

## 7. Not tested

- `PRIO_USER` with several users' processes.
- `prlimit64` on another user's process with matching ids (only the refused case and root
  are tested).
- Any of this in a browser: every run above is under Node.
- `lx` guests: `lx` was not changed and not run against this kernel.

## 8. WASM-first review

Requested by the owners on 2026-12-04: every part of this branch that carries a Linux
mechanism over without adapting it to wasm. Facts only; nothing here was changed, and no
recommendation is made. Lines are at `e93861a`. "Slot" is one entry of the process table
(`struct proc`, 3,168 bytes on this branch).

### 8.1 Parts that do not fit wasm

**1. The sixteen Linux resource limits, kept as a table.**
`kernel/kernel.h:267`, `kernel/resource.c:32-55` (defaults, inheritance) and `:138-174`
(get and set).
- Why it does not fit: most limits name something a wasm process does not have, or that
  the kernel cannot see.
  - `RLIMIT_AS` and `RLIMIT_DATA`: a program grows its memory with `memory.grow`, with no
    system call.
  - `RLIMIT_STACK`: fixed at link time (`-z stack-size=1048576`, `Makefile:17`).
  - `RLIMIT_RSS`, `MEMLOCK`, `CORE`, `LOCKS`: there is no paging, no swap and no core dump.
  - `RLIMIT_NICE`, `RTPRIO`, `RTTIME`: there is no scheduler (item 5).
  - `RLIMIT_CPU`, `NOFILE`, `NPROC` and `FSIZE` could be enforced but are not.
  `setrlimit` accepts and stores every one of them, so a program that sets
  `RLIMIT_AS` to 64 MiB is told it succeeded and can still grow to 4 GiB.
- Cost:
  - 256 bytes per slot (16 KiB for 64 slots, 8% of a slot).
  - A 256-byte copy at every spawn and clone.
  - About 60 lines.
  - `getrlimit` 22.5 ns (section 3.2).
- A wasm-first version would keep only limits that name a resource the machine has:
  - The memory maximum of an instance. The engine enforces it on `memory.grow` at no cost,
    if programs import their memory and the host sets `maximum` at spawn and exec
    (section 5.3, option b).
  - The descriptor table, the process table, and CPU time measured at the time-slice
    check (the prototype).
  - The other numbers would be reported as fixed facts. `setrlimit` on them would either
    succeed without effect (today) or be refused. Programs such as shells call
    `setrlimit` and do not expect a refusal when they lower a limit.

**2. The stack limit reports one number for every program.**
`kernel/resource.c:35`.
- Why it does not fit: on Linux the stack limit decides the stack of the next exec. Here
  each program's stack is placed in its own memory by the linker (`--stack-first`,
  `Makefile:17`). The 1 MiB reported is true only for programs linked by this `Makefile`.
  `setrlimit(RLIMIT_STACK)` cannot change it for any program.
- Cost: none at run time.
- A wasm-first version would report the stack size of the running module, read from the
  module at load: with `--stack-first` the stack ends at the initial `__stack_pointer`,
  which every program exports (`Makefile:17`). Changing it would remain impossible without
  relinking.

**3. CPU time split into user and system time.**
`abi/abi.h:757-763` (`k_rusage`, `k_tms`), `kernel/resource.c:107` and `:123`,
`libc/include/sys/resource.h:15`.
- Why it does not fit: Linux charges time spent in the kernel separately. Here a system
  call is a direct wasm call on the same thread, and the host measures one figure per run:
  `performance.now()` at resume and at park (`boot/host.mjs:330`, `:345`, `:384`), plus
  `proc_exit` for the last run (`kernel/proc.c:160`). `ru_stime` and `tms_stime` are always
  0. The figure is the wall time of the run on the one thread. It includes kernel time,
  and any engine work done on that thread during the run (garbage collection,
  compilation). Its resolution is the host clock's: 0.1 ms in Chrome and about 1 ms in
  Firefox (PERFORMANCE.md), so a run shorter than that can count as 0.
- Cost:
  - One kernel call from the host at every park.
  - One clock read at exit.
  - `getrusage` 85 ns, most of it one clock read.
  - 16 bytes of always-zero system time in every `rusage`.
- A wasm-first version would report the one figure the machine has, as the time a process
  held the thread. Splitting it needs a clock read at every kernel entry and exit, 100 to
  200 ns each (section 5.5). Wasm has no instruction counter. A build that counts
  instructions would need the compiler to insert the counting into every program. Browsers
  offer nothing like wasmtime's fuel.

**4. `rusage` fields with no wasm counterpart, and `ru_maxrss`.**
`abi/abi.h:760-761`, `kernel/resource.c:73-77` and `:108`.
- Why it does not fit:
  - `ru_ixrss`, `idrss`, `isrss`, `minflt`, `majflt` and `nswap` are about pages, faults and
    swap. A wasm memory has no page faults the kernel can see, and there is no swap. They
    are always 0.
  - `ru_maxrss` is the size of the program's linear memory (64 KiB pages). Wasm memory
    never shrinks and counts pages that were never touched, including the 1 MiB stack.
    Every process reports at least 1,152 KiB. That is reserved size, not the resident
    size Linux reports.
  - `ru_inblock`, `oublock`, `msgsnd`, `msgrcv` and `nsignals` could be counted (file
    system, IPC and signal paths) and are not. That is a parity gap, not a wasm one.
- Cost:
  - 56 bytes of mostly-zero fields copied per call.
  - One shim call for the memory size per `getrusage` and per exit.
- A wasm-first version would report the memory size under its own meaning (reserved
  linear memory), and drop or zero the page fields by design. It could count `memory.grow`
  calls in place of faults, but only if the C library reported them: the kernel never sees
  a `memory.grow`.

**5. Nice values, scheduling policies and real-time priorities.**
`kernel/resource.c:176-268`, `kernel/kernel.h:272-273`, `libc/src/proc.c:52-72`.
- Why it does not fit: the kernel does not choose who runs. A process runs until it blocks
  or its 8 ms slice ends, and the host's event loop and JSPI decide which parked process
  resumes. The full Linux model is carried over with its permission rules:
  - nice -20 to 19
  - `SCHED_OTHER`, `BATCH`, `IDLE`, `FIFO`, `RR`
  - priorities 1 to 99 and `SCHED_RESET_ON_FORK`
  - `RLIMIT_NICE` and `RLIMIT_RTPRIO` checks
  Every call succeeds as on Linux and nothing changes. One answer is false:
  `sched_rr_get_interval` returns 0 for a `SCHED_FIFO` process, meaning "no time slice",
  but that process is still preempted every 8 ms like any other.
- Cost:
  - 4 bytes per slot.
  - About 90 lines.
  - `getpriority` 13.5 ns, and 50 ns for a process group (a table scan).
- A wasm-first version is one of the options in section 5.4:
  - a slice length per priority at the existing check
  - a run queue in the host
  - priorities that decide which processes get a Worker
  - or only the policies that are true (`SCHED_OTHER`), with the others refused

**6. CPU affinity, `sched_getcpu` and `cpu_set_t` for 1,024 CPUs.**
`kernel/resource.c:270-285`, `libc/src/proc.c:88-102`, `libc/include/sched.h:19-20`.
- Why it does not fit: there is one thread, so "one CPU, number 0" is true today, and
  `sched_setaffinity` is accepted with no meaning. If processes ever run in Workers (not
  built, `docs/WORKER-PROCESSES.md`), the number of CPUs becomes the number of Workers or
  `navigator.hardwareConcurrency`. Browsers give no way to pin a Worker to a core, so
  affinity masks still could not be honoured.
- Cost: negligible (a 4-byte mask; programs carry a 128-byte `cpu_set_t`).
- A wasm-first version would define a CPU as a thread the machine can run programs on. It
  would report their number, and accept masks over them without pinning.

**7. `personality`.**
`kernel/resource.c:348`, `kernel/kernel.h:271`.
- Why it does not fit: Linux personalities switch things this machine does not have:
  - address space randomisation (`ADDR_NO_RANDOMIZE`)
  - executable data (`READ_IMPLIES_EXEC`)
  - smaller address spaces (`ADDR_LIMIT_32BIT`, `ADDR_LIMIT_3GB`)
  - other systems' ABIs
  Wasm has no randomisation, never executes data, and always has a 32-bit address space.
  Any value is stored and returned, and nothing reads it (no other kernel file mentions
  it).
- Cost: 4 bytes per slot.
- A wasm-first version would answer a fixed `PER_LINUX` and either ignore flags or accept
  only those that are true by construction.

**8. The dumpable flag (`PR_SET_DUMPABLE`, and its reset at a set-user-ID exec).**
`kernel/resource.c:57-62` and `:295-298`, `kernel/proc.c:117`, `kernel/fork.c:121-123`.
- Why it does not fit: on Linux the flag decides whether a core dump is written and who
  may trace the process or read `/proc/PID/mem`. Here there are no core dumps, no
  `ptrace`, and `/proc` does not look at it. It is set, cleared and reported, and nothing
  else reads it (no other kernel file mentions it).
- Cost: 1 byte per slot, about 8 lines, and an id comparison at every exec.
- A wasm-first version would tie it to something that exists, for example who may read
  another process's entries in `/proc` or attach a host debugger. Otherwise it would report
  a fixed value.

**9. The process and descriptor limits report table sizes, not the real ceiling.**
`kernel/resource.c:37-38`.
- Why it does not fit: `RLIMIT_NPROC` says 63 and `RLIMIT_NOFILE` says 64 because those
  are the tables. On wasm the first ceiling a tab hits is memory: at least 1,152 KiB of
  wasm memory per process (section 5.2), 72 MiB for 64 processes. No limit or `sysconf`
  value reports how many processes the memory left can hold.
- Cost: none at run time.
- A wasm-first version would derive the process limit from the memory the host can still
  give. Browsers do not report that number: Chromium's non-standard `performance.memory`
  covers the JavaScript heap, not how much more wasm memory can be allocated.

**10. Limits and signals that act only at a system call (enforcement prototype).**
`research/prototypes/limit-enforcement/` (not wired in), and the signal design
(`kernel/signal.c`).
- Why it does not fit: `SIGXCPU`, the `SIGKILL` at the hard CPU limit, and a parent-death
  signal (`kernel/proc.c:173`) reach a running process only when it next enters the
  kernel. A loop with no system call is never checked. The CPU check runs on every 256th
  call, so a limit can be overshot by the CPU time of up to 255 calls. The prototype also
  repeats `SIGXCPU` on every call once past the soft limit (its README, section 3).
- Cost: measured as nil with no limit set; not measured with a limit set.
- A wasm-first version: within one thread, nothing can stop a loop with no system call.
  With processes in Workers, the host could end a Worker that is over its hard limit
  (`Worker.terminate`) without its cooperation.

### 8.2 Parts that were adapted (for completeness)

- **Context switch counts** (`kernel/proc.c:39`, `kernel/syscall.c:354`): a voluntary
  switch is a JSPI park, and an involuntary one is a time-slice preemption.
- **`times`** (`kernel/resource.c:117-127`): it reads no clock, because a clock read
  costs 60 to 100 ns from JavaScript. It uses the moment the process last started
  running, less than one 10 ms tick behind.
- **CPU time at exit** (`kernel/proc.c:158-160`): the host never accounts the last run of
  a process that exits, so the kernel adds it.
- **The wait calls, `getsid`, `prctl` names, subreapers, parent-death signals and
  `no_new_privs`**: kernel state only, with no machine dependency. Linux's semantics apply
  unchanged.
- **The C library's `prctl`** (`libc/src/proc.c`): it reads only the arguments an option
  takes, because a variadic argument that was not passed is garbage on wasm.
