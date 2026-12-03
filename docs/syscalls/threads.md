# Threads and synchronisation: study, measurements, options

Area of the syscall parity work started on 2026-12-01 (one of eight areas). This file covers
clone with CLONE_VM, futex, set_tid_address, set_robust_list, get_robust_list, gettid, tkill,
the pthread and C11 threads layer of the libc, and setjmp/longjmp. Written on branch
`feat/syscalls-threads`. **No thread model is integrated.** The one tree change is `gettid` with
single-thread semantics (section 1); nothing in `boot/` changed. The thread model is an owner decision (the Worker question in
DECISIONS.md section 3, and decision 5's "CPU-heavy programs may run in their own Worker").
This file gives the options with numbers and stops there, as CLAUDE.md rule 1 asks.

## 0. The choices, on one page

No recommendation. Figures are Chromium 153 unless marked (F = Firefox 157); the details,
loads and caveats are in the sections named. "Headers" means COOP and COEP on the site
(two lines in our Caddy; the router's fetches still work, 4.7). Every option fits the page's
current browser floor (JSPI: Chrome 137, Firefox 153, Safari 27; Safari untested).

| Choice | Options | Key numbers | Needs |
|---|---|---|---|
| **Thread model** (3) | **G** green threads (JSPI stacks, one core) | create 6.6 to 7.7 us (F 330 to 399 us); hand-off 0.86 us (F 5.4 us); 6.3 KiB per thread (F 30.7 KiB); lock 1 ns | nothing new; a spin-wait without a system call hangs the process |
| | **W** a Worker per thread | Worker start 6.9 to 11.7 ms (F 8.8 to 28); hand-off 4.0 to 5.2 us; 2.3 MiB per thread (F 1.1); contended lock 91 to 99 ns, truly parallel; Worker system call 12 to 20 us | headers; a shared-memory build of the libc and threaded programs |
| | **H** first thread on the page thread, others in Workers | real hand-off through a stand-in kernel 8.7 to 9.4 us (F 13.7 to 16.5), 1.6 to 1.9 us with spinning (load 3.4) | headers; shared-memory build; the guard of 5.0 |
| | **A** one shared-memory binary: G without headers, W or H with | the costs of the mode in use; lock 12 to 16 ns in both modes | the guard of 5.0; both modes tested |
| | **S** kernel on several cores | not measured | headers; a kernel with locks |
| **Futex waiters** (5.5; W, H, A) | **Q1** kernel queues only | 13.3 to 14.8 us per hand-off between Workers (F 14.9 to 16.2), 2.6 to 3.4 us spinning (load 3.4) | no lost wake by construction |
| | **Q2** user-space waits with park words | 3.8 to 7.7 us per hand-off (without the bucket lock); 0 lost in the stress runs, naive Q2 lost 117 to 361 of 2,000 | a futex table in user memory |
| | **Q3** both | not measured | a way to reach both kinds of waiter; lost-wake risk |
| **Which task made a call** (5.2; G) | **a** mutable tid global in the trampoline; **b** "running task" set by the host | no cost above about 0.5 ns for either (load 2.5, alternating test); real `sysbench` too noisy to add anything | |
| **Thread-local storage** (5.10) | **T1** shared-memory link; **T2** unshared link plus a post-link step; **T3** no `_Thread_local` in programs | T1: atomic locks 12 to 16 ns; T2: two links per program; T3: wrong for recompiled software | T2: a build tool |
| **setjmp/longjmp** (6) | **E** wasm exceptions; **T** own stack transform; **N** none | E: setjmp about 1 ns, longjmp 0.76 us (F 0.19 us) | E: `wasmfork` must learn `exnref` |
| **Headers** (4.7) | add COOP and COEP (`require-corp` or `credentialless`), or not | no change for CORS-mode fetches | needed by W, H, S and A's Worker mode |
| **PI futexes** (5.4) | ownership-only versions, or ENOSYS | | |
| **Process table** (5.1) | with the processes area: threads use pid slots; 64 today | | |

Contents: 0 the choices on one page, 1 status of every call, 2 what was built, 3 the thread models, 4 measurements,
5 the interface other areas can rely on, 6 setjmp and longjmp, 7 the distribution goal,
8 open decisions, 9 how to reproduce, 10 not verified, 11 sources.

## 1. Status of every call

| Call or interface | Status | Blocked by |
|---|---|---|
| clone, clone3 with CLONE_VM | not built | decision 1 (thread model), and the task split (section 5) |
| futex (WAIT, WAKE, REQUEUE, CMP_REQUEUE, WAKE_OP, WAIT_BITSET, WAKE_BITSET, PRIVATE flag) | not built; semantics and restart rule written (section 5) | decision 1 |
| futex PI ops (LOCK_PI, UNLOCK_PI, TRYLOCK_PI, WAIT_REQUEUE_PI) | not built; with one kernel thread priority inheritance has nothing to do except ownership bookkeeping | decision 1 |
| set_tid_address, set_robust_list, get_robust_list | not built; needs a per-thread record | task split |
| gettid (178) | **done, single-thread semantics** (2026-12-01): returns the pid, as Linux does for a process with one thread. In `syscall_slow` (`kernel/syscall.c`), not in the hot `syscall_pid`, whose compiled code is unchanged (its 148-line disassembly is identical to `main`'s); libc `gettid()` in `unistd.h`; checks in ktest (also `tgkill(pid, gettid(), 0)`) and libctest. Becomes a lookup of the calling task when a model lands. Reverse: remove the case line, the define and the wrapper. **Merge note:** `feat/syscalls-signals` adds the same define and case line (no libc wrapper) and a sigtest check through `__syscall0(SYS_gettid)`; at merge keep this branch's lines and drop that branch's define and case line (agreed with the signals area). On that branch sysparity reports gettid 1 of 1 and tkill 5 of 5, so `tkill(gettid(), 0) == 0` is verified there | |
| tkill | done on `feat/syscalls-signals` by the signals area with single-thread semantics (`sys_tgkill(tid, tid, sig)`); this area replaces that case line in `sys_signal_call` with a lookup by tid when per-task records exist | task split |
| `pthread.h` (create, join, detach, mutexes, condition variables, rwlocks, barriers, spinlocks, keys, once, attributes, cancellation) | not built; prototype pieces only (section 2) | decision 1 |
| `threads.h` (C11) | not built; a thin layer over pthread | decision 1 |
| `setjmp.h` | prototyped, works (section 6) | decision 3 |
| Thread-local storage (`_Thread_local`, `errno` per thread) | prototyped, works (section 2) | decision 2 |

Only `gettid` is mechanical within the current design (one thread per process, so it is the
pid). Every other call needs either a thread model or the split of the kernel's process
record into a thread part and a group part, which is a kernel data structure change visible
to every area, so those are not built.

## 2. What was built to find out

All of it is in `tools/thread-proto/`, separate from the default build. Built with
`sh tools/thread-proto/build.sh build-NAME` (section 9).

| File | What it does |
|---|---|
| `gt.c`, `gt-core.mjs`, `gt.mjs` | **green threads**: several JSPI stacks on one instance of one module. A stand-in kernel in JavaScript gives spawn, futex wait and wake, block and thread exit. The host saves `__stack_pointer` and `__tls_base` when a thread suspends and restores them before it resumes. Tests TLS and stack separation (the TLS block is set up by hand in the test: section 5.10 has what a real libc needs); benchmarks create plus join, a futex hand-off, an uncontended lock, memory per parked thread |
| `tlsmut.mjs` | makes the global `__tls_base` writable in a linked module (one byte in the global section) |
| `wt.c`, `wt.mjs`, `wt-worker.mjs` | **Worker threads**: one Worker per thread on one shared memory, futex as `memory.atomic.wait32` / `notify`, a futex mutex (Drepper's "mutex 2"). Benchmarks Worker start, hand-off, a contended and an uncontended mutex, memory per Worker, and the hybrid hand-off (page thread with `Atomics.waitAsync`) |
| `sjlj.c`, `sjrt.c`, `sjtag.s`, `sjlj.mjs` | **setjmp/longjmp** through WebAssembly exception handling: our own runtime (the three functions clang's lowering calls and the `__c_longjmp` tag), correctness checks, costs |
| `sjfork.c` | setjmp plus fork plus a thread-local, through `wasmfork` |
| `tls.c`, `tls2.c` | how clang 23 and wasm-ld lower a thread-local in each build mode; which TLS symbols exist without shared memory, and whether a shared-memory link gives the same layout (section 5.10) |
| `trk.c`, `trp.c`, `trbench.mjs` | the real trampoline bytes of `boot/host.mjs` with a constant pid against a mutable one (section 5.2) |
| `trk2.c`, `trbench2.mjs` | in one process, alternating: today's trampoline and kernel entry, a mutable pid global (5.2 a), one more load in the kernel (5.2 b), both |
| `h.c`, `h-worker.mjs` (and `?t=h` in the browser runner) | Q1 hand-offs through a stand-in kernel on the page thread: the H path (page-thread program parked with JSPI, a Worker reaching the kernel through a shared-memory channel) and W with every wait in the kernel (5.5) |
| `uw.c` | a wait on an unshared memory, to check that it traps (5.0) |
| `pw.c`, `pw.mjs` | Q2 with park words against naive Q2: a stress test of signals and futex wakes (5.5) |
| `serve.mjs`, `proto.html`, `proto-page.mjs` | browser runner: a static server on 8701 (with COOP and COEP), 8702 (without), 8703 (a second origin); headless Chromium or Firefox; PSS of the browser's processes read from `/proc` |

### Findings from the toolchain (clang 23.1.1, wasm-ld)

1. **A thread-local variable is a plain global unless the code is compiled with `-matomics
   -mbulk-memory`.** Without those flags, clang strips TLS: `&tval` is a constant address,
   so every thread shares it. With them, the access is `global.get __tls_base` plus an
   offset, even when the memory is not shared.
2. **wasm-ld leaves `__tls_base` immutable when the memory is not shared**, so a host cannot
   switch it per thread. Setting the global's mutability byte after linking (`tlsmut.mjs`)
   works: verified, the same code then returns the new base. With `--shared-memory`, wasm-ld
   exports `__wasm_init_tls` and a mutable base itself.
3. Compiling with `-matomics` produces no atomic instruction unless the code asks for one
   (`__atomic_*`, `stdatomic.h`). `forktest` compiled with `-matomics -mbulk-memory` went
   through `wasmfork` without complaint. Code that does use atomics is refused by `wasmfork`
   ("atomic instructions are not supported").
4. A **shared-memory build runs on a page that is not cross-origin isolated**, on one thread:
   `new WebAssembly.Memory({ shared: true })` works there (Chromium 153), the buffer is a
   `SharedArrayBuffer` internally, only sending it to a Worker fails. The same in Firefox 157.
   `memory.atomic.wait` on the page's thread traps in Chromium ("Atomics.wait cannot be called
   in this context") and **blocks the page** in Firefox (section 4.7).

## 3. The thread models

Common to all: the kernel stays one thread on the page's thread (decision 5); a thread is a
kernel task (section 5); threads of one process share one memory (decision 6 keeps one
memory per process, so a process with threads is still one memory).

### G. Green threads: several JSPI stacks on one instance

- **How.** `clone(CLONE_VM)` asks the host for a new stack on the caller's instance:
  `WebAssembly.promising(instance.exports.__thread_start)(fn, arg)` makes a new wasm stack
  that shares the instance's memory, table and globals. Switching happens only where a
  stack suspends: in `host.block()` (a blocking call, a futex wait, the time slice). The
  host saves `__stack_pointer` and `__tls_base` on suspend and restores them on resume, so
  the C library pays nothing per call. Every thread is its own kernel task.
- **What the host must change for G** (it is not there today). `boot/host.mjs` keeps one
  park record per process: one `P.wake`, one `P.timer`, `P.deadline`, `P.t0`, and it calls
  `k.set_current(pid)` and `k.proc_resumed(pid)` once per process (`makeBlock`, lines
  324 to 346). The trampoline passes a constant pid (the import `p.pid`, a constant global;
  lines 60 to 66, 247 and 280). Since all green threads share one instance, they share that
  trampoline, so today the kernel could not tell which thread made a call. Two ways to fix
  it (section 5.2): a mutable pid global the host sets on every resume, or a kernel field
  "running task of this process" the host sets on every resume. The park record moves into a
  per-task record: `{ tid, wake, timer, deadline, fire, t0, sp, tls }`, kept in a map on the
  process. `block()` stays one Suspending function per instance; on entry it looks up the
  running task, saves its `sp` and `tls`, parks on that task's promise; on resume it restores
  them and tells the kernel which task runs. `sleepers`, `proc_account`, `proc_resumed` and
  `wake(pid)` become per task (`wake(tid)`).
- **Gives.** POSIX threads semantics on one core: real blocking per thread (a thread waiting
  on a pipe does not stop the others, unlike `lx` today), a cheap mutex (no atomic
  instructions needed: a switch can only happen at a system call), no headers, no second
  build of the libc beyond the TLS flag.
- **Does not give.** Parallelism. A thread that loops without system calls stops every
  thread of the process and the whole OS, as a process does today. Code that waits for
  another thread with a pure spin (`while (!flag) ;` with no system call and no futex) hangs
  for good. glibc-style locks (spin a little, then futex) are fine; `sched_yield` would
  switch.
- **Fork.** POSIX's rule (the child has only the calling thread) is what happens naturally:
  `wasmfork` unwinds and rewinds the calling stack only.
- **pmigrate** must be refused while a process has more than one thread: the other threads'
  suspended stacks belong to the old instance.
- **Browsers.** JSPI only, which the page already requires. Cost differs a lot between
  engines (section 4).

### W. One Worker per thread on a shared memory

- **How.** The program is built with a shared, imported memory (`-matomics -mbulk-memory`,
  `--shared-memory --max-memory=N`). Each thread is a Worker with its own instance of the
  module on the same memory, its own stack region and TLS block. Futex between Workers is
  `memory.atomic.wait32` / `notify` and does not need the kernel. System calls from a Worker
  go to the kernel through the shared-memory channel of WORKER-PROCESSES.md approach A.
- **Gives.** Real parallelism on several cores. Real preemption of user code (the OS stays
  responsive while a thread computes).
- **Costs.** The page must be cross-origin isolated (COOP and COEP headers). A second build
  of the libc and of every threaded program. Every system call from a Worker thread costs
  12 to 20 us (0.5 to 2.3 us with spinning, which spends page-thread time), against about
  20 ns on the page thread (WORKER-PROCESSES.md section 4); while a page-thread process uses
  its whole slice, each Worker call waits up to 8.7 ms. Worker start of 7 to 28 ms warm, up to
  108 ms for Firefox's first (a pool hides it). About 2.3 MiB per thread in Chromium, 1.1 MiB
  in Firefox. Chromium keeps a killed Worker running for
  about 2 s.
- **Fork.** `wasmfork` refuses atomic instructions, and a threaded program needs them (real
  locks). Fork from such a program needs `wasmfork` to pass atomic instructions through (they
  are ordinary memory instructions with an alignment and offset; the transform refuses them
  only because it was not written for them). Not tried.
- **pmigrate** is not possible (every Worker's instance holds the memory).
- **Shared memory must declare a maximum** at instantiation; growth is seen by every Worker
  (verified in WORKER-PROCESSES.md).

### H. Hybrid: the first thread on the page's thread, the others in Workers

- The first thread keeps the 20 ns system call path; extra threads run in Workers on the
  same shared memory. The page's thread may not `Atomics.wait`, so when the first thread
  waits on a futex it goes through the kernel and JSPI, and the host waits with
  `Atomics.waitAsync`. Measured: 5.8 to 9.6 us per round trip (Chromium and Firefox) for a
  **JavaScript** loop on the page thread doing `Atomics.store`, `notify` and `waitAsync`
  against a Worker (`proto-page.mjs`). That is a lower bound for the real path: it leaves out
  the JSPI suspend and resume of the waiting program and its two kernel entries (the futex
  call and its retry).
- **The real path**, prototyped (`h.c`, `h-worker.mjs`, `?t=h`): the first thread on the page
  thread waits through a stand-in kernel (compare, queue, JSPI suspend); the Worker thread
  reaches the same kernel through a shared-memory control block for both its waits and its
  wakes (option Q1 of 5.5). Round trip, 20,000 per batch, 6 batches, two runs each
  (first at load 6.4 to 6.7): Chromium 9.8 to 12.0 us (cold 14.4 and 15.0)
  with the Worker sleeping at once, 1.73 to 1.90 us (cold 1.97 and 2.02) when the Worker
  spins up to 200,000 times before it sleeps; Firefox 16 to 34 us (cold 23.8 and 47.4) and
  3.6 to 4.9 us (cold 4.97 and 4.85). **Again at load 3.4**: Chromium 8.67 to 9.40 us (cold
  10.25) and 1.63 to 1.93 us spinning; Firefox 13.7 to 16.5 us (cold 19.2) and 3.12 to 4.44
  us (cold 5.16). The first run at load about 4 gave Chromium 9.3 to 11.3
  and 1.74 to 1.90 us, Firefox 51 to 100 and 4.8 to 5.8 us. So the JavaScript loop was not a
  lower bound for the path without spinning (the real path costs about twice as much in
  Chromium); spinning, which keeps a core busy, brings it under the loop's figure. The
  stand-in kernel is JavaScript; the real one would be a wasm call.
- Costs of W (headers, shared-memory build, Worker system calls for the extra threads), plus
  two kinds of thread in one process (two futex paths, two blocking paths).

### A. Adaptive: one shared-memory binary, green or Workers per page

- Finding 4 above makes this possible: build threaded programs for a shared memory; run
  their threads as Workers (W or H) when the page is isolated, and as green threads (G) when
  it is not. The libc's futex goes through the kernel when green (`memory.atomic.wait` traps
  on the page thread) and may stay in user space between Workers.
- Costs: G and W both built and tested; the uncontended lock costs atomic instructions in
  both modes (12 to 16 ns against about 1 ns for G's plain lock, section 4.3).

### S. A kernel on several cores (not prototyped)

The kernel itself in a shared memory, entered from every Worker under locks (the model of
linux-wasm, tombl/linux and BrowserPod, WORKER-PROCESSES.md section 3). System calls stay
direct wasm calls from every thread and scale across cores. It needs a kernel made safe for
several CPUs (locks around every shared structure) and isolation headers. Listed for
completeness: it is the largest change and was not measured.

## 4. Measurements

Machine: Intel i5-8250U, 8 threads, shared with seven other agent sessions. The figures
below were re-taken on 2026-12-01 after a review, at load average 1.8 to 2.5 (Node 1.8 to
2.2, browsers 2.2 to 2.5); the first round, at load 1.5 to 7.1, gave inflated Node Worker
figures and is not used. Node 26.10, headless Chromium 153, headless Firefox 157.

Method (PERFORMANCE.md section 4): timed loops in `noinline` functions; every batch at least
20 ms (the shortest are the green uncontended locks, 40 million iterations, about 40 ms, and
setjmp, 30 million, about 33 ms); 6 to 12 batches per figure; the range of the warm batches
is given and the first (cold) batch in brackets. Round trips are timed as whole batches
(100,000 hand-offs, or 1,000 Worker messages), never one at a time, so the 0.1 ms clock of
Chromium does not matter. These are prototype figures: the green threads' kernel is a
JavaScript stand-in, so an integration adds the kernel's own cost per call (about 10 ns per
system call under Node, section 4.6, plus the host's park bookkeeping).

### 4.1 Thread creation (create plus join of a thread that exits at once)

| | Chromium | Firefox | Node |
|---|---|---|---|
| G, green (new JSPI stack) | 6.6 to 7.7 us (9.4) | 330 to 399 us (399) | 3.5 to 4.9 us (4.9) |
| W, new Worker to ready | 6.9 to 11.7 ms (15.7) | 8.8 to 28 ms (108) | 16 to 23.5 ms (20.2) |
| W, idle Worker, message round trip (what a pooled start costs at least) | 24.9 to 32.2 us (33.1) | 20.8 to 33.4 us (30.0) | 11.0 to 14.7 us (16.2) |

### 4.2 Contended hand-off (futex wait and wake; one round trip = two hand-offs)

| | Chromium | Firefox | Node |
|---|---|---|---|
| G, two green threads, JSPI suspend and resume | 0.86 to 0.88 us (0.91) | 5.4 to 5.8 us (10.9) | 0.97 to 1.28 us (1.06) |
| W, two Workers, `memory.atomic.wait32` / `notify` | 3.96 to 5.20 us (4.49) | 5.87 to 7.65 us (7.02) | 3.81 to 3.97 us (3.85) |
| H, a JavaScript loop on the page thread (`Atomics.waitAsync`) against a Worker; not the real path | 5.0 to 5.9 us | 5.9 to 6.7 us | |
| H, the real path through a stand-in kernel (JSPI on the page thread, Worker through the channel, Q1); load 3.4 (6.4 to 6.7 in brackets after it) | 8.67 to 9.40 us (10.25); 9.8 to 12.0 | 13.7 to 16.5 us (19.2); 16 to 34 | |
| the same, the Worker spinning before it sleeps; load 3.4 | 1.63 to 1.93 us | 3.12 to 4.44 us (5.16) | |
| W with Q1: two Workers, every wait and wake through the kernel; load 3.4 (6.4 to 6.7 after it) | 13.3 to 14.8 us (13.1); 14.6 to 22.0 | 14.9 to 16.2 us (21.3); 15.6 to 31.5 | |
| the same, both Workers spinning; load 3.4 | 2.62 to 3.36 us (3.29) | 2.70 to 2.73 us (2.95) | |

### 4.3 Locks

| | Chromium | Firefox | Node |
|---|---|---|---|
| G, uncontended lock + increment + unlock, plain instructions | 0.98 to 1.09 ns (2.25) | 1.29 to 1.46 ns (1.77) | 1.20 to 1.22 ns (3.07) |
| G, the same lock with atomic instructions, unshared memory | 13.7 to 13.9 ns (12.4) | 12.4 to 13.4 ns (13.3) | 13.7 to 14.0 ns (12.1) |
| W, uncontended, atomic instructions, shared memory | 12.1 to 14.4 ns | 13.1 to 14.5 ns | 12.0 to 13.8 ns |
| W, two Workers on one mutex, per operation per thread | 91 to 99 ns (176) | 75 to 89 ns (84) | 67 to 74 ns (146) |
| shared-memory build on the page thread alone (adaptive mode without isolation) | 17.5 ns (first round) | 15.0 to 15.7 ns | |

What the rows show: the uncontended cost of 12 to 14 ns comes from the atomic instructions,
not from the memory being shared (G with atomics costs the same as W). A lock that needs no
atomic instruction, which only G allows, costs about 1 ns. The W mutex counter came out exact
in every batch (2,000,000 for 2 x 1,000,000).

### 4.4 Memory per thread

PSS summed over every process descending from the browser we started (read from `/proc`),
before and after starting the parked threads. Node: RSS of the process.

| | Chromium | Firefox | Node |
|---|---|---|---|
| G, parked green thread (4 KiB linear stack each), 2,000 threads (Node 10,000) | 6.3 KiB (+12.3 MiB) | 30.7 KiB (+59.9 MiB) | 11.1 KiB |
| W, parked Worker, 20 Workers (Node 40) | 2.31 MiB (+46.2 MiB) | 1.07 MiB (+21.3 MiB) | 10.7 MiB |

Firefox's figures are one run each; how Firefox spreads Workers over processes was not
looked at.

### 4.5 Correctness checks that passed

- G: a thread's `_Thread_local` copy and its stack data survive a switch; the creator's copy
  stays 7 while the thread writes 99 (Node, Chromium, Firefox).
- W: three Workers see separate TLS (3, 3, then 11); the contended counter is exact (all
  three).
- setjmp: section 6.
- Isolation headers: section 4.7.

### 4.6 The tree: baseline, and after `gettid`

On `build-threads` from `main` at `b46a945`, Node, load 1.7: `ktest` 344 checks, 0 failed;
`libctest` 335 checks, 0 failed; `forktest` 17 checks, 0 failed. `sysbench` three runs:
`getppid` best 8.12, 8.18, 9.78 ns (cold 113, 98, 101 ns); ktest's informational `getppid`
10.1 ns. Nothing in this area touched the cheap path, so these are the baseline for whoever
integrates a model.

After adding `gettid` (the only tree change of this area), `make B=build-threads test`, load
2.3 to 3.1: ktest 345 checks, 0 failed (one new); with the admin session 62, 0 failed;
libctest 336, 0 failed (one new); uconftest 66; sh-tests 250 of 250; audiotest 37; nettest
89; routertest 24; platform-local 27; all passed. forktest 17 of 17. `sysbench` `getppid`
best 11.4 to 14.3 ns at load 3.0 to 4.7, slower than the baseline above only because of the
load: the compiled `syscall_pid` is byte for byte the same as on `main` (148 lines of
disassembly compared with `build-posix-survey`, built from `main` at `b46a945`). kfuzz was
not run: the new code is one case line returning a field.

### 4.7 Cross-origin isolation and the router

Page on localhost:8701 with `Cross-Origin-Opener-Policy: same-origin`, a second origin on
:8703. The same results in Chromium 153 and Firefox 157, in every cell:

| Request from the page | COEP `require-corp` | COEP `credentialless` | no headers |
|---|---|---|---|
| `fetch()` in CORS mode, server sends `Access-Control-Allow-Origin` (what the router does) | 200, body readable | 200 | 200 |
| CORS mode, server sends no CORS header | fails | fails | fails |
| `no-cors`, no CORP header | fails | opaque | opaque |
| `no-cors`, CORP `cross-origin` | opaque | opaque | opaque |
| shared memory sent to a Worker | yes | yes | no |
| a shared-memory build used on the page thread alone | runs | runs | runs |

`boot/hostnet.mjs` uses CORS-mode `fetch()` only (no `mode:` anywhere in `boot/`), so the
router's HTTP behaves the same with the headers. The only change is for `no-cors` requests
under `require-corp`, which the page does not make (and whose opaque bodies the router could
not read anyway). Not tested: the members' WebSocket relay (WebSockets are outside COEP by
specification, not checked here), the platform's sign-in navigation, `?base=URL`, real
hosting through Cloudflare, Safari (not installed). Hosting is our own Caddy (decision 23),
which can send both headers (two lines in `deploy/Caddyfile`; not changed).

**`memory.atomic.wait32` on the page thread** differs between engines: Chromium traps
("Atomics.wait cannot be called in this context"); Firefox 157 **blocks**: the page hung
until the runner's 240 s timeout, twice. Any design must make sure the page thread never
executes a wait (G's futex goes through the kernel; A's libc must know which mode it is in).

## 5. The interface other areas can rely on

This part holds whichever model is chosen. It is what the signals, memory, IPC, processes
and Linux-only sessions should design against.

### 5.0 A rule for every model: no atomic wait on the page thread

**No code that runs on the page thread may ever execute `memory.atomic.wait32` or `wait64`
(or `Atomics.wait`).** Chromium traps (the program dies, as on a bad memory access); Firefox
157 **blocks the page**, and with it the kernel and every process, until the tab is killed
(section 4.7). The kernel itself never waits (it runs every entry to completion), and the
copy shim may `notify` but must not wait.

Which models respect it by construction:

| Model | Program code on the page thread | Safe by construction? |
|---|---|---|
| G | every thread, unshared memory | **yes**: a wait on an unshared memory traps (the threads proposal says so; checked with `uw.c` on the page thread: Node and Chromium "Atomics.wait cannot be called in this context", Firefox 157 "atomic wait on non-shared memory"), so even a stray wait instruction cannot hang Firefox; and G's futex goes through the kernel anyway |
| W | none (every thread is a Worker; the page thread runs only the kernel and the shims) | **yes** |
| H | the first thread, on a **shared** memory, running the same module as the Worker threads | **no**: the module that Workers run with real waits is the module the first thread runs. Needs one of the guards below |
| A (adaptive) | every thread when the page is not isolated, on a shared memory | **no**: same reason as H |

Guards for H and A:

- **Waits only through an import.** The libc never contains the wait instruction; it calls
  an imported `host.wait(addr, val, timeout)`. The host gives Workers `Atomics.wait` and the
  page thread an implementation that goes through the kernel (or refuses). The host can
  check a module before instantiating it on the page thread by walking its code for the
  opcodes `0xfe 0x01` and `0xfe 0x02` (the Worker prototype of WORKER-PROCESSES.md already
  walks module sections), and refuse to run it there. Cost: a JavaScript call per wait
  instead of an instruction; only contended waits pay it.
- **A run-time mode flag in the libc** (wait instruction in Workers, kernel path on the page
  thread): correct only if every wait site checks the flag; nothing enforces it, and one
  missed site hangs Firefox. Not safe by construction.

### 5.1 A thread is a kernel task

Split the process record. **Per task:** tid, run state, `sleep_until`, signal mask
(`u64 blocked`), thread-directed pending signals (`u64 pending`), the address of the park
word (Q2 of 5.5), alternate signal stack, `clear_child_tid` address, robust
list head and length, the futex wait record (5.4), CPU time, the "running task" bookkeeping
of the host. **Per thread group (the process):** pid (= tgid), memory (the instance),
descriptor table, cwd and root, credentials, umask, signal dispositions, process-directed
pending signals, rlimits, children, process group and session, the itimers, and **the number
of live tasks** (`pmigrate` refuses a group with more than one, 5.8; agreed with the memory
area, memory.md D6).

**Thread ids come from the pid space**, as in Linux: `getpid()` gives the group id,
`gettid()` the task id, the first thread's tid equals the pid. `kill(pid)` targets the group,
`tgkill(tgid, tid)` and `tkill(tid)` one task. A process-directed signal goes to the first
task that does not block it, as in Linux; in Q2 the kernel then sets that task's park word.
With one task per process, `tkill(tid, sig)` is `tgkill(tid, tid, sig)` without the group
check, and can reuse `sys_tgkill` in `kernel/signal.c`, which sends SI_TKILL on the signals
branch. (The masks and targeting are written up by the signals area in its
`docs/syscalls/signals.md`.) Threads use process table slots: today `NPROC`
is 64 and wait queues are 64-bit pid masks (ARCHITECTURE.md section 4), so both limits get
tighter. Dependency on the processes session (table size, pid reuse).

### 5.2 How the kernel learns which task made a call

Today the trampoline adds a constant pid (`boot/host.mjs` lines 60 to 66; one trampoline per
instance, lines 247 and 280). In W each thread has its own instance, so its own trampoline,
and a constant tid works. In G all threads share one instance and one trampoline. Options:

| Option | How | Cost measured |
|---|---|---|
| a. mutable tid global | the trampoline imports a mutable `i32` global instead of a constant; the host sets it to the tid each time a stack resumes (in `block()`'s continuation and at a thread's first start); the kernel's `syscall_pid` receives the tid | see below |
| b. "running task" in the kernel | the trampoline stays; the host tells the kernel which task of the process runs on every resume (it already calls `k.set_current(pid)` and `k.proc_resumed(pid)` there); `syscall_pid` reads `procs[running_task[pid]]` | see below |

Measured three ways (load 2.45 to 7.2; the real-kernel `sysbench` runs stayed noisy):

- **In one process, alternating** (`trbench2.mjs`: the real trampoline bytes, a copy of the
  first lines of `syscall_pid`, 12 rounds of 10 million calls, the four configurations taking
  turns in each round). Best batch, three runs at load 4.43, 4.52, 4.32: today 9.11, 9.72,
  9.52 ns; (a) 8.80, 9.58, 9.50; (b) 8.57, 9.17, 8.82; (a) and (b) 9.24, 9.42, 9.48.
  Medians 9.85 to 11.58 ns for all four. No configuration is slower in every run; the
  differences are under about 1 ns and change sign between runs. **Again at load 2.45 to
  2.49** (two clean runs; a third was disturbed when the load rose): today 6.69 and 6.93 ns,
  (a) 6.47 and 6.75, (b) 6.27 and 6.47, (a) and (b) 6.56 and 6.78; medians 6.53 to 7.32.
  Neither variant is slower than today's code; both came out 0.2 to 0.4 ns faster, which no
  extra work can cause, so it is the size of the layout and timing noise. An added cost, if
  any, is below that.
- **The real kernel and host** (variant (a): `boot/host.mjs` with the pid global mutable in
  all three places the trampoline is made; variant (b): `kernel/syscall.c` with
  `running_task[]` and a `set_task` export, built as `build-thr-b`; both applied only for the
  runs and then restored). `sysbench` `getppid`, best batch per run, interleaved, 14 rounds
  at load 2.2 to 7.2: today 8.13 to 14.9 ns (median of runs about 12.7), (a) 10.0 to 15.3
  (about 12.8), (b) 10.6 to 15.1 (about 12.7). The spread between runs of the same
  configuration (6 to 7 ns) hides any difference between configurations.
- An earlier test (`trbench.mjs`, each configuration in its own block of batches, load 3.2
  to 3.6) gave 6.6 ns for today and 8.5 ns for (a). It did not reproduce in the alternating
  test above, so it is not used.

What can be said today: neither option adds a cost that shows above about 0.5 ns (load 2.5) or 1 ns (load 4.5).
The cost of the resume path for (b), one extra kernel export call per resume, was not timed
on its own; the resume path costs microseconds (4.2), so it is not on the cheap path.

Both rely on the same fact, true in G: only one stack of a process runs at a time, and every
switch goes through the host.

### 5.3 Blocking per task, and the host's per-task record

A task that waits parks only its own stack (G: its JSPI stack; W: `Atomics.wait` in its
Worker). The rules of ARCHITECTURE.md section 4 (restart from the start, timeouts in
`sleep_until`, spurious wake-ups) apply per task. In G the host's park record (`P.wake`,
`P.timer`, `P.deadline`, `P.fire`, `P.t0`) moves to a per-task record that also holds the
saved `sp` and `tls`; `host.wake` takes a tid; `sleepers` holds tasks; CPU time is
accounted per task. Section 3 (G) has the list.

**A switch notice keyed by thread group** (agreed with the memory area for shared mappings
by copying at switches, memory.md D6 C, IPC option A). In G only one stack runs at a time and
every switch goes through the host, before any user code of the resumed task runs (in
`block()`'s continuation, or the start of a new stack). The host keeps telling the kernel at
each resume, as `proc_resumed` does today, and the kernel compares the group with the group
that ran last: a switch between two tasks of one group runs no group hook; a switch to
another group runs the memory area's hook (the copy) before the resumed code runs. Under W, H
and A, groups run in parallel, so copying at switches is not correct there at all.

### 5.4 futex in the kernel (G, and every futex that goes through the kernel)

**Key:** (thread group, user address) for FUTEX_PRIVATE_FLAG, with no lookup. Without the
flag, the key comes from a function the memory area provides, `futex_key(addr)`: (segment,
offset) inside a shared mapping, since two processes may map one segment at different
addresses, and (thread group, address) elsewhere (agreed, memory.md D6). REQUEUE and
CMP_REQUEUE key both addresses the same way.

**Under copying at switches** (memory.md D6 C): the compare reads the caller's own memory
inside the system call, which runs after the group switch hook of 5.3, so the caller's copy
is up to date when it is compared. Two writes break the simple picture and need the memory
area's attention: the kernel writes into a group's memory while **another** group is
current when a task is killed from another process (the `clear_child_tid` store and the
robust-list `OWNER_DIED` updates of 5.6 run in the killer's system call). A write into a
shared segment through a non-current group's memory must be copied back to the segment, or
made on the segment's master copy. WAKE_OP writes only the caller's own memory.

**The wait record survives the restart.** A blocking call is re-run from the start
(ARCHITECTURE.md section 4). For futex this must not lose a wake or move a requeued waiter
back. So each task has a wait record: `{ key, bitset, state }` with state none, queued or
woken. First entry of WAIT: compare, put the task in the queue for `key`, state queued,
block. A re-run of WAIT: state woken: clear it, return 0 (Linux returns 0 to a woken waiter
even if the word did not change); state queued: a timeout or a signal brought it back (below),
or a spurious wake: block again **without** comparing again and without moving queues (a
REQUEUE may have moved it to another key). Only state none starts a fresh wait.

**Operations** (Linux semantics, `futex(2)`):

| Op | Semantics |
|---|---|
| WAIT (uaddr, val, timeout) | if `*uaddr != val`: EAGAIN; else wait. Timeout relative, CLOCK_MONOTONIC. 0 when woken, ETIMEDOUT, EINTR |
| WAKE (uaddr, n) | wake up to n waiters of the key, state woken; returns how many |
| WAIT_BITSET (uaddr, val, timeout, val3) | as WAIT with a bitset (val3, not 0: EINVAL); timeout absolute, CLOCK_MONOTONIC, or CLOCK_REALTIME with FUTEX_CLOCK_REALTIME |
| WAKE_BITSET (uaddr, n, val3) | wake up to n waiters whose bitset ANDed with val3 is not 0 (WAIT and WAKE use all bits) |
| REQUEUE (uaddr, n, n2, uaddr2) | wake n, move up to n2 of the others to uaddr2's queue (their key changes, state stays queued); returns the number woken |
| CMP_REQUEUE (uaddr, n, n2, uaddr2, val3) | as REQUEUE, but first EAGAIN if `*uaddr != val3`; returns woken plus moved |
| WAKE_OP (uaddr, n, n2, uaddr2, val3) | `old = *uaddr2; *uaddr2 = old OP oparg;` wake n on uaddr; if `old CMP cmparg` wake n2 on uaddr2. val3 encodes op (bits 28 to 31: SET, ADD, OR, ANDN, XOR; plus 8 = oparg is a shift count), cmp (bits 24 to 27: EQ, NE, LT, LE, GT, GE), oparg (12 to 23), cmparg (0 to 11). The read-modify-write of `*uaddr2` must be atomic against the program |
| LOCK_PI, UNLOCK_PI, TRYLOCK_PI, WAIT_REQUEUE_PI, CMP_REQUEUE_PI, LOCK_PI2 | the word holds the owner's tid and FUTEX_WAITERS. With one kernel thread there is no priority to inherit; the kernel would only keep ownership (set the tid, set FUTEX_WAITERS, hand over on unlock, OWNER_DIED on exit). Whether to build them or answer ENOSYS (glibc then fails PTHREAD_PRIO_INHERIT mutexes only) is a choice |

**Timeouts:** `sleep_until`, set on first entry, cleared on every return (ARCHITECTURE.md
section 4).

**Signals:** a signal to a task waiting on a futex wakes it like any parked task; the re-run
finds the state still queued and a handler to run, leaves the queue and fails. Linux
restarts an untimed FUTEX_WAIT after a handler with SA_RESTART and gives EINTR otherwise,
and gives EINTR for a timed one in every case (from memory of Linux's signal return path,
`-ERESTARTSYS` against `-ERESTART_RESTARTBLOCK`; not re-read). The kernel already has the
two behaviours: `block()` (EINTR unless every handler had SA_RESTART) and `block_nr()`
(always EINTR) in `kernel/signal.c` and `kernel/kernel.h`. Untimed waits would use
`block()`, timed ones `block_nr()`. glibc treats EINTR from a futex wait as a spurious wake,
so either is safe for it.

**Atomicity in G** is free: the kernel runs to completion and no other thread of the process
runs during a call. `copy_from_user` for the compare and a plain read-modify-write for
WAKE_OP are enough.

### 5.5 futex when threads run in Workers (W, H, A)

Three things change: other threads run in parallel with the kernel, the page thread cannot
`Atomics.wait`, and waits can happen in two places (kernel queues, `memory.atomic.wait`
queues).

**Atomicity.** `copy_from_user` is a `memory.copy` inside the shim; it is not specified as an
atomic 32-bit read against another thread. The compare needs a shim export that does
`i32.atomic.load`, and WAKE_OP an `i32.atomic.rmw` or a `cmpxchg` loop, on the process's
shared memory. With that, compare and enqueue are safe because the kernel is one thread:
a waker writes the word and then makes a FUTEX_WAKE call; if that call enters the kernel
before the WAIT, the WAIT's atomic load already sees the new word (EAGAIN); if after, the
waiter is in the queue and gets woken. This holds only if **every waker that may have a
kernel-queued waiter makes the kernel call**.

**Where waiters sit**, options:

| Option | How | Lost wake-ups | Cost |
|---|---|---|---|
| Q1. kernel queues only | every contended wait and wake is a system call; Workers block in the system call channel | none, by the argument above | each contended wait or wake from a Worker is a Worker system call. Measured hand-off round trip between two Workers through a stand-in kernel at load 3.4: 13.3 to 14.8 us in Chromium, 14.9 to 16.2 us in Firefox; 2.6 to 3.4 us and 2.7 us with spinning (4.2) |
| Q2. `memory.atomic.wait` queues only | the libc waits with `memory.atomic.wait32` and wakes with `notify`; the kernel is not involved; the page thread cannot be a waiter (rules out H and threads on the page thread) | none between Workers. Kernel-made wakes (clear_child_tid, robust list, signals) use a shim export doing `memory.atomic.notify` (`Atomics.notify` from the page thread worked in the H measurement; the wasm instruction from the page thread was not tried) | 4.1 to 6.5 us per round trip measured (section 4.2) |
| Q3. both | Worker waiters use `atomic.wait`, page-thread and kernel waiters use kernel queues; a waker must reach both kinds | the risk: a waker that does only `notify` misses a kernel-queued waiter and the reverse. Needs a per-futex record of which kinds of waiter exist, kept consistent with the word, or wakers that always do both (a system call on every contended wake) | not measured |

**Signals and the lost-notify window.** A Worker asleep in `memory.atomic.wait` on a futex
word is outside the kernel. To deliver a signal the kernel must wake it, but `notify` does
not change the futex word: a `notify` that lands after the Worker decided to sleep and before
it entered the wait is lost, and the Worker sleeps on. Candidate answers, with what each
guarantees:

- **Q1 has no window, by construction.** In Q1 a waiting Worker sleeps inside a system call,
  in `Atomics.wait` on the state word of its own control block (`h-worker.mjs`), and only
  the kernel writes that word. To wake it for a signal, the kernel writes the reply (state 2)
  and then notifies. `Atomics.wait(ctl, 0, 1)` compares and sleeps as one step: if the state
  is already 2 it returns at once, otherwise the later `notify` finds it asleep. Either order
  ends with the Worker awake. The kernel then answers the interrupted FUTEX_WAIT as in 5.4
  (restart or EINTR), and the handler runs as with any system call.
- **Q2 with park words (a design, not prototyped).** No thread waits on a futex word itself.
  Each thread has its own park word in its thread block, registered with the kernel when the
  thread is made (the kernel reaches it through the shim). Waiting on a futex becomes:
  take the bucket lock of a futex table kept in the process's memory, check the word, put
  this thread on the bucket's list, release the lock, then `memory.atomic.wait` on the
  **park word** while it is 0. Waking: take the bucket lock, unlink waiters, set each one's
  park word to 1 and `notify` it. Because the waker writes the park word before it notifies,
  the compare in the wait sees it and nothing is lost (the Q1 argument again). The kernel
  never takes a bucket lock (the page thread could not wait for one held by a Worker): for a
  signal, a `clear_child_tid` or a robust-list wake it sets the park words of the tasks
  concerned (all tasks of the process for the last two) and notifies them. Those are spurious
  wake-ups, which futex users must accept; each thread re-checks and parks again. Cost: a
  bucket lock (an atomic exchange, a wait only when contended) on each contended futex
  operation, on top of the 3.8 to 7.7 us hand-off of 4.2. Correct by the same argument as
  Q1.

  **Prototyped and stress-tested** (`pw.c`, `pw.mjs`, Node 26, load 2.7 to 3.4). A stand-in
  kernel on the main thread sends signals one at a time to thread A, which waits on a futex
  word that never changes, so only a signal can end its wait. Each signal is set pending, the
  kernel does a compare-exchange of A's park word from 0 to 2 and a `notify`, and then waits
  for A to acknowledge. A signal not acknowledged within 100 ms counts as lost. Thread B,
  when present, keeps doing futex wakes on the same word. A delay (a counted spin) between
  A's check and its wait widens the window on purpose. The control is the naive Q2 scheme
  (publish the address, check for a signal, wait on the futex word; the kernel notifies the
  published address):

  | Design | Delay | Thread B | Signals | Lost | Slowest acknowledgement |
  |---|---|---|---|---|---|
  | park words | 0 | yes | 20,000 | 0 | 3.17 ms |
  | park words | 2,000 | yes | 20,000 | 0 | 0.80 ms |
  | park words | 0, 2,000, 20,000 | no | 2,000 each | 0, 0, 0 | 3.21 ms |
  | naive | 2,000 | no | 2,000 | **361** | (lost ones counted at 100 ms) |
  | naive | 20,000 | no | 2,000 | **117** | |
  | naive | 0 | no | 2,000 | 0 | the window is too narrow to hit unwidened |
  | naive | 0 and 2,000 | yes | 20,000 each | 0 | B's constant wakes rescue every lost notify, which hides the bug |

  So the window is real (the naive scheme loses about one signal in six to one in eighteen
  once it is widened) and the park words close it in every run. The prototype keeps a
  pending-signal word in the thread block only so the test can see each signal arrive. The
  real design does not need one (the signals area, 2026-12-01): the kernel's park-word
  value 2 ("kernel wake", against 1 for a futex wake) tells the libc to make a system call
  (`sigtake`), where handlers run as usual. The libc must make that call after every value-2
  wake, never re-park first. Then it decides EINTR or restart itself, as the signals area's
  delivery protocol does: restart if every handler that ran had SA_RESTART and the wait has
  no timeout, else EINTR. Deadlines stay in the waiter's locals.
- **Q2 with bounded waits.** Every user-space wait has a timeout (for example 10 ms) and
  re-checks a pending-signal word in the thread block when it expires. Simple; a signal can
  be up to one timeout late, and every sleeping thread wakes every 10 ms, which costs CPU and
  battery on an idle desktop. A fallback only.

Q3 inherits Q2's problem for its Worker waiters and needs one of the same answers.

### 5.6 Thread exit, clear_child_tid, the robust list

- `exit` ends one task, `exit_group` the group. The last task's exit ends the process.
- **clear_child_tid** (`CLONE_CHILD_CLEARTID` or `set_tid_address`): at task exit the kernel
  writes 0 to the address and does FUTEX_WAKE 1 on it. This is how `pthread_join` waits.
  Linux also does this when a task calls execve.
- **Robust list** (`set_robust_list(head, len)`, len 12 on a 32-bit machine:
  `struct robust_list_head { struct robust_list *next; long futex_offset; struct robust_list
  *list_op_pending; }`). At task exit, and before execve, the kernel walks the list: from
  `head->next` until it comes back to `head`, at most 2,048 entries (Linux's
  `ROBUST_LIST_LIMIT`), and also `list_op_pending`. For each entry, the futex word at
  `entry + futex_offset`: if its low 30 bits (FUTEX_TID_MASK) equal the dying task's tid,
  set it to `(word & FUTEX_WAITERS) | FUTEX_OWNER_DIED` (0x40000000) and, if FUTEX_WAITERS
  (0x80000000) was set, wake one waiter. Every read goes through the shim and may fail
  (EFAULT): the walk stops there, it never traps the kernel. In W the update is a
  `cmpxchg` through the shim. A task killed by a signal (SIGKILL included) walks its list too:
  the walk is done by the kernel, not by the dying code.
- `get_robust_list(tid)`: the head and length; another task's only with the permissions of
  `ptrace` (Linux), which here would mean the same user or root.

### 5.7 Signals, execve, fork

- A signal is delivered to a task at its next kernel entry (the current rule). A
  process-directed signal goes to a task that does not block it; a parked task is woken. In
  G a task that never enters the kernel blocks the whole process; in W it simply does not see
  the signal until it makes a call. SIGKILL ends every task (W: terminate every Worker).
  SIGSTOP cannot stop a computing Worker (only terminate exists).
- **execve in a threaded process** ends every other task first (Linux `de_thread`), then
  replaces the instance.
- **fork** copies only the calling task. In G the other threads are parked at that moment,
  so the memory copy is consistent. In W the other Workers keep running during the copy, so
  the child can get a torn image (Linux takes a copy-on-write snapshot); pausing them needs
  their cooperation (a flag they check at each system call), which a computing Worker never
  sees.

### 5.8 Memory

G: one memory, every thread sees a write at once, any thread may grow it; the memory
session's allocator needs no locks (switches happen only at system calls), but `pmigrate`
must refuse a process with several threads. W: the memory is shared and has a declared
maximum fixed at instantiation; `pmigrate` is impossible; the allocator needs real locks
if it lives in the libc, and none if it lives in the kernel (one thread). `memory.grow` on a
shared memory is atomic (memory.md D6, point 5).

**Two thread groups on one shared memory** (W only; memory.md D6 D, IPC option B): the
instantiation side works, since any Worker instance can import any shared
`WebAssembly.Memory`, and the descriptors, credentials and signals stay in each group's
record (5.1). What breaks it is the programs: every module puts its static data, its stack
and its heap start at addresses fixed at link time. A second instance of the **same** module
does not re-initialise memory (a shared-memory build runs `__wasm_init_memory` once, behind a
flag), but a **different** program would initialise its own data over the first one's. It
needs position-independent programs (`-fPIC` and a memory base chosen at load, which is wasm
dynamic linking) or programs linked at disjoint addresses, plus an allocator that knows the
other group's ranges. A toolchain change; not tried.

### 5.9 The libc layer

None of this is built. The shape follows from the calls above.

- **clone in wasm.** Linux's clone has no function pointer (glibc's wrapper puts the function
  and its argument on the child's stack). The same works here without a new argument: the
  libc writes `fn` and `arg` at the top of the new linear-memory stack and calls
  `clone(flags, stack, ptid, tls, ctid)` with CLONE_VM, CLONE_FS, CLONE_FILES,
  CLONE_SIGHAND, CLONE_THREAD, CLONE_SYSVSEM, CLONE_SETTLS, CLONE_PARENT_SETTID,
  CLONE_CHILD_CLEARTID. The host starts the new stack at an export `__thread_start`, which
  reads `fn` and `arg` from its stack pointer (the prototype passes them as arguments).
- **The thread block**: one allocation per thread holding the stack, the TLS block and the
  thread control block (`pthread_t` points at it): tid, the join word (the
  `clear_child_tid` target), detach state, result, cancel state and type, the cleanup handler
  list, the key values.
- **mutex**: the three-state word of `wt.c` (0 free, 1 locked, 2 locked with waiters) for
  normal mutexes; recursive and error-checking ones add an owner tid and a count; robust ones
  keep the owner's tid in the word and the mutex on the robust list. In G plain loads and
  stores are enough; in W atomics are required.
- **condition variable**: a sequence word. Wait: read the sequence, unlock the mutex,
  FUTEX_WAIT on the sequence, lock again. Signal: increment, FUTEX_WAKE 1. Broadcast:
  increment, then FUTEX_CMP_REQUEUE of the waiters onto the mutex word (wakes one, moves the
  rest, avoiding a thundering herd) or FUTEX_WAKE all. pthread_cond_timedwait uses
  WAIT_BITSET for its absolute time and the clock of `pthread_condattr_setclock`.
- **rwlock**: one word with a reader count, a writer bit and waiter bits, plus a futex for
  each kind of waiter; writer preference or reader preference is an attribute choice.
- **barrier**: a count and a generation word; the last arrival bumps the generation and
  wakes all; returns PTHREAD_BARRIER_SERIAL_THREAD to one thread.
- **spinlock**: in G a spin can never succeed while it spins (the holder cannot run), so it
  must yield (`sched_yield`) in the loop; in W a real spin.
- **keys**: a global table of PTHREAD_KEYS_MAX (at least 128) destructors with a generation
  number; values in the thread block; at thread exit, destructors run up to
  PTHREAD_DESTRUCTOR_ITERATIONS (4) rounds.
- **once**: a word 0 (not run), 1 (running), 2 (done) and a futex for those who wait while
  it runs; a cancelled initializer resets it to 0.
- **cancellation**: deferred only (asynchronous cancellation would need to interrupt running
  code, which wasm cannot do). Cancellation points are the system call wrappers that POSIX
  lists: they check the cancel flag, and a thread waiting in one is woken by the kernel (a
  signal, as glibc does with SIGCANCEL). Acting on it means: run the cleanup handlers in
  reverse, then the key destructors, then exit the task. In C nothing needs unwinding: the
  cleanup handlers are a list in the thread block (pushed and popped by the macros), and the
  rest of the stack is simply abandoned. So cancellation does not need setjmp or exceptions.
  (An earlier version of this file said it did.)
- **threads.h (C11)**: `thrd_create` (an adapter: C11's function returns int),
  `thrd_join`, `thrd_detach`, `thrd_sleep` (nanosleep), `thrd_yield`, `mtx_*` (plain,
  timed, recursive), `cnd_*`, `tss_*` (keys, TSS_DTOR_ITERATIONS), `call_once`. A thin
  layer over the above.

### 5.10 Thread-local storage in a real libc

A new thread needs its own TLS block: the `.tdata` image copied, `.tbss` zeroed, at the
right alignment. Facts (clang 23, wasm-ld, `tools/thread-proto/tls2.c`):

- With `--shared-memory`, wasm-ld exports `__tls_size`, `__tls_align` and
  `__wasm_init_tls(ptr)`, which copies the image (kept in a passive segment) and zeroes the
  rest. A threaded program built that way has what it needs.
- Without shared memory, wasm-ld defines **only** `__tls_base` (immutable): no size, no
  alignment, no init function. The `.tdata` image is merged into ordinary data at
  `__tls_base` and `.tbss` follows it; thread 0 uses that block in place, so the image is
  overwritten as soon as thread 0 writes a thread-local.
- A link of the same objects with `--shared-memory` gives the same layout as the unshared
  link: offsets 0, 32 and 16 for three variables in both, `__tls_size` 132, `__tls_align`
  16 (`tls2.c`, a `.tbss` array included).

Options:

| Option | How | Cost |
|---|---|---|
| T1. threaded programs link with `--shared-memory` | wasm-ld provides size, alignment and the init function | the memory is shared and declares a maximum; this build runs without isolation headers (section 2, finding 4); every uncontended lock in it uses atomic instructions (12 to 16 ns measured against about 1 ns plain) if the libc uses atomics in this build |
| T2. unshared link plus a post-link step | the build also links once with `--shared-memory` to read `__tls_size` and `__tls_align`, then patches them into the real output (two exported globals or a custom section) and makes `__tls_base` mutable (`tlsmut.mjs` does the last part); `crt0` copies the initial block (size bytes at `__tls_base`) into a saved image before `main` runs; new threads copy that image | two links per threaded program; a build tool; verified only on `tls2.c` |
| T3. no `_Thread_local` in programs | the libc keeps its per-thread data (errno and the rest) in the thread block, reached through a thread pointer the host switches like the stack pointer | programs that use `_Thread_local` get one shared copy: silently wrong. Not acceptable for recompiled software (GLib, Python and others use it) |

### 5.11 What `wasmfork` needs

`wasmfork` refuses three things this area produces:

- **`exnref`** (value type 0x69), from the setjmp lowering. It must accept 0x69 as a type in
  locals and block types, and the `catch_ref` and `catch_all_ref` clauses of `try_table`
  (`throw_ref` it already parses). A reference cannot be stored in linear memory, so it
  cannot be saved in a frame. The rule that fits clang's output: references are not saved and
  come back null on rewind. That is correct when the reference is not live across a call that
  can fork; the `exnref` of the setjmp lowering lives only inside the catch handler. A
  liveness check would make the rule safe in general; the cheap version trusts clang.
- **Atomic instructions** (the 0xfe prefix): `memory.atomic.notify` (0x00),
  `memory.atomic.wait32` and `wait64` (0x01, 0x02), `atomic.fence` (0x03 and a zero byte),
  and the loads, stores, read-modify-writes and compare-exchanges (0x10 to 0x4e), each with
  a memarg (alignment, offset). For the transform they are ordinary instructions: it needs
  each one's stack effect (a table) and no change in what it saves.
- **Legacy exception instructions** (`try`, `catch`, `delegate`): refused today; nothing here
  needs them if setjmp uses the new encoding.

Not written or tried.

### 5.12 What each model costs a program that never makes a thread

Most programs never create a thread. What each choice adds to them:

| Piece | Cost to a one-thread program | Measured |
|---|---|---|
| Task split in the kernel (5.1) | one more indirection (task to process) where `syscall_pid` finds the process | no (not built) |
| 5.2 a: mutable tid global in the trampoline | every system call reads a mutable imported global instead of a constant | no cost above about 0.5 ns in the alternating test (load 2.5); real `sysbench` runs too noisy to separate |
| 5.2 b: "running task" set by the host | nothing in the trampoline; one load in the kernel per call | the same (same runs) |
| Per-task park record in the host (G) | a map lookup in `block()`, which runs only when a call blocks or the slice ends, not on the cheap path | no |
| TLS flags (`-matomics -mbulk-memory`) on the libc | `errno` and other thread-locals become `global.get __tls_base` plus an offset instead of a constant address; code without thread-locals is unchanged; no atomic instruction appears unless asked for | instruction sequence checked (2.); speed not measured |
| Building every program with a shared memory (A or W for all) | atomic instructions wherever the libc locks (malloc, stdio): about 13 ns per lock against about 1 ns (4.3); a declared maximum memory per process | lock cost yes; whole programs no |
| Shared-memory build only for threaded programs (T1, W, A) | none for the others: they keep today's build | |
| setjmp option E | only functions that call setjmp change | a loop doing setjmp each iteration costs the same as a plain loop, give or take 1.4 ns (section 6) |

The cheap path today: `getppid` 8.1 to 9.8 ns best under Node (4.6). Whoever integrates a
model should rerun `sysbench` and ktest's `getppid` against those figures.

## 6. setjmp and longjmp

| Option | What it costs | Browser floor |
|---|---|---|
| **E. WebAssembly exception handling** (clang `-mexception-handling -mllvm -wasm-enable-sjlj -mllvm -wasm-use-legacy-eh=false`, our own runtime, prototyped) | per program that uses setjmp: compile flags; a runtime of about 15 lines (`sjrt.c`) and a tag (`sjtag.s`); `wasmfork` must learn the `exnref` value type (it stops today: "unsupported value type 0x69") | exception handling with `exnref`: shipped in every engine before JSPI did (sources disagree on the exact versions: Firefox 131 or 137, Safari 18.4, Chrome earlier than 137). The page's JSPI floor (Chrome 137, Firefox 153, Safari 27) is higher, so no change. `wasmfork` already emits `try_table`, the same proposal |
| **T. A stack transform** of our own (unwind and rewind like `wasmfork`, without exceptions) | a second transform tool, slower code in every function between setjmp and longjmp, a third build mode; Binaryen's Asyncify does this but is third-party (rule 3) | none |
| **N. None** | programs that use setjmp need porting (common in interpreters and in libraries' error handling) | none |

Prototype E, results (all correctness checks passed in Node, Chromium 153 and Firefox 157:
longjmp out of 10 frames gives the value passed, a volatile local keeps its value,
`longjmp(env, 0)` gives 1, a longjmp after a JSPI suspension works):

| | Chromium | Firefox | Node |
|---|---|---|---|
| a loop with a setjmp each iteration, per iteration (plain loop 1.31 to 1.38 ns) | 1.08 to 1.15 ns (7.4) | 2.41 to 2.73 ns (9.5) | 1.08 to 1.24 ns (7.2) |
| setjmp then longjmp from the next frame | 758 to 790 ns (856) | 174 to 204 ns (2,595) | 245 to 272 ns (381) |
| the same through 20 frames | 1.53 to 1.57 us | 3.19 to 3.53 us | 1.28 to 1.37 us |

Only functions that call setjmp change. Code that never calls it is untouched. Load 1.8 to
2.5; batches of 30 million setjmp iterations (about 33 ms) and 1 million or 300,000 longjmps.

`wasmfork` and E together: `sjfork.c` links, and `wasmfork` stops at the `exnref` local that
the lowering adds to the function calling setjmp. That local is live only inside the catch
handler, never across a call that could fork, so the transform could accept it without
saving it (null on rewind). This is a change to `wasmfork`, not tried. The legacy exception
encoding (`-wasm-use-legacy-eh=true`) is refused by `wasmfork` too ("legacy exception
instructions are not supported").

pthread cancellation does not depend on this choice (section 5.9).

## 7. The distribution goal

- **Through `lx`** (Debian riscv64 binaries today): guest threads are green threads inside
  the engine (`bin/lx/sys_thread.c`), and clone, futex, set_tid_address, set_robust_list,
  gettid and tkill are emulated there. A blocking host call by one guest thread stops all of
  them (LINUX-BINARIES.md section 8). With model G in the kernel, `lx` could give each guest
  thread its own host stack and kernel task, so one blocked guest thread would not stop the
  others. With W, parallel guest threads would need `lx` built for a shared memory and a
  thread-safe engine; `wasmfork` already refuses `lx` (SIMD, tail calls), so fork from a
  threaded `lx` would not go through the transform either.
- **Recompiled from source** (rung 2 of decision 8): every threaded program (Python, Node,
  systemd, GLib, most servers) needs pthreads, futex, TLS and usually setjmp. These are calls
  only native wasm programs make through our libc; nothing in `lx` helps them.
- **Arch and Omarchy** publish x86_64 only; `lx` runs riscv64 only. Threads do not change
  that.

## 8. Open decisions for the owners

1. **The thread model**: G, W, H, A (G or W per page), S, or none. Facts in sections 3 and 4.
2. **TLS in the build**: T1, T2 or T3 of section 5.10, and whether every program or only
   threaded ones are built that way.
3. **setjmp/longjmp**: E (and teach `wasmfork` the `exnref` type), T, or N.
4. **Isolation headers**: add COOP and COEP to `deploy/Caddyfile` (needed by W, H, S, and by
   A's Worker mode), with `require-corp` or `credentialless`; or not. Section 4.7 has what
   changes.
5. **How a program is marked as threaded** (W, H, A): the shared-memory build itself, a flag,
   something in the file (WORKER-PROCESSES.md section 7 question 3).
6. **The process table** (with the processes session): threads use pid-space slots, and the
   64-pid wait-queue masks limit tasks to 64 in total.
7. **How the kernel learns the calling task** in G: a mutable tid global in the trampoline,
   or a "running task" field the host sets on resume (section 5.2).
8. **Where futex waiters sit** in W, H and A: kernel queues only, `memory.atomic.wait` only,
   or both (section 5.5), and how a signal reaches a Worker asleep in a wait.
9. **The PI futex operations**: build ownership-only versions, or answer ENOSYS (section 5.4).

## 9. How to reproduce

```sh
make B=build-NAME                                  # libc.a and wasmfork for the fork check
sh tools/thread-proto/build.sh build-NAME
cd tools/thread-proto
node gt.mjs test; node gt.mjs create 20000; node gt.mjs pingpong 100000; node gt.mjs lock 40000000
node trbench2.mjs 10000000 12        # 5.2: today, (a), (b), both, alternating
node serve.mjs h                     # H and Q1 hand-offs through a stand-in kernel (add --firefox)
node pw.mjs 20000 2000; node pw.mjs 2000 2000 nob   # park words against naive Q2 (5.5)
node --expose-gc gt.mjs mem 10000
node wt.mjs all; node --expose-gc wt.mjs mem 40
node sjlj.mjs
node serve.mjs gt          # Chromium; add --firefox for Firefox
node serve.mjs wt n=20
node serve.mjs sj
node serve.mjs env                       # headers on (require-corp)
node serve.mjs env "" --coep=credentialless
node serve.mjs env "" --nocoi            # headers off
# Firefox: add --firefox, and skippark=1 as the query: memory.atomic.wait on the page thread blocks there (4.7)
```

The browser runs need ports 8701 to 8703 free.

## 10. Not verified

- Safari: not installed, so nothing was run there.
- Firefox memory figures are one run each; how Firefox places Workers in processes was not
  examined.
- No integration with the real kernel and host: the green prototype's kernel is a JavaScript
  stand-in, so the figures in 4.1 and 4.2 lack the kernel's own cost per call.
- The H and Q1 paths were measured with a JavaScript stand-in kernel, at load 3.4 at best; the 5.2 alternating test at 2.5, the real-kernel `sysbench` runs at 2.2 to 7.2 (too noisy to separate the variants). A run below load 2 never happened: the load rose again within minutes each time. The resume-path cost of 5.2 b on its own: not timed.
- System calls from Worker threads were not measured again; the figures quoted come from
  WORKER-PROCESSES.md (2026-11-26, a loaded machine).
- `wasmfork` with atomic instructions or `exnref` passed through: not written.
- Real hosting with the headers, the WebSocket relay under COEP, a Worker pool.
- Every number comes from a machine shared with seven other sessions (load 1.8 to 2.5 for
  section 4 except the H and Q1 rows, 3.4 to 6.7 for those, 2.5 to 7.2 for 5.2).

## 11. Sources

- WORKER-PROCESSES.md (this repository), and the sources listed there.
- Exception handling with `exnref`, browser versions: MDN browser-compat-data
  (https://chromium.googlesource.com/external/github.com/mdn/browser-compat-data/+/HEAD/webassembly/exceptionsFinal.json),
  caniuse (https://caniuse.com/wf-wasm-exnref-exceptions), Mozilla's intent to ship V2
  (https://groups.google.com/a/mozilla.org/g/dev-platform/c/3RviH3g05wg). They disagree on
  the exact versions; all are below the page's JSPI floor.
- Drepper, "Futexes Are Tricky" (the mutex in `wt.c`), from memory of the paper; not re-read.
