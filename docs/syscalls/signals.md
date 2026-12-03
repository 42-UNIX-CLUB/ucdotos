# Signals: system calls, design, measurements, open options

Area file for the signals work (branch `feat/syscalls-signals`, 2026-12-01). It lists
every signal call, what it does on UC.OS, how it is built, what it costs, how it is tested,
and the choices that are for the owners. Code: `kernel/signal.c`, `libc/src/signal.c`,
`libc/src/syswait.c`, `libc/include/signal.h`, `abi/abi.h` (the signals block at the end).
Tests: `bin/sigtest.c`. Benchmark: `bin/sigbench/` and `bin/sigbenchf/`.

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

Machine: the laptop of PERFORMANCE.md, Node 26, under load from seven other sessions
(load average given each time). Method of PERFORMANCE.md section 4 (noinline loops,
batches of at least 20 ms, best of 16; cold first batch shown in `sigbench`).

**Before and after, on the delivery path** (`main` against this branch, four alternating
rounds, load 2.5 to 3.5):

| | main | this branch |
|---|---|---|
| `kill(self)` + handler run | 556 to 766 ns | 284 to 399 ns |
| `kill(self)` of a blocked signal | 124 to 160 ns | 75 to 102 ns |
| `getppid` (sigbench) | 8.8 to 12.0 ns | 7.2 to 9.2 ns |
| `getppid` (sysbench) | 8.1 to 11.0 ns | 8.2 to 11.0 ns |

The cheap path is unchanged within the noise (`syscall_pid` is untouched; the new cases are
in `syscall_slow` and `sys_signal_call`). The handler run costs about half: one call fewer
per handler, and `deliverable()` no longer scans the 64 dispositions when nothing is
pending (the scan ran on every blocking call too).

**New calls** (this branch, load 2 to 3): `sigqueue(self)` + SA_SIGINFO handler 404 to
561 ns; `sigqueue(self)` while blocked + `sigtimedwait` takes it 218 to 290 ns;
`sigtimedwait` with a zero timeout and nothing pending 81 to 114 ns. Between two processes,
a round trip `sigqueue` + `sigwaitinfo` took 1.43 to 2.08 ms against 1.08 to 1.49 ms for a
1-byte pipe round trip: both are dominated by the host's wake-up of the other process (a
turn of the event loop), not by the signal code.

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

Numbers are this branch's `sigbench` under Node (three runs, load 1.8 to 5.7; per loop
iteration, the loop is an LCG step of about 0.5 ns, the worst case for an added check), and
where marked, `docs/WORKER-PROCESSES.md` (measured by another agent, 2026-11, load 3.5 to
7.5).

| | A. Accept the limit (now) | B. Yield points at build time | C. A Worker per process | D. A stack transform |
|---|---|---|---|---|
| How | nothing | a pass adds a check at every loop back edge (and function entry); the slow path enters the kernel, which handles the slice and runs handlers there, on the same stack (JSPI parks if needed) | the program runs off the page thread; the kernel can run while it loops; fatal signals by `worker.terminate()`; handlers need the program to look at a pending word | rewrite the code so a stack can be unwound and resumed at chosen points (as `tools/wasmfork.c` does for fork) |
| Signals reach a loop | no | yes, at the next back edge | fatal ones at once; handlers only at back edges with a check, or at the next system call | not by itself: it still needs points to unwind at, so it is B plus a way to suspend without JSPI |
| Cost per loop iteration | 0 (0.47 to 0.68 ns) | counter in a wasm global: 1.17 to 1.67 ns; counter in a local: 0.96 to 1.45 ns; with a kernel entry every 4,096: 1.81 to 2.81 ns. Real programs (WORKER-PROCESSES.md, C): bc +76 to +79%, sort +58%, grep +26% | none without checks; with an atomic load of a pending word: 1.20 to 1.82 ns (plain load 1.28 to 1.80) | the fork transform left these loops unchanged (they cannot reach fork); a transform of every function was not measured |
| Cost on the cheap system call path | none | none | a system call from a Worker: 12 to 20 us against 19 ns on the page thread (WORKER-PROCESSES.md, A) | none measured |
| Other costs | the tab freezes in a pure loop | a second build of every program and the libc; code size bc 44 to 51 KiB; loops with slow iterations are checked by count, not time | 2.8 to 4 MiB of memory per process, process start 14 to 36 ms, shared memory needs COOP/COEP headers on the site; thread stop in Chromium about 2 s after terminate | the transform refuses SIMD, atomics and tail calls; code size grows (sigbenchf 20.7 to 26.7 KiB) |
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
  2026-12-01: seeds 21, 22, 24, 31, 32, 33, 200,000 calls each with 6 workers (at least
  208,000 system calls seen each): heap difference 0, quota whole, nothing stuck.
- `kfuzz regress`: 7 seeds, PASS, on this branch.

## 8. Not tested

- Sending to another uid with permission enforcement (EPERM paths of `rt_sigqueueinfo`).
- `rt_sigtimedwait` while the process is stopped and continued.
- More than 64 distinct uids holding queued entries at once (EAGAIN by design).
- Chromium and Firefox: everything above ran under Node only.
- The real desktop with this branch (no screenshot run).
