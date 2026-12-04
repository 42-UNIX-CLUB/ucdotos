# Signals: system calls, design, measurements, open options

Area file for the signals work (branch `feat/syscalls-signals`, 2026-12-01). It lists
every signal call, what it does on UC.OS, how it is built, what it costs, how it is tested,
and the choices that are for the owners. Code: `kernel/signal.c`, `libc/src/signal.c`,
`libc/src/syswait.c`, `libc/include/signal.h`, `abi/abi.h` (the signals block at the end).
Tests: `bin/sigtest.c`. Benchmark: `bin/sigbench/` and `bin/sigbenchf/`.

Updated 2026-12-04: the baseline and the measurements documented step by step and checked
against the raw output (section 4, corrections in 4.6, raw output in Appendix A), and a
WASM-first review of the branch (section 9).

## 1. The calls

| Nr | Call | Status | Notes |
|---|---|---|---|
| 129 | kill | done (before) | pid > 0, 0, -1, < -1; permissions with enforcement level 2 |
| 178 | gettid | **new**, single-thread semantics | the pid; the threads area revises it when a thread model lands |
| 130 | tkill | **new**, single-thread semantics | `tgkill(tid, tid, sig)` without the group check, `si_code` SI_TKILL; the threads area revises it when a thread model lands |
| 131 | tgkill | done, fixed | tid must equal tgid (one thread per process); now gives `si_code` SI_TKILL, as Linux |
| 132 | sigaltstack | **new** | kernel keeps the stack (inherited by fork, dropped by exec); the libc switches to it (section 3.5) |
| 133 | rt_sigsuspend | done (before) | now through `sig_mask_begin` (section 3.4) |
| 134 | rt_sigaction | done (before) | `SIG_IGN` now also frees queued real-time entries |
| 135 | rt_sigprocmask | done (before) | |
| 136 | rt_sigpending | done, fixed | any sigsetsize up to 8 is accepted and that many bytes are written, as Linux |
| 137 | rt_sigtimedwait | **new** | the set stays in the mask while it waits; a signal of the set goes to the call, not to a handler; EINTR for a handler of another signal, never restarted; EAGAIN on timeout |
| 138 | rt_sigqueueinfo | **new** | caller's siginfo; a kernel `si_code` (>= 0) or SI_TKILL only towards oneself (EPERM, checked before ESRCH as Linux) |
| 139 | rt_sigreturn | ENOSYS, on purpose | handlers return normally into the libc; there is no signal frame to return from |
| 240 | rt_tgsigqueueinfo | **new** | as 138 for one thread; tid must equal tgid |
| 73 | ppoll | changed | the signal mask argument (5th, sigsetsize must be 8) and the time left written back to the timeout, as Linux; never restarted after a handler |
| 101 | nanosleep | changed | never restarted after a handler, SA_RESTART or not (Linux; the time area moves nanosleep to `kernel/time.c`) |
| 521 | sigtake (private) | changed | the libc's side of delivery: new restore mask, flags and fields (section 3.3) |

C library, new: `sigtimedwait`, `sigwaitinfo`, `sigwait`, `sigqueue`, `sigaltstack`,
`psignal`, `psiginfo`, `sighold`, `sigrelse`, `sigignore`, `sigpause`, `sigisemptyset`,
`sigandset`, `sigorset`; `SIGRTMIN` (34) and `SIGRTMAX` (64); `siginfo_t` in Linux's 128-byte
layout with `si_value`, `si_status`, `si_addr`, `si_band`, `si_fd`, `si_timerid`, `si_overrun`;
`union sigval`, `stack_t`, `ucontext_t` (with `uc_sigmask` and `uc_stack`), `struct sigevent`
and `SIGEV_*`; the `SI_*`, `ILL_*`, `FPE_*`, `SEGV_*`, `BUS_*`, `TRAP_*`, `POLL_*`, `CLD_*`
codes; `strsignal` names signals 32 to 64 as glibc does ("Real-time signal N").

Not done here, by ownership: `pthread_sigmask` and `pthread_kill` (threads area: with one
thread they equal `sigprocmask` and `tgkill`), `signalfd` (linux-only area, which uses
`sig_dequeue` and `sig_pending_set` from this branch), POSIX timers (time area, through
`sig_send_info` and `sig_on_dequeue`), `pselect6` (files area, through `sig_mask_begin`).

## 2. What changed in behaviour (all as Linux)

- **A blocked signal stays pending even when its action is to ignore it** (SIGCHLD,
  SIGWINCH, SIGCONT and SIGURG by default, or `SIG_IGN`). Before, it was dropped at once,
  so "block SIGCHLD, then `sigwaitinfo` or `signalfd`" never saw it. Unblocked while
  still ignored, it is dropped then.
- **A standard signal sent while one of the same number is pending keeps the first
  one's siginfo.** Before, the newer sender overwrote it.
- **`si_uid` is the sender's real uid** (for SIGCHLD the child's). Before, the libc wrote
  1000 always.
- **The third argument of an `SA_SIGINFO` handler is a `ucontext_t`**, not NULL. A change
  the handler makes to `uc_sigmask` is the mask the program gets back.
- **Handlers run in Linux's order**: after a handler, the mask it found is restored before
  the next signal is chosen (before, the restoring `rt_sigprocmask` was itself a delivery
  point, so a higher signal could run before a second instance of a lower one).
- **nanosleep and ppoll end with EINTR after any handler** (they restarted after a
  SA_RESTART handler before; ARCHITECTURE.md already said a sleep never restarts).

## 3. Design

### 3.1 Pending signals and their siginfo

- Standard signals (1 to 31) are bits in `proc->sig_pending`, with their siginfo in
  `proc->sig_info[sig - 1]`: a `struct ksig { s32 code; u32 w[3]; }`, where `w[0..2]` are
  the first three words of Linux's siginfo union (offsets 12, 16, 20: pid, uid, status or
  value; for timers id, overrun, value). 16 bytes a signal. `struct proc` lost the three
  `[65]` arrays it had (780 bytes) for 496 bytes plus 22 bytes of new fields.
- Real-time signals (32 to 64) queue. Each send is one block of the kernel heap
  (`struct sigq`, 28 bytes, 48 with the allocator's header), charged to the **real uid of
  the receiver**, as Linux's RLIMIT_SIGPENDING. One user may have `SIGQ_USER` (1024)
  pending in all its processes, about 48 KiB of kernel heap at most, and cannot use up
  another user's. At most `NPROC` uids can hold entries at once (a table of 64 slots).
  When a user's quota is full, `sigqueue` gets EAGAIN and `kill()` still makes the signal
  pending without its own siginfo (the receiver sees SI_USER from pid 0), both as Linux.
- Order: the lowest number first; one number's entries in the order they were sent.
- Entries go back to the heap when taken, when `SIG_IGN` is set, and when the process
  ends (`sig_flush` from `proc_exit`). exec keeps them, fork does not copy them.
- An earlier version used one fixed pool of 512 entries for the whole machine; the review
  pointed out that four processes could empty it for everyone. Replaced as above.

### 3.2 Sending

`sig_send_info(p, sig, struct ksig *)` is the one entry point (`sig_send` builds the
siginfo for the callers that existed before). Unblocked and ignored: dropped. Unblocked
with the default action: acts at once (terminate, stop, continue). Otherwise pending, and
then: a process waiting in `rt_sigtimedwait` for it is woken; a process with a handler is
kicked (its next system call takes the out-of-line check) and, if it is parked in a
blocking call, woken so that the call is interrupted.

### 3.3 Delivery, and how EINTR is decided

A signal reaches a program only when it enters the kernel (section 5). The kernel answers
the call with `-ERESTARTSYS` and "do not wait"; the inline wrapper calls the libc's slow
path, which runs `deliver()`. What changed:

- **`sigtake(t, restore, flags)`.** After a handler, the next `sigtake` puts back the mask
  that handler found (`restore`), then chooses the next signal: Linux's order, one call
  fewer per handler.
- **EINTR is decided in the libc, per delivery.** Before, the kernel kept one per-process
  flag (`eintr_next`) consumed at the next system call entry. When the time slice ended
  inside a handler, a delivery nested in it consumed the outer call's state, and the EINTR
  landed on the handler's own call: a 1 s `nanosleep` cut at 20 ms by a 100 ms handler
  returned 0 after 1,121 ms (found by the time area). Now the first `sigtake` of a delivery
  (`SIGTAKE_FIRST`) hands over "a blocking call was cut short" and "it never restarts" and
  the kernel forgets them. `deliver()` keeps them in its locals, runs the handlers, and
  decides: EINTR if the call was cut short and a handler without SA_RESTART ran (or the
  call never restarts). Then `sigtake(SIGTAKE_EINTR)` ends the call in the kernel
  (deadline cleared, `sigsuspend`'s mask back, time left written) and the wrapper returns
  `-EINTR` without retrying. The wrapper's fast path is still one compare.
- **The deadline travels with the delivery.** `proc->sleep_until` is one per process, so
  a timed call inside a handler used to take over and clear the deadline of the call it
  interrupted (found by the IPC area: a handler's 10 ms sleep took 268 ms). Now, when a
  handler is about to run, `SIGTAKE_FIRST` also moves the deadline (and the address where
  the call writes its time left) into `deliver()`'s locals; a restart gets them back with
  `SIGTAKE_RESUME`, an EINTR uses them in `SIGTAKE_EINTR`. When no handler runs, nothing
  moves and no call is added.
- **`sigtake` is never preempted by the time slice**, so a step of delivery cannot be cut
  in two. The slice is checked at the next call.

Other areas' hooks at these steps are function pointers in `kernel/signal.c`, NULL until
the area sets them at kernel start: `sig_hook_interrupted` (time: `time_sleep_interrupted`)
at `SIGTAKE_FIRST`; `sig_hook_eintr[0]` (time: `time_sleep_eintr`) and `sig_hook_eintr[1]`
(IPC: `ipc_call_ended`) at `SIGTAKE_EINTR`; `sig_on_dequeue` (time: POSIX timers) when an
`SI_TIMER` signal is taken.

### 3.4 Calls with a temporary mask

`sig_mask_begin(set)` on the first entry and `sig_mask_end()` on a normal return; an EINTR
return puts the old mask back through `SIGTAKE_EINTR`. Used by `rt_sigsuspend` and
`ppoll`; the files area's `pselect6` and the linux-only area's `epoll_pwait` switch to them
when they merge.

### 3.5 The alternate stack

The kernel keeps `ss_sp`, `ss_size` and `SS_AUTODISARM`, validates as Linux (EINVAL for
unknown flags, ENOMEM under `MINSIGSTKSZ`), inherits on fork, drops on exec. Only the
program knows its stack pointer, so the switch is in the libc: a handler with
`SA_ONSTACK` gets the C stack (wasm's `__stack_pointer`) on the alternate stack, through a
few lines of inline assembly in `call_on_stack`. The engine's own call stack (wasm locals,
return addresses) cannot move; it is not in memory. The libc answers `SS_ONSTACK` and EPERM
from its own state. Tested at -O0, -O1, -O2, -Os, -O3 (57 of 57 each, with the kernel and
libc built at that level).

**Known difference:** a raw `sigaltstack` system call made inside such a handler reports
flags 0 where Linux reports `SS_ONSTACK` (the conformance run of 2026-12-01 found it). The
kernel does not know the program switched. Options, for an owner:

| Option | How | Cost |
|---|---|---|
| A. Keep the difference | the libc wrapper answers correctly; only raw calls differ | none; `lx` guests are unaffected (`lx` emulates sigaltstack itself) |
| B. The kernel infers it | `sigtake`, when it returns a handler with SA_ONSTACK and the stack is enabled and not in use, marks "on stack"; the `restore` of that handler clears it | one byte and a branch in `sigtake`; wrong if a program runs handlers without the libc |
| C. The libc tells the kernel | a flag in `sigtake` (`SIGTAKE_ONSTACK`) when it switches, cleared with the restore | one more flag in a private interface |

## 4. Measurements

Every number in this section can be rerun with the steps below. The raw output of every
run quoted here is in Appendix A. What was checked again on 2026-12-04, and what was
corrected, is in section 4.6.

### 4.1 Machine and tools

| | |
|---|---|
| CPU | Intel Core i7-8665U @ 1.90 GHz, 4 cores, 8 threads (`nproc` 8) |
| Memory | 15 GiB |
| OS | CachyOS, Linux 7.2.8-2-cachyos |
| Compiler, linker | clang 23.1.1, LLD 23.1.1 (packages installed 2026-10-02, not changed since, per `/var/log/pacman.log`) |
| Engine | Node v26.10.0 (V8 14.6.202.34-node.34; package installed 2026-10-02, not changed since) |
| Browser | none: every number here ran under Node (`tools/run.mjs`) |
| Other load | 1-minute load average printed before every run (Appendix A); 2026-12-01: seven other agent sessions building and testing on the same machine |

This is not the laptop of `docs/PERFORMANCE.md` (that file names an i5-8250U).

### 4.2 The baseline ("main")

- Commit: `b46a945a24d40b1f022513879354021abcf15647` ("tests: fix three stale
  expectations (#53)"). `main` pointed there from 2026-11-30 19:57 UTC until after the
  runs (`git reflog show main` shows no later move). It is also the parent of this branch's
  commit `b4f720a`, so the A/B compares exactly the branch's change.
- How it was obtained, 2026-12-01 02:07 UTC: an export of the commit, not a worktree and
  not a copy of a working tree, into this session's scratchpad (temporary, deleted since by
  a reboot):

  ```sh
  S=<scratchpad>
  mkdir -p $S/base-src
  cd /home/slayer/Documents/ucdotos && git archive main | tar -x -C $S/base-src
  ```
- What was added: `main` has no `sigbench`. The branch's `bin/sigbench/sigbench.c` and
  `bin/sigbench/CFLAGS` (`-matomics`) were copied into `$S/base-src/bin/sigbench/`. The
  file was the same as in `b4f720a` (last changed 2026-12-01 01:30, before the copy).
- What was patched: one change, so that `sigbench.c` compiles against `main`'s
  `signal.h`, which has no `si_value`. The benchmarks that need the new calls were already
  inside `#ifdef SYS_rt_sigtimedwait`, so on `main` they are left out. No kernel, libc or
  tool file was patched. Nothing was disabled.

  ```diff
  --- bin/sigbench/sigbench.c (b4f720a)
  +++ bin/sigbench/sigbench.c (baseline)
  @@ -93,7 +93,9 @@
   /* ---- part 2: signals ---- */
   static volatile int hits;
   static void on_sig(int s) { (void)s; hits++; }
  +#ifdef SYS_rt_sigtimedwait
   static void on_info(int s, siginfo_t *si, void *c) { (void)s; (void)c; hits += si->si_value.sival_int; }
  +#endif
   BATCH static int s_getppid(long n) { for (long i = 0; i < n; i++) sink += getppid(); return 0; }
  ```
- Build: `cd $S/base-src && make B=$S/build-base PROGS="sigbench sysbench" -j8`. The
  kernel, the libc and the two programs are built from `main`'s sources; nothing else is in
  the image.
- The branch side: `make B=build-signals -j8` in the worktree, all programs.

### 4.3 How the before and after numbers were run

- `sigbench`: each benchmark is a `noinline` function, run in batches of at least 20 ms;
  the best of 16 batches is reported (first column), the first batch is printed as "cold".
- `sysbench` (from `main`, unchanged): batches of at least 1 ms and 200 clock steps; the
  number reported is the "best batch" column of the `getppid` row (the first number).
- Four rounds, alternating main and branch in each round. The exact command (2026-12-01
  02:13 UTC):

  ```sh
  S=<scratchpad>; W=/home/slayer/Documents/ucdotos-wt/signals
  for i in 1 2 3 4; do
    echo "== main $(uptime | sed 's/.*average: //')"
    (cd $S/base-src && timeout 200 node tools/run.mjs --build=../build-base --init=/bin/sigbench 2>&1 | grep -E "  getppid|kill\(self\)"
     timeout 200 node tools/run.mjs --build=../build-base --init=/bin/sysbench 2>&1 | grep -E "^ *getppid" | head -1)
    echo "== branch $(uptime | sed 's/.*average: //')"
    (cd $W && timeout 200 node tools/run.mjs --build=build-signals --init=/bin/sigbench 2>&1 | grep -E "  getppid|kill\(self\)"
     timeout 200 node tools/run.mjs --build=build-signals --init=/bin/sysbench 2>&1 | grep -E "^ *getppid" | head -1)
  done
  ```

  The baseline runs from `$S/base-src` so that its own `tools/run.mjs` and a relative
  `--build` are used (an absolute `--build` path is joined to the current directory by
  `run.mjs`; a first attempt failed that way and gave no baseline numbers).
- What a range means: the lowest and the highest of the four rounds' best batches.
- PERFORMANCE.md asks for at least 10 alternating runs each; these are 4. The spread
  between rounds is given instead of a median.

### 4.4 Before and after, on the delivery path

2026-12-01, load 2.5 to 3.5 (1-minute average, 2.47 to 3.47). The branch side was the
working tree at 02:13 UTC; section 4.6 says how it differs from the commit and gives a
rerun on the commit itself.

| | main | this branch |
|---|---|---|
| `kill(self)` + handler run | 556 to 766 ns | 284 to 399 ns |
| `kill(self)` of a blocked signal | 124 to 160 ns | 75 to 102 ns |
| `getppid` (sigbench) | 8.8 to 12.0 ns | 7.2 to 9.2 ns |
| `getppid` (sysbench) | 8.1 to 11.0 ns | 8.2 to 11.0 ns |

Rerun 2026-12-04, same steps, the baseline exported again from `b46a945` with the same
patch (`$S/base2-src`, `$S/build-base2`), the branch at commit `b4f720a` with a clean tree;
load 1.3 to 3.5:

| | main (`b46a945`) | this branch (`b4f720a`) |
|---|---|---|
| `kill(self)` + handler run | 533 to 709 ns | 298 to 401 ns |
| `kill(self)` of a blocked signal | 123 to 169 ns | 81 to 102 ns |
| `getppid` (sigbench) | 9.1 to 11.1 ns | 8.1 to 11.1 ns |
| `getppid` (sysbench) | 8.1 to 16.5 ns (16.5 in one round) | 8.5 to 10.6 ns |

The cheap path is unchanged within the noise (`syscall_pid` is untouched; the new cases are
in `syscall_slow` and `sys_signal_call`). The handler run costs about half: one call fewer
per handler, and `deliverable()` no longer scans the 64 dispositions when nothing is
pending (the scan ran on every blocking call too).

### 4.5 New calls

This branch only (the calls do not exist on `main`). `sigbench`, 2026-12-01, four runs:
one at 01:19 UTC (load 2.2) and three at 01:30 UTC (load 3.0, 3.2, 5.7), on the working
tree of that time. `sigqueue(self)` + SA_SIGINFO handler 404 to 561 ns; `sigqueue(self)`
while blocked + `sigtimedwait` takes it 218 to 290 ns; `sigtimedwait` with a zero timeout
and nothing pending 81 to 114 ns. Between two processes (the three runs at 01:30 only, see
4.6), a round trip `sigqueue` + `sigwaitinfo` took 1.60 to 2.08 ms against 1.08 to 1.49 ms
for a 1-byte pipe round trip (all four runs): both are dominated by the host's wake-up of
the other process (a turn of the event loop), not by the signal code.

### 4.6 Checked again on 2026-12-04, and corrected

Every number of sections 4 and 5.2 was compared with the raw output kept in this
session's transcript (the scratchpad logs `ab.txt` and the baseline tree were deleted by a
reboot; the transcript holds the same output, quoted in Appendix A).

- Before and after table (4.4, first table): all 16 ranges match the raw output. The load
  range matches.
- Corrected: "the laptop of PERFORMANCE.md". The runs were on the machine of 4.1, not the
  i5-8250U that file names.
- Corrected: "Method of PERFORMANCE.md section 4". That section is about starting a
  process. The method is `sigbench`'s own (4.3).
- Corrected: new calls, "load 2 to 3". The four runs had loads 2.2, 3.0, 3.2 and 5.7.
- Corrected: new calls, round trip "1.43 to 2.08 ms". 1.43 ms came from the 01:19 run,
  made before a start race in the ping-pong was fixed (the child could send before the
  parent waited). The three runs after the fix give 1.60 to 2.08 ms. The pipe numbers do
  not depend on that fix and stay 1.08 to 1.49 ms.
- Corrected: section 5.2, "three runs, load 1.8 to 5.7". The numbers come from four runs
  (01:20 UTC, load 1.8, and the three at 01:30). All its ranges match those four runs.
- Not a number, but said here: the 2026-12-01 branch numbers were measured on the working
  tree at 02:13 UTC. Changes made after that and before the commit: `dequeue()` split in
  two (02:16), `SYS_tkill` and `SYS_gettid` added (02:21, 02:23), other areas' hooks turned
  from weak references into function pointers (02:23, 02:24). That is why 4.4 has a rerun
  on the commit `b4f720a`; it agrees with the first run.
- Corrected: section 5.2, "sigbenchf 20.7 to 26.7 KiB". The measured sizes were 20,726
  and 26,691 bytes (`stat -c %s`), not KiB, and they were taken at 01:19 UTC, before later
  libc changes. At `b4f720a` the same two files are 21,056 and 56,127 bytes.
- Made exact: section 5.2, "12 to 20 us against 19 ns". The source table
  (WORKER-PROCESSES.md) gives 12.2 to 20.4 us against 18.8 to 20.8 ns for `getppid` in
  Chromium. The other numbers 5.2 quotes from that file match it.
- `sigtest fuzz` (section 7) also ran on the tree of 2026-12-01 02:10; rerun on `b4f720a`
  in section 7.

## 5. The hard part: a signal to a program that makes no system call

### 5.1 What is true today

Nothing interrupts running WebAssembly. On the one thread the machine has, a program that
computes without system calls holds the thread: no other process runs, so **no signal can
even be sent to it** (the sender cannot run), its own `ITIMER_REAL` cannot fire (the kernel
does not run), and Ctrl-C cannot be typed (the page is frozen). So "a signal into a loop"
is the same problem as preemption: it needs either the loop to give the thread back
(yield points) or the loop to run on another thread (Workers). The signal code itself is
ready for both: delivery happens at the next kernel entry, whatever causes it.

`lx` guests are already covered: the engine returns to its main loop every 4,000 guest
instructions (`lx_budget`), where it delivers guest signals; what `lx` itself needs is to
enter the UC.OS kernel at that point now and then.

### 5.2 Options

Numbers are this branch's `sigbench` under Node (four runs on 2026-12-01: 01:20 UTC at
load 1.8, three at 01:30 UTC at load 3.0, 3.2 and 5.7; raw output in Appendix A; per loop
iteration, the loop is an LCG step of about 0.5 ns, the worst case for an added check), and
where marked, `docs/WORKER-PROCESSES.md` (measured by another agent, 2026-11, load 3.5 to
7.5).

| | A. Accept the limit (now) | B. Yield points at build time | C. A Worker per process | D. A stack transform |
|---|---|---|---|---|
| How | nothing | a pass adds a check at every loop back edge (and function entry); the slow path enters the kernel, which handles the slice and runs handlers there, on the same stack (JSPI parks if needed) | the program runs off the page thread; the kernel can run while it loops; fatal signals by `worker.terminate()`; handlers need the program to look at a pending word | rewrite the code so a stack can be unwound and resumed at chosen points (as `tools/wasmfork.c` does for fork) |
| Signals reach a loop | no | yes, at the next back edge | fatal ones at once; handlers only at back edges with a check, or at the next system call | not by itself: it still needs points to unwind at, so it is B plus a way to suspend without JSPI |
| Cost per loop iteration | 0 (0.47 to 0.68 ns) | counter in a wasm global: 1.17 to 1.67 ns; counter in a local: 0.96 to 1.45 ns; with a kernel entry every 4,096: 1.81 to 2.81 ns. Real programs (WORKER-PROCESSES.md, C): bc +76 to +79%, sort +58%, grep +26% | none without checks; with an atomic load of a pending word: 1.20 to 1.82 ns (plain load 1.28 to 1.80) | the fork transform left these loops unchanged (they cannot reach fork); a transform of every function was not measured |
| Cost on the cheap system call path | none | none | a system call from a Worker: 12.2 to 20.4 us against 18.8 to 20.8 ns on the page thread (`getppid`, Chromium; WORKER-PROCESSES.md, A) | none measured |
| Other costs | the tab freezes in a pure loop | a second build of every program and the libc; code size bc 44 to 51 KiB; loops with slow iterations are checked by count, not time | 2.8 to 4 MiB of memory per process, process start 14 to 36 ms, shared memory needs COOP/COEP headers on the site; thread stop in Chromium about 2 s after terminate | the transform refuses SIMD, atomics and tail calls; code size grows (`sigbench` against `sigbenchf`, the same code with the transform: 20,726 to 26,691 bytes on 2026-12-01 01:19 UTC; 21,056 to 56,127 bytes at commit `b4f720a`, why it grew was not looked into) |
| Depends on | | a build tool (none exists in the tree; the study used a script around `clang -S`) | the Worker decision (DECISIONS.md section 3) and the threads area's model | the browser floor decision (it matters only without JSPI) |

Variants worth naming: B only for programs that opt in (a file like `USE_FORK`), or only
in long-running tools; C only for processes that compute, with B elsewhere.

No recommendation here (CLAUDE.md rule 1). The choice is open, and close to the Worker
decision already waiting in DECISIONS.md section 3.

## 6. Signals and threads (for each candidate model)

Today the mask and pending set are per process; there is one thread. What changes with
threads (the threads area's models, `docs/syscalls/threads.md` on its branch):

| | G: green threads in one instance | W/H/A: threads in Workers |
|---|---|---|
| Mask | per thread, in the kernel's task record (the threads area reserved `u64 blocked`) | the same |
| Thread-directed (tgkill, tkill, faults) | pending on that task (`u64 pending` reserved) | the same, then wake that task |
| Process-directed (kill, sigqueue) | pending on the process; taken by the first task that does not block it, as Linux | the same; the kernel sets that task's park word (value 2, "call sigtake") and notifies it |
| Where handlers run | in the task that takes the signal, at its next kernel entry | the same; a task asleep in `memory.atomic.wait` wakes through its park word, calls `sigtake`, and decides EINTR or restart itself |
| sigtake | knows the current task | needs the task: the trampoline adds it, as it adds the pid |
| Lost wake-ups | none (one thread runs at a time) | none with park words (the threads area's prototype lost 0 of 2,000; a naive notify lost 117 to 361) |

The per-delivery state of section 3.3 (interrupted, deadline, time left) already lives in
the libc's locals, so it is per thread by construction.

## 7. Tests

- `bin/sigtest.c`, in `make test` (`tools/test.sh`): 65 checks, 0 failed. Layout of
  siginfo_t and stack_t; queueing, order and siginfo; standard signals not queued; handler
  order; per-user limits, the quota coming back, one user not starving another; EPERM,
  ESRCH, EINVAL cases; sigtimedwait and sigwaitinfo (timeout, another process, a signal with
  a handler taken by the call, EINTR from another handler); blocked SIGCHLD with the
  default action; blocked ignored signals; real-time default action; the long-handler EINTR
  case (with and without system calls in the handler); nanosleep and ppoll not restarted;
  ppoll's mask and time left; a restarted timed read keeping its own deadline; sigaltstack
  (switching, SS_ONSTACK, EPERM, SS_AUTODISARM, SS_DISABLE, exec).
- `sigtest fuzz SEED CALLS [WORKERS]`: workers make random signal calls (valid, odd and
  invalid arguments) at themselves, each other and the supervisor's group; the supervisor
  checks the kernel heap and the real-time quota after the run and reports stuck workers.
  2026-12-01 02:10 UTC, working tree of that time: seeds 21, 22, 24, 31, 32, 33, 200,000
  calls each with 6 workers (at least 208,000 system calls seen each): heap difference 0,
  quota whole, nothing stuck. Seeds 41 and 42 at 02:18 UTC: the same. Earlier runs of
  seeds 21, 22 and 24 (02:08 UTC) had one stuck worker each and a 393,792-byte heap
  difference in one run; those were bugs of the fuzzer, fixed before the 02:10 run: its
  "bad pointer" could be 0, which gave `rt_sigtimedwait` a NULL timeout (wait for ever,
  call kind 3 in the watchdog's report), and its report pipes were left open at the end
  (their buffers counted as kernel heap).
  2026-12-04, commit `b4f720a`, load 2.3 to 3.1: seeds 21, 22, 24, 31, 32, 33 again, 200,000
  calls, 6 workers (`node tools/run.mjs --build=build-signals --init=/bin/sigtest
  --args="fuzz SEED 200000 6"`): all PASS, heap difference 0, quota 1024 of 1024, 0 stuck,
  at least 210,420 system calls seen each.
- `kfuzz regress`: 7 seeds, PASS, on this branch (2026-12-01, and again on `b4f720a`
  2026-12-04).

## 8. Not tested

- Sending to another uid with permission enforcement (EPERM paths of `rt_sigqueueinfo`).
- `rt_sigtimedwait` while the process is stopped and continued.
- More than 64 distinct uids holding queued entries at once (EAGAIN by design).
- Chromium and Firefox: everything above ran under Node only.
- The real desktop with this branch (no screenshot run).

## 9. WASM-first review

Asked by the owners on 2026-12-04: the kernel and its system calls are meant to be built
for WebAssembly from the start. This section lists every part of this branch that carries
a Linux mechanism over without adapting it to wasm, or adapts it only partly. Facts only,
no recommendation, nothing fixed. Line numbers are at commit `b4f720a`. "Not measured"
means no number exists; none was guessed.

At the end (9.8) are the parts that were checked and are already built for wasm, so the
list can be read as complete for this branch.

### 9.1 Delivery to another process goes through a refused call and a host round trip

- **What.** When a signal with a handler is sent to a process, the kernel "kicks" it
  (`kernel/signal.c:174`, `sig_kick`). At its next system call the kernel refuses the call
  with `-ERESTARTSYS` and "do not wait" (`kernel/signal.c:250-276`, `sig_kicked`;
  `kernel/syscall.c:343-372`). The libc wrapper then calls the host's `block()`
  (`libc/src/syswait.c:10-13`), which is a JSPI `WebAssembly.Suspending` import
  (`boot/host.mjs:328-345`). It returns at once for "do not wait", but it is an `async`
  function: it returns a promise, so the engine suspends the program's stack and resumes it
  in a microtask. On the way it calls four kernel exports from JavaScript
  (`proc_account`, `block_timeout`, `set_current`, `proc_resumed`). Then the libc calls
  `sigtake` at least twice and makes the refused call again.
- **Why it does not fit wasm.** It is Linux's "restart the system call" idiom used as the
  delivery path. Linux delivers on the way back to user mode at no extra cost. Here a
  delivery costs a refused kernel entry, a stack suspension through JavaScript and a
  second attempt at the call, although nothing has to wait.
- **Cost.** Not measured. `sigbench`'s handler benchmarks send to the process itself,
  which takes the libc's direct path (9.2), not this one.
- **A wasm-first version.** The kernel's answer to the kicked call says "signal" with a
  value the wrapper tells apart from "wait", so the libc runs `deliver()` without calling
  the host. The JSPI import is reached only when the process really has to wait.

### 9.2 "Deliver before kill returns" costs an extra kernel entry

- **What.** POSIX wants a signal a process sends to itself delivered before `kill`
  returns. Once a handler is installed, the libc calls `deliver()` after every `kill`,
  `sigprocmask` and `sigqueue` (`libc/src/signal.c:118`, `:135`, `:198`). `deliver()`
  starts with `sigtake(SIGTAKE_FIRST)` even when nothing is pending. A handler run costs
  `kill` + `sigtake` (takes it) + `sigtake` (restores the mask, finds nothing): three
  kernel entries, where Linux needs two (`kill` and `rt_sigreturn`).
- **Why it does not fit wasm.** It is a poll. Linux checks pending signals on every return
  to user mode for free. Here the check is an extra wasm-to-wasm call into the kernel's slow
  path.
- **Cost.** Included in "`kill(self)` of a blocked signal", 75 to 102 ns (4.4), which is a
  `kill` plus one `sigtake` that finds nothing. The `sigtake` alone was not measured. For
  scale: `getppid`, the cheapest entry, is 7 to 11 ns.
- **A wasm-first version.** The kernel tells the caller in the same return whether a
  handler is due, for example in a bit of the return value of these three calls, or in a
  word of program memory the kernel writes through the copy shim. The libc then calls
  `sigtake` only when that says so.

### 9.3 siginfo_t and ucontext_t in Linux's native layout

- **What.** Every `SA_SIGINFO` delivery builds Linux's 128-byte `siginfo_t` and a
  `ucontext_t` on the C stack, both cleared with `memset` (`libc/src/signal.c:55-66`;
  layouts in `libc/include/signal.h:112-124`). `rt_sigtimedwait` copies 128 bytes to the
  program (`kernel/signal.c:553-556`). `mcontext_t` is 16 bytes of zeros: a wasm program
  has no register state to show. `uc_link` is never used. `si_addr` is never filled: no
  fault becomes a catchable signal (9.5). Inside, the kernel keeps 16 bytes a signal
  (`struct ksig`, `kernel/kernel.h:260`), and `rt_sigqueueinfo` reads only 24 bytes
  (`kernel/signal.c:582`).
- **Why it does not fit wasm.** The layout exists for Linux's machine ABI, where the
  kernel writes a frame onto the user stack and `sigreturn` reads registers back. None of
  that happens here. POSIX does not fix the size of `siginfo_t`; Linux does.
- **Cost.** Not isolated. It is part of "`sigqueue(self)` + SA_SIGINFO handler", 404 to
  561 ns, against 284 to 399 ns for a handler without siginfo; the two paths also differ
  in the sending call.
- **A wasm-first version.** A `siginfo_t` sized to what is filled (signo, code, errno and
  the three words: 24 bytes), and a `ucontext_t` with only `uc_sigmask` and `uc_stack`.
  It is a source-compatible change for programs that use the field names. It breaks code
  that depends on the 128-byte size, and the layout checks in `sigtest`. `lx` guests are
  not affected: `lx` builds the guest's own Linux structures.

### 9.4 sigaltstack

- **What.** The kernel stores the alternate stack (`kernel/signal.c:597-613`,
  `kernel/kernel.h:264`, `struct k_stack` in `abi/abi.h:736`). The libc moves the C stack
  pointer onto it for `SA_ONSTACK` handlers with inline assembly on the `__stack_pointer`
  global (`libc/src/signal.c:15-35`, `:67-75`).
- **Why it does not fit wasm.**
  - On Linux its main use is to handle SIGSEGV from a stack overflow. That cannot happen
    here. Programs are linked with `--stack-first` (`Makefile:17`), so a C stack overflow
    goes below address 0 and traps. The engine's own call stack overflows as a trap too.
    The host turns every trap into death by signal 11 with no handler
    (`boot/host.mjs:390`, `kernel/proc.c:217`).
  - Only the C stack (locals whose address is taken, arrays) moves. The engine's call
    stack (wasm locals, return addresses) is not in memory and stays where it is.
  - The alternate stack is ordinary linear memory with nothing below it to trap. A handler
    that overflows it writes over whatever lies below, silently. Linux has a guard page
    there; the main stack here has the trap at address 0.
  - `call_on_stack` depends on the global being named `__stack_pointer`, which is LLVM's
    convention, not part of WebAssembly.
  - A raw `sigaltstack` call inside such a handler does not report `SS_ONSTACK`
    (section 3.5, open for the owners).
- **Cost.** 12 bytes in `struct proc`; in the libc, 16 bytes of state, one test per
  delivery and `call_on_stack`. Time not measured.
- **A wasm-first version.** It can be one of these:
  - Bookkeeping only: accept and report the stack, and run handlers on the current stack.
  - The present switch, kept for programs that need the memory of their handlers'
    locals elsewhere.
  - An overflow made catchable: a check of `__stack_pointer` against a limit on function
    entry, turning an overflow into a SIGSEGV the handler can see on the alternate stack.
    That needs a compiler or binary pass; none exists in the tree.

### 9.5 Faults: the codes exist, the signals never come

- **What.** The branch added `ILL_*`, `FPE_*`, `SEGV_*`, `BUS_*`, `TRAP_*` and `POLL_*`
  (`libc/include/signal.h:162-190`). Every wasm trap is reported as signal 11 with no
  handler (`boot/host.mjs:390`, `kernel/proc.c:217`; both from `main`, not changed here).
  That covers out-of-bounds memory, `unreachable`, integer division by zero, an indirect
  call with the wrong signature and call stack overflow.
- **Why it does not fit wasm.** On Linux these are synchronous signals a handler can catch
  and sometimes recover from. A wasm trap unwinds the instance's stack: there is nothing to
  return to. The codes are there for source compatibility only.
- **Cost.** None at run time.
- **A wasm-first version.** Report the kind of trap as the exit status, for example SIGFPE
  for a division, SIGILL for `unreachable` and SIGSEGV for memory, read from the trap
  message in `boot/host.mjs`. Document that handlers for these signals never run. Catching
  them would need the program to be built with exception handling around its code, and no
  part of the tree does that.

### 9.6 Scans and searches where a mask or an index would do

- **What.**
  - `handled()` (`kernel/signal.c:22-26`) loops over the 64 dispositions to build the set
    of signals with a handler. `deliverable()` runs it whenever an unblocked signal is
    pending; it ran on every blocking call before this branch.
  - The per-user quota table `uq[NPROC]` is searched linearly on every real-time send
    (`kernel/signal.c:41-51`).
- **Why it does not fit wasm.** Neither is a Linux mechanism. They are recomputations,
  listed because the owners named polling. Linux keeps no such scan on its delivery path.
- **Cost.** Not isolated. Skipping the scan when nothing is pending is part of the
  speed-up in 4.4.
- **A wasm-first version.** A `u64` mask of handled signals in `struct proc`, updated by
  `rt_sigaction`, `exec` and `fork`. The quota counted in the receiver's credential record
  instead of a table.

### 9.7 Signals into a loop that makes no system call

- **What.** Delivery happens only at a kernel entry. A program that computes without
  system calls never sees a signal, and while it runs, nothing else on the thread runs.
- **Why it does not fit wasm.** Linux interrupts at any instruction. Wasm cannot. This
  branch adds nothing for it and copies no Linux mechanism. It is listed because it is the
  largest gap between POSIX signals and this kernel.
- **Cost and wasm-first versions.** Section 5, open for the owners (options A to D, with
  measurements).

### 9.8 Checked and already built for wasm

These parts were reviewed and take no Linux mechanism over:

- No signal frame on any stack. The handler is an ordinary indirect call from the libc,
  and `rt_sigreturn` is ENOSYS (section 1).
- Restart and EINTR use the existing "call again" model. A restarted call is made again
  from the start, so SA_RESTART needs no saved state. The per-delivery state lives in the
  libc's locals (3.3).
- Waiting (`rt_sigtimedwait`, `sigsuspend`, `ppoll`) parks with JSPI through `block_nr`.
  Nothing spins.
- The kick moves the system call counter so that the next call takes the out-of-line
  check. The fast path of `syscall_pid` is unchanged (4.4: `getppid` the same).
- Real-time queue entries come from the kernel heap and are charged per user. There is no
  fixed pool and nothing per process when idle (3.1).
- The per-thread design (section 6) uses park words and `memory.atomic.wait`, the wasm
  primitives, not a translation of Linux's per-task signal code.

## Appendix A. Raw output of the runs quoted in sections 4 and 5.2

Copied unchanged from the terminal output of each run (kept in the session transcript;
the scratchpad files were lost to a reboot). `load average` lines are `uptime` printed
before each part (1, 5 and 15 minutes; the decimal comma is the machine's locale). In
`sysbench` rows the first number is the best batch, the one quoted; the columns after `|`
are reference numbers `sysbench` prints for comparison and were not used.

### A.1 Before and after, 2026-12-01 02:13 UTC (section 4.4, first table)

```
== main 3,47, 3,61, 3,48
  getppid                                                   8.83 ns   cold     40.82
  kill(self) + handler run                                556.06 ns   cold   1303.42
  kill(self) of a blocked signal                          123.51 ns   cold    134.07
  getppid                      8.13 ns      101 ns     13.5x  |   110 ns     172 ns    1662 ns
== branch 2,99, 3,50, 3,45
  getppid                                                   7.55 ns   cold     37.34
  kill(self) + handler run                                284.20 ns   cold    946.13
  kill(self) of a blocked signal                           75.28 ns   cold    111.43
  getppid                      8.16 ns      101 ns     13.5x  |   110 ns     172 ns    1662 ns
== main 2,68, 3,42, 3,42
  getppid                                                  10.13 ns   cold     40.04
  kill(self) + handler run                                612.14 ns   cold   1286.41
  kill(self) of a blocked signal                          137.13 ns   cold    173.61
  getppid                      8.16 ns      112 ns     13.5x  |   110 ns     172 ns    1662 ns
== branch 2,71, 3,38, 3,41
  getppid                                                   7.18 ns   cold     41.47
  kill(self) + handler run                                292.19 ns   cold    850.42
  kill(self) of a blocked signal                           77.51 ns   cold    112.51
  getppid                      9.00 ns      116 ns     12.2x  |   110 ns     172 ns    1662 ns
== main 2,81, 3,36, 3,40
  getppid                                                   9.19 ns   cold     40.30
  kill(self) + handler run                                559.01 ns   cold   1154.02
  kill(self) of a blocked signal                          126.48 ns   cold    138.52
  getppid                      9.05 ns      114 ns     12.2x  |   110 ns     172 ns    1662 ns
== branch 2,68, 3,32, 3,39
  getppid                                                   7.50 ns   cold     42.59
  kill(self) + handler run                                287.16 ns   cold    905.55
  kill(self) of a blocked signal                           78.41 ns   cold    115.91
  getppid                      9.79 ns      117 ns     11.2x  |   110 ns     172 ns    1662 ns
== main 2,47, 3,24, 3,36
  getppid                                                  12.00 ns   cold     36.90
  kill(self) + handler run                                766.44 ns   cold   2259.70
  kill(self) of a blocked signal                          159.92 ns   cold    182.12
  getppid                      11.0 ns      153 ns    10.00x  |   110 ns     172 ns    1662 ns
== branch 2,78, 3,28, 3,37
  getppid                                                   9.23 ns   cold     52.50
  kill(self) + handler run                                399.30 ns   cold   1162.80
  kill(self) of a blocked signal                          102.39 ns   cold    152.08
  getppid                      11.0 ns      146 ns     10.0x  |   110 ns     172 ns    1662 ns
```

### A.2 Before and after, 2026-12-04 05:09 UTC, `b46a945` against `b4f720a` (section 4.4, rerun)

```
== main 1,28, 0,80, 0,52
  getppid                                                   9.06 ns   cold     36.67
  kill(self) + handler run                                533.19 ns   cold   1137.60
  kill(self) of a blocked signal                          123.23 ns   cold    128.25
  getppid                      8.13 ns     96.6 ns     13.5x  |   110 ns     172 ns    1662 ns
== branch 1,47, 0,86, 0,54
  getppid                                                   8.10 ns   cold     42.98
  kill(self) + handler run                                298.37 ns   cold    921.95
  kill(self) of a blocked signal                           80.82 ns   cold    123.29
  getppid                      8.54 ns      121 ns     12.9x  |   110 ns     172 ns    1662 ns
== main 1,59, 0,92, 0,56
  getppid                                                   9.37 ns   cold     40.40
  kill(self) + handler run                                590.31 ns   cold   1284.99
  kill(self) of a blocked signal                          127.00 ns   cold    121.59
  getppid                      8.13 ns      208 ns     13.5x  |   110 ns     172 ns    1662 ns
== branch 1,68, 0,97, 0,58
  getppid                                                   8.64 ns   cold     44.48
  kill(self) + handler run                                335.70 ns   cold    986.59
  kill(self) of a blocked signal                           88.17 ns   cold    135.16
  getppid                      10.3 ns      128 ns     10.6x  |   110 ns     172 ns    1662 ns
== main 1,88, 1,04, 0,61
  getppid                                                  10.11 ns   cold     40.00
  kill(self) + handler run                                642.26 ns   cold   1241.39
  kill(self) of a blocked signal                          136.90 ns   cold    155.02
  getppid                      16.5 ns      250 ns     6.66x  |   110 ns     172 ns    1662 ns
== branch 2,48, 1,20, 0,67
  getppid                                                  11.14 ns   cold     90.33
  kill(self) + handler run                                400.81 ns   cold   4322.33
  kill(self) of a blocked signal                          101.73 ns   cold    157.67
  getppid                      10.6 ns      164 ns     10.3x  |   110 ns     172 ns    1662 ns
== main 3,54, 1,51, 0,78
  getppid                                                  11.11 ns   cold     45.52
  kill(self) + handler run                                709.48 ns   cold   2012.01
  kill(self) of a blocked signal                          168.63 ns   cold    174.52
  getppid                      11.4 ns      177 ns     9.64x  |   110 ns     172 ns    1662 ns
== branch 3,43, 1,59, 0,82
  getppid                                                  10.29 ns   cold     50.64
  kill(self) + handler run                                369.14 ns   cold   1461.99
  kill(self) of a blocked signal                           98.27 ns   cold    150.53
  getppid                      9.46 ns      111 ns     11.6x  |   110 ns     172 ns    1662 ns
```

### A.3 sigbench and sigbenchf, 2026-12-01 01:19 UTC (sections 4.5 and 5.2)

Before the ping-pong start race was fixed. The second block is `sigbenchf`, cut by
`head -12`.

```
 01:19:19 up  1:42,  1 user,  load average: 2,21, 2,63, 2,70
sigbench: per iteration or per call; best of 16 batches of at least 20 ms
 loops (a back-edge check is what a compiler pass would add so a signal can reach a loop):
  tight loop, nothing added                                 0.51 ns   cold      1.23
  + counter in a wasm global, slow path every 65,536        1.21 ns   cold      4.45
  + counter, getppid every 4,096 iterations                 2.01 ns   cold      4.97
  + load of a pending word in memory                        1.36 ns   cold      3.21
  + atomic load of a pending word                           1.49 ns   cold      5.65
  loop calling a small function                             1.03 ns   cold      5.75
  memory-bound loop (256 KiB array)                         0.49 ns   cold      3.30
  memory-bound loop + counter                               1.17 ns   cold      3.53
 signals:
  getppid                                                   8.35 ns   cold     36.07
  kill(self) + handler run                                336.21 ns   cold    836.35
  kill(self) of a blocked signal                           55.75 ns   cold     72.01
  sigqueue(self) + SA_SIGINFO handler run                 404.05 ns   cold    698.84
  sigqueue(self), blocked, + sigtimedwait takes it        218.23 ns   cold    326.39
  sigtimedwait, zero timeout, nothing pending              80.66 ns   cold    135.52
  round trip: sigqueue + sigwaitinfo, two processes      1433.68 us   cold   8054.62
  round trip: 1-byte pipe write + read, two processes    1079.41 us   cold   5748.89
 01:19:26 up  1:42,  1 user,  load average: 2,12, 2,60, 2,69
sigbench: per iteration or per call; best of 16 batches of at least 20 ms
 loops (a back-edge check is what a compiler pass would add so a signal can reach a loop):
  tight loop, nothing added                                 0.48 ns   cold      1.14
  + counter in a wasm global, slow path every 65,536        1.17 ns   cold      4.02
  + counter, getppid every 4,096 iterations                 1.96 ns   cold      4.71
  + load of a pending word in memory                        1.37 ns   cold      4.04
  loop calling a small function                             0.99 ns   cold      6.30
  memory-bound loop (256 KiB array)                         0.45 ns   cold      1.59
  memory-bound loop + counter                               1.44 ns   cold      3.30
 signals:
  getppid                                                   8.78 ns   cold     42.85
  kill(self) + handler run                                387.96 ns   cold   1349.22
```

### A.4 sigbench loops, 2026-12-01 01:20 UTC (section 5.2)

The command went over its 600 s limit after the loop rows and was moved to the
background; only these rows were captured.

```
load average: 1,77, 2,44, 2,63
  tight loop, nothing added                                 0.47 ns   cold      1.14
  + counter in a wasm global, slow path every 65,536        1.17 ns   cold      3.91
  + counter, getppid every 4,096 iterations                 1.81 ns   cold      4.55
  + counter, getppid every 65,536 iterations                1.81 ns   cold      4.22
  + counter in a local, slow path every 65,536              0.96 ns   cold      3.73
  + load of a pending word in memory                        1.32 ns   cold      2.88
  + atomic load of a pending word                           1.20 ns   cold      3.01
```

### A.5 sigbench, three runs, 2026-12-01 01:30 UTC, after the start race fix (sections 4.5 and 5.2)

```
load average: 2,97, 2,17, 2,31
  tight loop, nothing added                                 0.68 ns   cold      1.84
  + counter in a wasm global, slow path every 65,536        1.64 ns   cold      5.46
  + counter, getppid every 4,096 iterations                 2.81 ns   cold      6.67
  + counter, getppid every 65,536 iterations                2.55 ns   cold      6.28
  + counter in a local, slow path every 65,536              1.35 ns   cold      4.30
  + load of a pending word in memory                        1.68 ns   cold      3.73
  + atomic load of a pending word                           1.78 ns   cold      4.08
  loop calling a small function                             1.35 ns   cold      6.86
  memory-bound loop (256 KiB array)                         0.62 ns   cold      1.93
  memory-bound loop + counter                               1.63 ns   cold      4.04
  getppid                                                  12.39 ns   cold     46.00
  kill(self) + handler run                                517.47 ns   cold   1170.79
  kill(self) of a blocked signal                           69.08 ns   cold     83.96
  sigqueue(self) + SA_SIGINFO handler run                 560.74 ns   cold   1033.46
  sigqueue(self), blocked, + sigtimedwait takes it        290.03 ns   cold    427.04
  sigtimedwait, zero timeout, nothing pending             113.69 ns   cold    175.29
  round trip: sigqueue + sigwaitinfo, two processes      2083.78 us   cold   7996.81
  round trip: 1-byte pipe write + read, two processes    1487.61 us   cold   6793.84
load average: 3,20, 2,59, 2,45
  tight loop, nothing added                                 0.47 ns   cold      1.14
  + counter in a wasm global, slow path every 65,536        1.17 ns   cold      4.22
  + counter, getppid every 4,096 iterations                 2.08 ns   cold      4.90
  + counter, getppid every 65,536 iterations                1.89 ns   cold      4.84
  + counter in a local, slow path every 65,536              0.96 ns   cold      3.71
  + load of a pending word in memory                        1.28 ns   cold      2.73
  + atomic load of a pending word                           1.42 ns   cold      3.23
  loop calling a small function                             0.97 ns   cold      6.06
  memory-bound loop (256 KiB array)                         0.44 ns   cold      1.86
  memory-bound loop + counter                               1.31 ns   cold      3.38
  getppid                                                   8.69 ns   cold     36.02
  kill(self) + handler run                                390.05 ns   cold    989.31
  kill(self) of a blocked signal                           58.97 ns   cold     74.79
  sigqueue(self) + SA_SIGINFO handler run                 501.10 ns   cold    852.37
  sigqueue(self), blocked, + sigtimedwait takes it        252.98 ns   cold    373.78
  sigtimedwait, zero timeout, nothing pending              91.87 ns   cold    150.82
  round trip: sigqueue + sigwaitinfo, two processes      1643.25 us   cold   6760.52
  round trip: 1-byte pipe write + read, two processes    1177.62 us   cold   5868.66
load average: 5,72, 3,40, 2,74
  tight loop, nothing added                                 0.62 ns   cold      1.50
  + counter in a wasm global, slow path every 65,536        1.67 ns   cold      9.56
  + counter, getppid every 4,096 iterations                 2.64 ns   cold      6.57
  + counter, getppid every 65,536 iterations                2.55 ns   cold      6.10
  + counter in a local, slow path every 65,536              1.45 ns   cold      4.80
  + load of a pending word in memory                        1.80 ns   cold      5.16
  + atomic load of a pending word                           1.82 ns   cold      3.91
  loop calling a small function                             1.32 ns   cold      7.36
  memory-bound loop (256 KiB array)                         0.58 ns   cold      1.91
  memory-bound loop + counter                               1.58 ns   cold      3.98
  getppid                                                  10.83 ns   cold     49.22
  kill(self) + handler run                                420.85 ns   cold   1064.19
  kill(self) of a blocked signal                           65.17 ns   cold     74.97
  sigqueue(self) + SA_SIGINFO handler run                 493.13 ns   cold    974.25
  sigqueue(self), blocked, + sigtimedwait takes it        253.03 ns   cold    345.86
  sigtimedwait, zero timeout, nothing pending              87.91 ns   cold    162.08
  round trip: sigqueue + sigwaitinfo, two processes      1601.60 us   cold   6135.72
  round trip: 1-byte pipe write + read, two processes    1227.26 us   cold   6630.00
```
