# IPC system calls: POSIX message queues, System V IPC, shared memory

Area: IPC (branch `feat/syscalls-ipc`, 2026-12-01). Code: `kernel/ipc.c`, `libc/src/ipc.c`,
`libc/include/mqueue.h`, `libc/include/sys/{ipc,msg,sem,shm}.h`. Tests: `bin/ipctest.c`.
Measurements: `bin/ipcbench.c`.

Every number below was measured on one laptop (Intel Core i7-8665U, 4 cores and 8 threads,
Linux 7.2.8, Node v26.10.0, headless Chromium through `tools/browser.mjs`), with other
sessions building at the same time. The load average is given with each table. Section 10
says how each number was made: commit, build command, run command, parameters, statistic,
and the raw output it came from. Section 11 is the WASM-first review.

## 1. What each mechanism is for

UC.OS already had pipes, unix sockets and ptys. The new calls are not more ways to copy
bytes. Each one does something those cannot:

| Mechanism | What a pipe or socket cannot do |
|---|---|
| POSIX message queue | Keeps message boundaries. Delivers the highest priority first (0 to 32767), oldest first within a priority. Has a name, so unrelated processes find it, and it outlives its creator. Can send a signal when a message reaches an empty queue (`mq_notify`). Its descriptor works with `poll`. |
| System V message queue | Typed messages. A reader picks by type (exact type, "not this type", or "lowest type up to N"), so one queue carries many conversations. `ipcbench` uses one queue for both directions of its round trip. |
| System V semaphore set | Changes several counters in one atomic step, all or nothing. Can wait for a counter to reach zero. `SEM_UNDO` reverts a process's changes when it dies, so a crashed process does not leave a lock taken. |

## 2. Status of every call

| Call | Nr | Status |
|---|---|---|
| `mq_open` | 180 | Done. Linux's limits: `msg_max` 10 and `msgsize_max` 8192 for unprivileged users, 65536 messages and 16 MiB for root, 256 queues, RLIMIT_MSGQUEUE 819200 bytes per user charged at creation. The descriptor is always close-on-exec, as on Linux. |
| `mq_unlink` | 181 | Done. The name goes; the queue lives until its last descriptor closes. Only the owner or root may unlink (the sticky `/dev/mqueue` rule: EPERM). |
| `mq_timedsend` | 182 | Done. Absolute CLOCK_REALTIME deadline, recomputed on every entry. Checks in Linux's order: priority (EINVAL), timeout (EINVAL), descriptor (EBADF), size (EMSGSIZE), then the message is readable (EFAULT) before room is looked at, as Linux copies it first (`msgsnd` too). |
| `mq_timedreceive` | 183 | Done. Both user ranges are checked before the message is taken, so a bad pointer gives EFAULT without losing the message (Linux loses it). |
| `mq_notify` | 184 | Done for SIGEV_SIGNAL and SIGEV_NONE: si_code SI_MESGQ, si_pid the sender, the value where Linux's si_value sits. Not sent while a receiver waits. One use per registration. Dropped when its owner closes any descriptor of the queue, as Linux does. SIGEV_THREAD: the libc answers ENOSYS (needs threads). |
| `mq_getsetattr` | 185 | Done. Only O_NONBLOCK can change. |
| `msgget` `msgsnd` `msgrcv` `msgctl` | 186-189 | Done: IPC_PRIVATE and keys, IPC_CREAT/IPC_EXCL, types, MSG_EXCEPT, MSG_NOERROR, IPC_NOWAIT, IPC_STAT/SET/RMID, IPC_INFO, MSG_INFO, MSG_STAT, MSG_STAT_ANY. EIDRM to waiters on removal. EINTR after a handler even with SA_RESTART (signal(7)). MSG_COPY: ENOSYS, as a Linux kernel built without CONFIG_CHECKPOINT_RESTORE. |
| `semget` `semctl` `semtimedop` `semop` | 190-193 | Done: atomic arrays in Linux's sequential order, wait for zero, IPC_NOWAIT, SEM_UNDO (applied at exit, clamped), every semctl command including GETNCNT/GETZCNT, timeouts (EAGAIN), EIDRM, EINTR as above. |
| `shmget` `shmctl` `shmat` `shmdt` | 194-197 | ENOSYS. Needs memory shared between processes: section 6. The libc has the wrappers and the structures. |
| `shm_open` `shm_unlink` | (libc) | Not done. In glibc they are `open` and `unlink` in `/dev/shm`. They mean nothing without `mmap(MAP_SHARED)` (memory session) and belong in `sys/mman.h` (memory session's header). |
| POSIX semaphores `sem_*` | (libc) | Not done. Needs an owner's choice: section 5. |
| `ftok` | (libc) | Done, glibc's formula. |

## 3. Design

- **One file, Linux's numbers and layouts.** The 32-bit asm-generic structures
  (`k_ipc64_perm`, `k_msqid64_ds`, `k_semid64_ds`, `k_shmid64_ds`) are in `abi/abi.h`.
  Their times are low and high halves; the libc turns them into the public structures
  with a 64-bit `time_t`, as glibc does on 32-bit machines. `IPC_64` is accepted and
  ignored, as on asm-generic Linux.
- **Blocking** works like the rest of the kernel: register, `block()`, and the call runs
  again. Nothing changes before a call knows it will not wait, so a retry is always
  correct. A per-process record of what each process waits for gives EIDRM on the retry
  after a removal, the GETNCNT/GETZCNT counts, and "is a receiver waiting" for `mq_notify`.
  A process counts as waiting only while it is parked in that same call (its system call
  counter has not moved), so stale records never count.
- **Ids** are `seq * 32768 + index`, as on Linux. Each object knows its index and each table
  keeps a lowest-free hint, so id lookup, creation and removal are O(1). Key lookup scans
  the table (keyed objects are few). The tables grow by doubling and never shrink.
- **POSIX queues** keep messages in a binary heap (priority, then arrival), so send and
  receive are O(log n), and allocate each message on send, not the worst case at creation.
  The heap array grows on demand.
- **Memory.** wasm memory never shrinks, so everything `kernel/ipc.c` allocates (queues,
  messages, semaphore sets, undo records, heaps, per-user records) shares one budget,
  `IPC_MEM_MAX` = 16 MiB. Programs still see Linux's limits. Past the budget, msgget and
  semget fail with ENOSPC and the other calls with ENOMEM, the errors Linux gives when it
  runs out. Assumed by this session, reversible: change the constant.
- **Exit and close hooks.** `proc_exit` calls `ipc_proc_exit` (SEM_UNDO, registrations,
  wait records) before the descriptors close. `close(2)` calls `ipc_close_fd` for
  descriptors without an inode (queues), for the `mq_notify` rule.
- **`semctl` and wasm varargs.** On wasm32, clang passes a `union semun` through `...` as a
  pointer to a copy and a plain `int` as itself (checked in the compiled IR). Much real code
  passes an `int` for SETVAL. `sys/sem.h` has a macro that turns either into one 32-bit word
  (`__builtin_bit_cast`), so both work; `(semctl)(...)` still reaches the function, which
  reads a `union semun` as POSIX describes. Only with clang (our in-OS `cc` gets the plain
  function).

Shared files touched, one line each where possible: `abi/abi.h` (a new section at the
end), `kernel/syscall.c` (one `case` range and one line in `sys_close`), `kernel/proc.c`
(one line in `proc_exit`), `kernel/signal.c` (one line in `sig_kicked`), `kernel/kernel.h` (four prototypes), `tools/test.sh` (two rows),
`bin/kfuzz.c` (see section 7).

**When this branch meets `feat/syscalls-signals`:** take that branch's `kernel/signal.c`
whole. It has no `eintr_next`, so this branch's `ipc_call_ended(p)` line in `sig_kicked`
goes away. Then register the hook its SIGTAKE_EINTR step calls: `sig_hook_eintr[1] =
ipc_call_ended;` once at kernel start (slot 0 is the time area's). Check with ipctest's
"semtimedop cut short by a signal" and "the next semtimedop waits its own 40 ms".

## 4. Measurements

### Round trip of a 64-byte message between two processes

Best batch per round trip, first batch in brackets. Node: batches of 200, `ipcbench`.
Chromium: batches of 2000 (the clock ticks every 0.1 ms), two runs. Linux: the same
program built natively, for reference only (two processes on different cores of a
multi-core machine, which UC.OS never has).

| | UC.OS, Node (load 2.5) | UC.OS, Chromium run 1 / run 2 (load 1.5) | Linux native (load 1.4) |
|---|---|---|---|
| pipe | 1.65 us (11.0) | 4.00 / 3.55 us | 3.67 us |
| unix socket | 1.59 us (2.95) | 3.80 / 3.30 us | 5.01 us |
| POSIX queue | 1.76 us (3.70) | 3.95 / 3.90 us | 5.20 us |
| System V queue | 2.03 us (3.43) | 4.90 / 4.40 us | 4.45 us |
| System V semaphore (no data) | 1.84 us (2.99) | 4.60 / 4.50 us | 4.02 us |

A round trip is two switches between processes, and those dominate: even a semaphore
pair, which moves no data, costs about the same as a pipe. POSIX queues are within 7% of a
pipe under Node and within 10% in Chromium. System V queues cost about 23% more in both.
That table was measured before the timestamp change in section 4a, which removed most of
the System V calls' own cost. They were measured again on the commit (937081d) on
2026-12-04: section 10.5.

### One way: the child sends, the parent receives (microseconds per message, best of 3)

| | Node, 64 B | Node, 4096 B | Chromium, 64 B | Chromium, 4096 B |
|---|---|---|---|---|
| pipe (64 KiB buffer) | 0.15 | 0.30 | 0.13 to 0.14 | 0.58 to 0.59 |
| unix socket | 0.05 | 0.24 | 0.11 to 0.14 | 0.42 to 0.48 |
| POSIX queue, 10 deep (Linux's default) | 0.28 | 0.40 | 0.58 to 0.68 | 0.76 to 0.89 |
| POSIX queue, 128 deep | 0.16 | 0.35 | not run | not run |
| System V queue (16 KiB) | 0.27 | 0.81 | 0.39 to 0.41 | 1.62 to 1.90 |

One way, a queue's depth decides the cost: the sender is switched out each time the queue
fills. At 10 messages (the unprivileged ceiling) that is every 10 sends; at 128 a POSIX
queue matches a pipe for small messages and beats it for 4 KiB ones (Node). A System V
queue holds 16 KiB by default, so only 4 messages of 4 KiB.

### The cheap system call path

`tools/bench/ab.mjs`, Node, 10 alternating runs, `main` (b46a945) against this branch, load
2.6 to 3.5: every best figure equal within noise (getppid 8.12 / 8.16 ns, read 30.7 / 29.2,
write 13.9 / 13.9, pipe 62.1 / 54.3). The getppid median came out 5.9% higher on this
branch, but the compiled `syscall_pid` is the same instruction for instruction in both
kernels (only addresses, labels and function indices differ), so that is noise.
`kernel.wasm` grows from 149,783 to 167,004 bytes.

### 4a. Optimisations, before and after

All under Node, best of 20 batches; each old behaviour is kept behind a compile switch for
measuring against. The clock change: the two builds alternated three times (load 3.4). The
wake change: alternated twice (load 5.0), after a first set of three alternations at load
6.5 to 6.9 that did not count system calls (section 10.4).

**Timestamps without a call into JavaScript** (`-DIPC_CLOCK_EACH` gives the old way). Every
System V operation records a time (`stime`, `rtime`, `otime`, `ctime`); each read of the
wall clock was a call to the host's `epoch()`, about 70 ns (not timed alone: the figure is
sysbench's `clock_gettime` row, 71.6 to 71.9 ns best, a whole system call that reads the host
clock, section 10.4; the 0.10 us saved per pair below is what was measured). They are now the clock the host
reports at the process's last resume plus an offset taken once. Error: how long the process
has run since it resumed (under one 8 ms slice in practice), at one-second resolution.

| One process, no switch | before | after |
|---|---|---|
| `msgsnd` + `msgrcv`, 64 B | 0.20 to 0.21 us | 0.10 to 0.11 us |
| `mq_send` + `mq_receive`, 64 B (reads no clock) | 0.11 to 0.12 us | 0.11 us |
| `semop` +1, then `semop` -1 | 0.19 to 0.21 us | 0.09 to 0.11 us |

This answers why `msgsnd`+`msgrcv` cost three times the POSIX pair in the sysparity bench:
two clock reads.

**Waking only the semaphore waiters that can proceed** (`-DIPC_WAKE_ALL` gives the old
way). A change used to wake every process asleep on the set; each woke, retried and went
back to sleep. Now each sleeper's recorded wait (semaphore, amount, and what earlier
operations of its own call add) is checked first, at no extra memory. Measured as the
system calls made by 16 processes asleep on other semaphores of the set, during 4000 round
trips on two semaphores: 16,400 and 26,288 before, 0 after. The round-trip time with 16
sleepers did not come out better (1.6 us before, 2.1 to 3.0 us after, at load 5; with 1
sleeper 2.7 to 2.9 before, 1.8 to 2.2 after). Not explained; to be measured on a quiet
machine.

**Typed `msgrcv`** is a linear scan of the queue, as on Linux (`find_msg`): with the match
last, msgrcv plus msgsnd costs 0.4 to 1.0 us with 1 or 64 messages queued and 3.5 to 4.3 us
with 1024 (about 3 ns per message looked at; measured before the clock change, load 4.6;
on 937081d at load 3.4: 0.28 to 0.68 us and 2.6 to 2.9 us, section 10.5). With the default 16 KiB per queue a queue
holds at most 256 messages of 64 bytes, under a microsecond to scan. Not changed: an index
by type would add 8 bytes to every message (a second link, and a back link to unlink in
O(1)).

**Memory per queued message.** 96 bytes of kernel heap for a 64-byte message, both kinds:
the 12-byte header plus 64 bytes, plus the allocator's 8-byte header, rounded to 16. Linux's
`msg_msg` header alone is 48 bytes on 64-bit machines. Not changed.

### Copying between two memories

A 64 KiB pipe write plus read in one process: 1.36 us per 64 KiB copied (Node). Section 6
uses this figure.

## 5. Open: POSIX semaphores (an owner's choice)

Linux has no system call for them: glibc puts a counter in shared memory and waits with
`futex`. Neither exists across processes here. The options, with what a `sem_post` plus
`sem_wait` would cost (Node):

| Option | Uncontended (nobody waits) | Contended (two processes hand it back and forth) |
|---|---|---|
| A, on System V | measured: 0.09 to 0.11 us (two `semop` calls, after 4a) | measured: 1.8 to 2.2 us per round trip (the semaphore round trip of section 4) |
| B, private calls | not prototyped; one system call each, on the same blocking path as A, so expected no higher than A | expected the same as A: the switches dominate |
| C, futex over shared memory | not prototyped; no system call at all when nobody waits (an atomic operation in the program's memory, a few ns) | a futex wait and wake per hand-over (sys-threads, threads.md 5.4), plus the shared-memory mechanism's cost per switch (section 6) |


| Option | What it takes | Facts |
|---|---|---|
| A. On System V semaphores, in the libc | No kernel change. `sem_t` holds a semid; `sem_open` maps a name to a key through a file in `/dev/shm` | Works across `fork` (the id is copied). Differences from POSIX: `sem_unlink` would remove the semaphore for everyone at once (System V has no "until the last close"); an unnamed semaphore a process forgets to destroy stays until reboot. |
| B. New private calls | Kernel objects with names and reference counts, like the POSIX queues | Exact POSIX lifetime. Needs private syscall numbers, which only an owner can grant. |
| C. As glibc does | `mmap(MAP_SHARED)` of a `/dev/shm` file plus a futex keyed by the shared page | Waits on the memory and threads sessions (MAP_SHARED, process-shared futex). It is also what Linux programs running under `lx` would use, through their own glibc. |

## 6. Open: shared memory between processes (an owner's choice)

**Agreed with the memory session (2026-12-01):** System V `shmat` and `mmap(MAP_SHARED)` use
one segment object, owned by the memory area (memory.md D6, "Agreed with the IPC session"):
`seg_create`, `seg_attach` (the address from memory's allocator under its D1 B, or given by
the libc under D1 A; `shmat` with an address is a MAP_FIXED request, SHM_RND rounds to
SHMLBA = memory's D3 page size), `seg_detach`, `seg_put`, `seg_info` (nattch, atime, dtime,
lpid, updated by every attach and detach including fork and exec) and `seg_on_free` (IPC
frees the id at the last detach after IPC_RMID). IPC keeps the System V namespace: keys,
ids, permissions, `shmctl`, and IPC_RMID as "destroy at last detach". Which coherence
mechanism, and whether segment memory has a bound, are the owners' choices, listed in D6.
Option A below is D6's option C. The memory session measured `memory.copy` at 1.2 us per
64 KiB, about 18 us per MiB and 0.47 ms per 16 MiB, which replaces the extrapolation in A.

Facts that bound every option:

1. Each process is its own wasm instance with its own memory. Two memories cannot alias
   each other, and an instance's imported memories are fixed when it is instantiated.
2. C code cannot address a second memory: clang 23.1.1 stops with "Encountered an
   unlowerable load from the wasm_var address space" for a pointer in address space 1
   with `-mmultimemory` (checked on this machine).
3. Today exactly one process runs at a time, and it loses the CPU only by parking. The host
   tells the kernel at every park (`block_timeout`) and at every resume (`proc_resumed`),
   before any user code runs (`boot/host.mjs`, `makeBlock` and `run`).

| Option | How | Faithful to POSIX? | Cost | Needs |
|---|---|---|---|---|
| A. Copy at switches | The kernel keeps the segment. Each attached process has a copy at its `shmat` address. When a process resumes and the last writer to run was another attached process, the kernel copies the newest bytes over (holder to kernel to resumer). | Under fact 3, yes, as far as any process can observe, because no two processes ever run at once. Exceptions: two attachments of one segment in one process diverge; writes since the last park are lost if the process traps; it stops being true the day processes run in parallel (Workers). | Nothing while only one attached process runs. Two copies of the segment each time attached writers alternate: from the 1.36 us per 64 KiB above, about 2.7 us for 64 KiB (a round trip is 1.7 us), about 44 us for 1 MiB if the rate held (larger copies leave the caches; not measured). Memory: one copy per attacher plus the kernel's. | A hook in `proc_resumed` (one line in `kernel/proc.c`), detach on exec and copy on fork (`kernel/fork.c`), and a libc/kernel contract for `shmat` (the libc allocates the region, the kernel fills it). No build, host or browser change. Not prototyped: the costs are estimates from the copy rate. |
| B. Processes that share memory share one instance | Attaching processes run as threads of one address space | No for unrelated processes: they lose isolation from each other. | Like threads. | The thread model (threads session). |
| C. A second memory per segment | Every program imports N extra memories at start; a segment is one of them | No: C cannot use pointers into it (fact 2), only accessor calls, and segments must be chosen before the process starts (fact 1). | One call per access. | A compiler and toolchain change. |
| D. One shared memory for every process | A single address space OS: all processes in one SharedArrayBuffer at different addresses | Yes for shared memory; no isolation between any processes. | 4 GiB for everything together; `fork` as done today (copying the memory) no longer works. | The Worker path, COOP/COEP headers (WORKER-PROCESSES.md), a new process model. |
| E. Copy at explicit points | Bytes move only at `msync` or a system call | No: other processes see writes late. | Low. | Nothing. |

The memory session owns `mmap(MAP_SHARED)` and `shm_open`'s header; the threads session owns
the thread model that B and D depend on. Whatever is chosen, System V `shmat` and
`mmap(MAP_SHARED)` would use the same mechanism.

## 7. Tests

`bin/ipctest.c` (also builds on Linux: `cc -O2 -o ipctest bin/ipctest.c`):

| Run | Result (2026-12-01) |
|---|---|
| `node tools/run.mjs --init=/bin/ipctest` (root) | 141 checks, 0 failed |
| `node tools/run.mjs --init=/bin/init --args="/bin/ipctest"` (the desktop user: EACCES, EPERM and the unprivileged limits run) | 143 checks, 0 failed |
| native on Linux 7.2, as a normal user | 140 checks, 0 failed (the same expectations, minus the UC.OS-only budget and heap checks) |
| `ipctest fuzz SEED 20000` (3 workers, raw system calls, garbage pointers and arguments; a trap fails it, the kernel heap must come back to the byte) | seeds 1 to 14, 21 to 25 and 31 to 33: no trap, heap equal every time. On 2026-12-01 they ran on different states of the code; all 22 were run again on `937081d` on 2026-12-04 with the same result (section 10.6) |

Both `ipctest` runs are in `tools/test.sh`, so `make test` runs them. They include a
2000-round ping-pong between two processes, blocking and waking in every direction,
signals during waits, SEM_UNDO at exit, removal under waiters, and the heap check.

`bin/kfuzz.c` case 45 called random numbers below 600 as "unimplemented"; 180 to 197 are
now real, and `msgget(0, -1)` is IPC_PRIVATE with IPC_CREAT, which makes a queue that is
meant to outlive its creator. Seed 105 then failed with a 240-byte heap difference (twice).
The IPC numbers are now left out of case 45, as the file system calls were on 2026-11-26;
`kfuzz regress`: 7 seeds, PASS, ktest 344, 0 failed.

The suites in CLAUDE.md, on this branch: ktest 344 and 62, libctest 335, uconftest 66,
sh-tests 250, audio 37, nettest 89, router 24, platform 27, all 0 failed. The desktop
screenshots were not looked at (nothing graphical changed).

Not tested: RLIMIT_MSGQUEUE with more than one user at a time; `mq_notify` across
`fork()` (only `forktest` can fork); `dup2` over a queue descriptor (not a `close(2)`, so
the registration stays); Firefox and Safari.

## 8. Dependencies on other areas

- **Signals:** the libc's `siginfo_t` has no `si_value`; the `mq_notify` value is in
  `si_status`, which sits where Linux's `si_value` is. When `si_value` exists it will
  read correctly.
- **The shared `sleep_until` (found and reproduced here).** Every timed call kept its
  deadline in `proc->sleep_until`, and a restartable call keeps it while its handler runs,
  so a handler's own timed call took it over: `ipctest`'s "sleepshare" case (an
  `mq_timedreceive` with a 300 ms deadline, a SA_RESTART handler that sleeps 10 ms) slept
  268 ms in the handler on UC.OS and 10.2 ms on Linux. `kernel/ipc.c` no longer uses
  `sleep_until` (absolute deadlines are recomputed on every entry; `semtimedop`'s relative
  one lives in IPC's own record), and the case now sleeps 10.4 to 10.5 ms on UC.OS (Linux: 10.2 ms;
both in section 10.6). The general fix is on
  the other branches: sys-signals moves `sleep_until` aside while a handler runs
  (`feat/syscalls-signals`), sys-time gave nanosleep its own record (`feat/syscalls-time`).
  Traps met on the way: once a program has a handler, the libc makes a `sigtake` call
  between every wait and its retry, so "the next call is the retry" is wrong (an earlier
  build of this branch waited for ever in `semtimedop`); and a handler can run between a
  wake-up and the retry with the call going on afterwards (found by sys-signals), so
  counting calls is wrong too. The wait record now lives until the call ends: every return
  in `kernel/ipc.c` clears it, and `ipc_call_ended()` clears it when the signal path ends the
  call with EINTR (one line in `sig_kicked` on `main`'s signal path; at SIGTAKE_EINTR on
  `feat/syscalls-signals`). Checked by "semtimedop with a signal handler installed",
  "semtimedop cut short by a signal" and "the next semtimedop waits its own 40 ms".
  Still imperfect: a handler that calls `semtimedop` on the same set while an outer wait on
  it is interrupted sees the outer wait's record.
- **Threads:** SIGEV_THREAD for `mq_notify`; process-shared futexes for POSIX semaphores
  (option C); the thread model for shared memory options B and D.
- **Memory:** `mmap(MAP_SHARED)`, `shm_open`/`shm_unlink` in `sys/mman.h`.
- **Processes:** RLIMIT_MSGQUEUE is a constant (819200) until the kernel has rlimits.
- **Linux-only:** `mqueue` descriptors already work with `poll`, so epoll can watch them.
- **`lx`:** answers ENOSYS for 180 to 197 today. Passing them to the kernel needs layout
  conversions (riscv64's `long` is 8 bytes in `msgbuf`, `mq_attr`, `ipc64_perm`).

## 9. The "any distribution in the browser" goal

Distribution software uses System V IPC (PostgreSQL's semaphores, X11's MIT-SHM, older
daemons) and POSIX queues and semaphores (Python's `multiprocessing` uses `sem_open`).
Those programs run only through `lx` today, and `lx` does not pass these calls on. With the
kernel side done, the remaining work is the `lx` conversion layer (section 8), POSIX
semaphores (section 5), and shared memory (section 6), which X11, PostgreSQL and
`multiprocessing` all need.

## 10. How every number was made

Written on 2026-12-04 so that every figure in this file can be rerun. The scratchpad that
held the raw logs of 2026-12-01 was wiped by a reboot; the raw lines below were recovered
from the session's own transcript, where every command and its full output are kept, and
are quoted as they were printed.

### 10.1 Environment

| | |
|---|---|
| Machine | Intel Core i7-8665U (4 cores, 8 threads, 1.9 GHz base), 15 GiB RAM |
| System | CachyOS, Linux 7.2.8-2-cachyos x86_64 |
| Node | v26.10.0 (`node --version`, the same on 2026-12-01 and 2026-12-04) |
| Toolchain for wasm | clang 23.1.1, wasm-ld (LLD) 23.1.1 |
| Native builds | `cc` = GCC 16.2.1 20260810, `cc -O2`, no other flags |
| Chromium | 153.0.8010.52 (Arch Linux) on 2026-12-04, through `tools/browser.mjs` (headless). The version on 2026-12-01 was not recorded |
| Load | `uptime` was printed next to every run; other agent sessions were building and testing at the same time on 2026-12-01. On 2026-12-04 the load came from this session's own build just before |

### 10.2 Trees, commits and builds

- **This branch, 2026-12-01:** worktree `/home/slayer/Documents/ucdotos-wt/ipc`, uncommitted,
  built with `make B=build-ipc -j8` (Chromium also `make B=build-ipc dist`). The code
  changed during the day, so each number below names the time (UTC) of its run. The last
  change to kernel or libc code was at 02:21:50 UTC; the commit `937081d` (2026-12-03) is
  that tree, with only documents changed after it. Numbers taken before 02:21:50 come from
  an earlier state of the code.
- **This branch, 2026-12-04:** the commit itself, `937081d`, built fresh with
  `make B=build-ipc-937 -j8` and `make B=build-ipc-937 dist`.
- **Base for "before" in the cheap path (section 4):** a second worktree,
  `git -C /home/slayer/Documents/ucdotos worktree add --detach /home/slayer/Documents/ucdotos-wt/ipc-base main`
  (01:28 UTC), at `b46a945` "tests: fix three stale expectations (#53)", no patches, built
  with `make B=build-base` inside it.
- **Before and after in section 4a:** not the base tree. The same tree built twice, the
  old behaviour selected by a macro that only `kernel/ipc.c` reads:
  `make B=build-ipc-wakeall CFLAGS="-O2 -ffreestanding -nostdlib -fvisibility=hidden -Wall -Wextra -Wno-unused-parameter -DIPC_WAKE_ALL" -j8`
  and the same with `B=build-ipc-clock` and `-DIPC_CLOCK_EACH`. The optimisation flags are
  the Makefile's; the warning flags are written out because `CFLAGS` replaces the
  Makefile's `$(WARN)`.

### 10.3 What `ipcbench` does (`bin/ipcbench.c`)

All times come from `clock_gettime(CLOCK_MONOTONIC)` around a `noinline` loop
(docs/PERFORMANCE.md: V8 does not swap optimised code into a running loop). The partner
process is started with `posix_spawn` of `/bin/ipcbench` itself. Messages are 64 bytes
unless said otherwise.

| Row | Method | Statistic |
|---|---|---|
| round trip, KIND | the parent sends 64 bytes, the child sends them back. `rounds / batch` batches of `batch` round trips (Node: 2000 / 200 = 10 batches of 200; Chromium: `--rounds=20000 --batch=2000`, 10 batches of 2000). Pipe: two pipes. Unix socket: one stream socket both ways. POSIX queue: two queues, `mq_maxmsg` 10, `mq_msgsize` 8192. System V queue: one queue, type 1 out and type 2 back, default 16384 bytes. System V semaphore: a set of two, the child waits on 0 and posts 1, no data | best batch per round trip, and the first batch per round trip |
| one way, SIZE, KIND | the child sends `10 * batch` messages (Node 2000, Chromium 20000) of 64 or 4096 bytes; the parent times its reads from the first to the last. The child starts before the clock, so the first queue-full of messages is already there | best of 3 runs, per message |
| POSIX queue 128 deep | as one way, `mq_maxmsg` 128 and `mq_msgsize` 4096 (128 x (4096 + 16) bytes stays under RLIMIT_MSGQUEUE). Root only | best of 3 runs |
| copy of 64 KiB | one process, a pipe: 20 batches of 50 writes plus reads of 64 KiB; batch time / 100 is the time per 64 KiB copied (each write and each read is one copy between the process's memory and the kernel's). The 50 does not follow `--batch`, so in Chromium a batch lasts about 0.1 ms and the row shows the clock's step (1.000), not the copy | best of 20 batches |
| `--micro`: msgrcv type T + msgsnd, N queued | one System V queue with `msg_qbytes` raised to 1 MiB (root), N-1 messages of type 5 and one of type 3 last; each round takes the type 3 message (T = 3, or T = -3: the lowest type up to 3, which looks at the whole queue) and puts it back at the end. 20 batches of 200 rounds | best batch, per round |
| `--micro`: kernel bytes per queued 64-byte message | `sysinfo().bufferram` (the kernel heap in use) before and after 1000 sends into one queue, divided by 1000. System V: one warm-up send and receive first. POSIX: `mq_maxmsg` 1000 (root), 1000 sends and receives first so the heap array has grown | one run |
| `--micro`: msgsnd + msgrcv, mq_send + mq_receive, one process | one process sends 64 bytes and takes them back, no switch. 20 batches of 1000 pairs, the two kinds alternated within each batch loop | best batch, per pair |
| `--micro`: semop +1 then semop -1, uncontended | one semaphore, nobody waits. 20 batches of 1000 pairs | best batch, per pair |
| `--micro`: semaphore round trip, K others asleep | as the semaphore round trip, on a set of 2 + K; K extra processes each wait on their own semaphore of the set (20 ms nanosleep first so they are asleep). 20 batches of 200 round trips (4000 in all). With K > 0 a second row counts the system calls the K sleepers made during the 4000 round trips (`SYS_procinfo` syscall counters); every wake of a sleeper is one retry | best batch per round trip; calls as a total |

Native rows: the same source built with `cc -O2 -o ipcbench bin/ipcbench.c` and run as a
normal user on Linux, where the two processes run on different cores.

### 10.4 Each number in sections 4, 4a and 5, and where it came from

All runs on 2026-12-01 unless said otherwise; times UTC.

**Section 4, round trips and one way, Node column.** Run at 01:37:34 (load 2.51), state of
the code: before the wait-record, clock and wake changes. Command:
`node tools/run.mjs --build=build-ipc --init=/bin/ipcbench --`. One run. Raw output:

```
 01:37:34 up  2:00,  1 user,  load average: 2,51, 2,85, 2,65
  round trip, pipe, best                             1.65 us
  round trip, pipe, first batch                     10.98 us
  round trip, unix socket, best                      1.59 us
  round trip, unix socket, first batch               2.95 us
  round trip, POSIX queue, best                      1.76 us
  round trip, POSIX queue, first batch               3.70 us
  round trip, System V queue, best                   2.03 us
  round trip, System V queue, first batch            3.43 us
  round trip, System V semaphore, best               1.84 us
  round trip, System V semaphore, first batch        2.99 us
  one way, 64 bytes, pipe                            0.15 us/msg
  one way, 64 bytes, unix socket                     0.05 us/msg
  one way, 64 bytes, POSIX queue                     0.28 us/msg
  one way, 64 bytes, System V queue                  0.27 us/msg
  one way, 4096 bytes, pipe                          0.30 us/msg
  one way, 4096 bytes, unix socket                   0.24 us/msg
  one way, 4096 bytes, POSIX queue                   0.40 us/msg
  one way, 4096 bytes, System V queue                0.81 us/msg
  copy of 64 KiB between two memories (pipe)         1.36 us
  one way, 64 bytes, POSIX queue 128 deep            0.16 us/msg
  one way, 4096 bytes, POSIX queue 128 deep          0.35 us/msg
```

Two earlier Node runs at 01:27:56 (load 1.21) gave round trips of 2.05 to 2.59 us; they
were taken before `--batch` existed and before a rebuild, and are not used in the tables.

**Section 4, Chromium columns.** Runs at 01:28:32 and 01:28:33 (load 1.48 to 1.61), state
of the code: as the Node column, but before the copy row and the 128-deep row were added.
Command:
`Q="scale=1&cmdline=$(node -e 'console.log(encodeURIComponent("init=/bin/ipcbench -- --json --batch=2000 --rounds=20000"))')"; node tools/browser.mjs --build=build-ipc --query="$Q" --script=tools/bench/page-log.mjs`.
Two runs. Raw output, run 1 then run 2 (value only, us or us/msg):

```
row                                   run 1   run 2
round trip, pipe, best                4.000   3.550
round trip, unix socket, best         3.800   3.300
round trip, POSIX queue, best         3.950   3.900
round trip, System V queue, best      4.900   4.400
round trip, System V semaphore, best  4.600   4.500
one way, 64 bytes, pipe               0.130   0.135
one way, 64 bytes, unix socket        0.110   0.135
one way, 64 bytes, POSIX queue        0.575   0.680
one way, 64 bytes, System V queue     0.390   0.410
one way, 4096 bytes, pipe             0.590   0.575
one way, 4096 bytes, unix socket      0.415   0.475
one way, 4096 bytes, POSIX queue      0.760   0.890
one way, 4096 bytes, System V queue   1.620   1.895
```

A first Chromium run at 01:28:15 with batches of 200 gave figures in steps of 0.5 us (the
0.1 ms clock over 200 round trips); that is why `--batch` was added, and it is not used.

**Section 4, Linux native column.** Run at 01:28:07 (load 1.40):
`cc -O2 -o ipcbench-native bin/ipcbench.c; ./ipcbench-native`. One run. Raw: pipe 3.67,
unix socket 5.01, POSIX queue 5.20, System V queue 4.45, System V semaphore 4.02 us (best
batch).

**Section 4, the percentages.** POSIX queue against pipe: Node 1.76 / 1.65 = 1.07;
Chromium 3.95 / 4.00 and 3.90 / 3.55 = 0.99 and 1.10. System V queue against pipe: Node
2.03 / 1.65 = 1.23; Chromium 4.90 / 4.00 = 1.23 and 4.40 / 3.55 = 1.24.

**Section 4, the cheap system call path.** Run at 01:29:33 to 01:31:23 (load 2.58 to 3.51):
`node tools/bench/ab.mjs --a=/home/slayer/Documents/ucdotos-wt/ipc-base:build-base --b=/home/slayer/Documents/ucdotos-wt/ipc:build-ipc --runs=10 --mode=node`.
`ab.mjs` runs `/bin/sysbench --json` from each tree, alternating A, B, A, B, ten runs each,
and prints best, median and worst of each row. A is `main` at `b46a945`, B this branch at
that time. Raw output:

```
row             unit    A best   A med  A worst  |  B best   B med  B worst  med B/A
getppid         ns        8.12    9.22     11.4  |    8.16    9.77     11.4  1.059
read            ns        30.7    35.2     41.6  |    29.2    34.7     42.5  0.985
write           ns        13.9    15.7     18.8  |    13.9    16.1     19.5  1.021
pipe            ns        62.1    65.8     98.1  |    54.3    62.4     75.5  0.948
open_close      ns         127     154      206  |     127     149      178  0.968
stat            ns        96.8     112      150  |    91.6     110      124  0.978
clock_gettime   ns        71.9    86.0      108  |    71.6    81.6      100  0.950
spawn_wait      us        51.4    64.8     80.1  |    51.0    65.2     75.5  1.006
spawn_sh        us        70.7    93.4      117  |    76.3    93.1      108  0.997
```

The kernel sizes are `stat -c %s` of `build-ipc/kernel.wasm` (167004) and
`ipc-base/build-base/kernel.wasm` (149783) at 01:37:40. The B tree changed after this run
(wait records, clock, wake, `ipc_call_ended`); the A/B was not repeated on `937081d`.

**Section 4a, timestamps.** Run at 02:18:52 (load 3.41), state of the code: after the wake
change, before `ipc_call_ended`. Builds `build-ipc-clock` (old) and `build-ipc` (new),
alternated three times:
`node tools/run.mjs --build=$b --init=/bin/ipcbench --args=--micro`, keeping the rows
"msgsnd + msgrcv 64 bytes, one process", "mq_send + mq_receive 64 bytes, one process",
"semop +1 then semop -1, uncontended". Raw output (those three rows, us):

```
build-ipc-clock: 0.20 0.12 0.19
build-ipc:       0.10 0.11 0.09
build-ipc-clock: 0.20 0.11 0.21
build-ipc:       0.11 0.11 0.11
build-ipc-clock: 0.21 0.12 0.21
build-ipc:       0.10 0.11 0.09
```

**Section 4a, waking only the waiters that can proceed.** Run at 02:06:06 (load 5.05),
state of the code: after the wake change. Builds `build-ipc-wakeall` (old) and `build-ipc`
(new), alternated twice, `--micro`, rows "semaphore round trip, K others asleep" and the
sleepers' call count for K = 16. Raw output:

```
build-ipc-wakeall:  1 asleep 2.85 us   16 asleep 1.60 us   sleepers' calls 26288
build-ipc:          1 asleep 2.20 us   16 asleep 3.03 us   sleepers' calls     0
build-ipc-wakeall:  1 asleep 2.69 us   16 asleep 1.58 us   sleepers' calls 16400
build-ipc:          1 asleep 1.79 us   16 asleep 2.10 us   sleepers' calls     0
```

(The printed label of the count line said "16 of 16 others asleep" and came out under the
1-sleeper line, because the count is printed before the round-trip row it belongs to; the
count is for K = 16.) An earlier set at 02:05:40 to 02:05:45 (load 6.52 to 6.88), three
alternations without the count, gave for 0 / 1 / 16 asleep: old 6.23 / 5.94 / 5.02,
6.27 / 5.61 / 4.89, 6.04 / 4.39 / 4.60 us; new 6.68 / 5.71 / 6.36, 6.41 / 5.44 / 6.86,
3.53 / 3.04 / 3.56 us. At that load the times say nothing either way.

**Section 4a, typed msgrcv, and memory per message.** Runs at 01:58:11 (load 4.63), two
runs, state of the code: before the clock and wake changes. `--micro`. Raw output (run 1,
run 2, us): type 3 with 1 queued 0.96, 1.01; type -3 with 1 queued 0.67, 0.40; type 3 with
64 queued 0.80, 0.54; type -3 with 64 queued 0.74, 0.50; type 3 with 1024 queued 4.28,
3.76; type -3 with 1024 queued 3.84, 3.50. Kernel bytes per queued 64-byte message: 96.00
for both kinds in both runs. "About 3 ns per message": (3.5 - 0.5) us / 1023 messages.
The 96 bytes: `struct smsg` and `struct mqmsg` are 12 bytes, plus 64, plus the
allocator's 8-byte header is 84, rounded up to 96.

**Section 4, copying between two memories.** The 01:37:34 run above, row "copy of 64 KiB".
Section 6 uses it: 2 x 1.36 = 2.7 us for 64 KiB; 2 x 16 x 1.36 = 43.5 us for 1 MiB.

**Section 5, option A.** Uncontended: the "after" figures of the timestamp table above
(0.09 to 0.11 us). Contended: three runs at 02:07:02 (load 3.00), row "semaphore round
trip, 0 others asleep": 1.88, 1.89, 2.18 us. The same three runs printed the uncontended
pair at 0.19 us, before the clock change.

**Corrections made on 2026-12-04 after checking against the raw output:**

| Where | Was | Now | Why |
|---|---|---|---|
| Section 4, one way, Chromium, pipe 64 B | 0.13 | 0.13 to 0.14 | run 2 was 0.135 |
| Section 4, one way, Chromium, pipe 4096 B | 0.58 | 0.58 to 0.59 | runs were 0.590 and 0.575 |
| Section 4a, method line | "the two builds alternated three times (load 3 to 5)" | three times for the clock (load 3.4), twice for the wake (load 5.0) | the wake count comes from a run with two alternations |
| Section 4a, `epoch()` cost | "about 70 ns" | the same, with its source | it is the `clock_gettime` system call row, not a timing of `epoch()` alone |
| Section 4a, typed msgrcv with 1 or 64 queued | 0.5 to 1.0 us | 0.4 to 1.0 us | run 2 gave 0.40 for type -3 with 1 queued |
| Section 6, option A, 1 MiB | about 45 us | about 44 us | 2 x 16 x 1.36 = 43.5 |
| Section 8, sleepshare after the fix | 10.2 ms on UC.OS | 10.4 to 10.5 ms on UC.OS, 10.2 ms on Linux | 10.2 was the native Linux line of the 01:49:35 run; UC.OS printed 10.4 and 10.5 ms on 2026-12-04 (section 10.6) |
| Section 4, last paragraph | "the round trips were not measured again since" | points to section 10.5 | measured again on the commit |

### 10.5 The same benchmark on the commit, 2026-12-04

`937081d`, `make B=build-ipc-937`, run at 05:10 UTC with the load at 3.4 (raised by the
build just before; nothing else was running). Node: two runs of
`node tools/run.mjs --build=build-ipc-937 --init=/bin/ipcbench` and two of
`... --args=--micro`. Chromium: two runs of the `tools/browser.mjs` command in 10.4 with
`--build=build-ipc-937`. Values in us (us per message for one way):

| Row | Node run 1 | Node run 2 | Chromium run 1 | Chromium run 2 |
|---|---|---|---|---|
| round trip, pipe | 2.36 (14.22) | 2.53 (14.80) | 3.40 | 3.45 |
| round trip, unix socket | 2.27 (4.70) | 2.23 (4.00) | 3.20 | 3.10 |
| round trip, POSIX queue | 2.37 (4.79) | 2.46 (7.75) | 3.15 | 3.20 |
| round trip, System V queue | 2.49 (3.66) | 2.60 (4.00) | 3.45 | 3.40 |
| round trip, System V semaphore | 2.41 (4.28) | 4.64 (6.09) | 3.90 | 3.25 |
| one way 64 B: pipe / socket / POSIX / System V | 0.22 / 0.07 / 0.42 / 0.27 | 0.41 / 0.15 / 0.55 / 0.28 | 0.130 / 0.090 / 0.450 / 0.195 | 0.110 / 0.085 / 0.455 / 0.210 |
| one way 4096 B: pipe / socket / POSIX / System V | 0.47 / 0.34 / 0.57 / 0.91 | 0.47 / 0.35 / 0.66 / 1.73 | 0.470 / 0.385 / 0.690 / 1.205 | 0.495 / 0.370 / 0.705 / 1.155 |
| POSIX queue 128 deep, 64 B / 4096 B | 0.21 / 0.48 | 0.24 / 0.47 | 0.235 / 0.460 | 0.210 / 0.465 |
| copy of 64 KiB | 1.89 | 2.41 | 1.000 (the clock's step) | 1.000 (the clock's step) |

| `--micro` row (Node) | run 1 | run 2 |
|---|---|---|
| msgrcv type 3 / -3 + msgsnd, 1 queued | 0.35 / 0.35 | 0.68 / 0.62 |
| msgrcv type 3 / -3 + msgsnd, 64 queued | 0.59 / 0.28 | 0.33 / 0.30 |
| msgrcv type 3 / -3 + msgsnd, 1024 queued | 2.76 / 2.64 | 2.93 / 2.63 |
| kernel bytes per 64-byte message, System V / POSIX | 96 / 96 | 96 / 96 |
| msgsnd + msgrcv, one process | 0.14 | 0.14 |
| mq_send + mq_receive, one process | 0.15 | 0.18 |
| semop +1 then -1, uncontended | 0.12 | 0.13 |
| semaphore round trip, 0 / 1 / 16 asleep | 2.32 / 3.62 / 2.54 | 2.34 / 2.13 / 2.62 |
| sleepers' system calls during 4000 round trips, 1 / 16 asleep | 0 / 0 | 0 / 0 |

Under Node the round trips are 23 to 43% above the 2026-12-01 table (best of run 1 against
best of 01:37:34), at a higher load (3.4 against 2.5), with a larger spread (the semaphore
round trip went from 2.41 to 4.64 us between two runs); the one-process pairs are 0.12 to
0.18 us against 0.09 to 0.11. The Chromium round trips are 4 to 30% below the 2026-12-01
ones. Not explained; the load had just been raised by this session's own build. They are
given as they came out, not in place of the tables above. A run on a quiet machine, with
several runs per build, is what would settle it.

### 10.6 The tests: what they check and how they were run

**`ipctest`** (`bin/ipctest.c`, 145 `CHECK`s in the source; which ones run depends on the
user and the system) is one program with three parts, run in one process with helpers
started by `posix_spawn` of itself:

- POSIX queues: name rules, limits, attributes, priority order, EMSGSIZE, EAGAIN, EFAULT
  on a full queue, `poll`, timeouts (relative to now, past, bad timespec), a blocked
  receiver and a blocked sender woken from another process, `mq_notify` (signal, EBUSY,
  value, used once, not sent while a receiver waits, dropped on closing a duplicate),
  `mq_unlink` lifetime, RLIMIT_MSGQUEUE, and the "sleepshare" case of section 8.
- System V queues: keys and IPC_PRIVATE, every kind of type selection, E2BIG and
  MSG_NOERROR, `msg_qbytes`, a blocked reader that a wrong type leaves asleep, IPC_RMID
  under a waiter (EIDRM), EINTR with SA_RESTART, MSG_INFO and MSG_STAT, permissions.
- System V semaphores: limits, SETVAL through the macro and through the function, all or
  nothing, ERANGE, EFBIG, E2BIG, timeouts with and without a handler, a timeout cut short
  by a signal followed by a fresh one, wait for zero, GETNCNT and GETZCNT, partial posts,
  `{+1, -3}` in one call, SEM_UNDO at exit, IPC_RMID under a waiter, a 2000-round
  ping-pong between two processes, IPC_STAT and IPC_SET, SEM_INFO, the 16 MiB budget
  (ENOSPC, then room again), and at the end that the kernel heap is back to its size
  from before (after a warm-up of 256 objects, because the id tables never shrink).

Commands, each from the worktree:

| Run | Command | 2026-12-01 (last run, on the code of `937081d`, 02:22 UTC) | 2026-12-04 (on `937081d`, 05:11 UTC, load 2.7) |
|---|---|---|---|
| as root (pid 1) | `node tools/run.mjs --build=B --init=/bin/ipctest` | 141 checks, 0 failed | 141 checks, 0 failed |
| as the desktop user (uid 1000, started by init) | `node tools/run.mjs --build=B --init=/bin/init --args="/bin/ipctest"` | 143 checks, 0 failed | 143 checks, 0 failed |
| natively on Linux, normal user | `cc -O2 -o ipctest bin/ipctest.c && ./ipctest` | 140 checks, 0 failed (02:22:08) | 140 checks, 0 failed |
| every suite of CLAUDE.md plus both rows above | `make B=B test` (runs `tools/test.sh`) | all 11 rows ok | all 11 rows ok: ktest 344 and 62, libctest 335, uconftest 66, sh-tests 250, audio 37, nettest 89, router 24, platform 27, IPC 141 and 143 |

The desktop user runs more checks than root because the EACCES, EPERM and unprivileged
limit checks run only without root, and the budget and heap checks run in both. The
sleepshare line printed by these runs: UC.OS 10.4 ms (`build-ipc`, 05:08) and 10.5 ms
(`build-ipc-937`, 05:19); Linux 10.2 ms (01:49:35 and 05:18).

**`ipctest fuzz SEED N`**: three worker processes (seeds `SEED*3`, `+1`, `+2`) each make N
random IPC system calls through the raw syscall entry (`__syscall6`), with ids picked from
those they made, -1, 0 or a random number, garbage pointers, sizes and flags; at most 16
objects each; no random queue names. Workers ignore SIGUSR1 and SIGUSR2. A worker killed by
any signal other than the supervisor's SIGKILL, or exiting non-zero, counts as crashed. A
worker still running after 30 s + N/10 ms is killed and counted as "stuck and killed": a
random semaphore wait nobody posts is a legitimate way to sleep for ever, so this is not a
failure. Before the run, 1024 queues and 1024 sets are made and removed so the id tables
have grown; afterwards everything left is removed through MSG_STAT_ANY and SEM_STAT_ANY,
and the kernel heap (`sysinfo().bufferram`) must equal the value from before. Command:
`node tools/run.mjs --build=B --debug --init=/bin/ipctest --args="fuzz SEED 20000"`.

| Seeds | 2026-12-01 | 2026-12-04 on `937081d` |
|---|---|---|
| 1 to 10 | 01:20:11, an early state (before the budget, the wait records and the later fixes): crashed 0, heap 14127728 equal, stuck 2, 2, 2, 1, 0, 1, 0, 2, 0, 0 | crashed 0 each; heap 14168896 -> 14168896 each; stuck and killed 2, 2, 2, 1, 0, 1, 0, 2, 0, 0 |
| 11 to 14 | 01:34:46, crashed 0, heap 14158624 equal, stuck 0, 1, 2, 0 | crashed 0, heap equal, stuck 0, 1, 2, 0 |
| 21 to 25 | 02:19 to 02:21 (before `ipc_call_ended`), crashed 0, heap 14168864 equal, stuck 0, 0, 1, 0, 1 | crashed 0, heap equal, stuck 0, 0, 1, 0, 1 |
| 31 to 33 | 02:22:33, the code of `937081d`, crashed 0, heap 14168864 equal, stuck 0, 2, 0 | crashed 0, heap equal, stuck 0, 2, 0 |

The first runs of seeds 1 to 8 on 2026-12-01 (01:09 to 01:14) failed: workers trapped in
the libc's conversions, the heap grew from id table doubling and random queue names, and
workers blocked for ever. Those were faults of the fuzzer, fixed in the fuzzer (raw system
calls, the warm-up, bounded creation, no random names, the watchdog), and the seeds were
run again.

**`kfuzz regress`**: `node tools/run.mjs --build=B --init=/bin/kfuzz --args=regress` replays
kfuzz's kept seeds (`bin/kfuzz.c`, `regression[]`: seeds 1 to 6 with 2000 iterations and 4
workers, seed 105 with 20000 iterations and 4 workers) in one boot, then runs ktest once.
Before the case-45 change, seed 105 failed with a 240-byte heap difference (01:25:59 and
01:26, twice). After it: PASS at 01:26:59, 01:34:46, 02:19 and 02:22:33 on 2026-12-01, and
at 05:18 on 2026-12-04 on `937081d`, each time with "ktest: 344 checks, 0 failed".

Raw output of the 2026-12-04 run (`make B=build-ipc-937 test`, the fuzz seeds, kfuzz and the
native run, in that order; first and last lines of each part):

```
 05:11:43 up 10:03,  1 user,  load average: 2,68, 1,70, 0,91
  ok    kernel   : ktest: 344 checks, 0 failed
  ...
  ok    IPC      : ipctest: 141 checks, 0 failed
  ok    IPC, as the desktop user: ipctest: 143 checks, 0 failed
all suites passed
ipctest fuzz: seed 1, 20000 calls x 3, crashed 0, stuck and killed 2, kernel heap 14168896 -> 14168896
  ...
ipctest fuzz: seed 33, 20000 calls x 3, crashed 0, stuck and killed 0, kernel heap 14168896 -> 14168896
ktest: 344 checks, 0 failed
kfuzz regress: 7 seeds, PASS
  info  handler nanosleep(10 ms) took 10.2 ms; mq_timedreceive returned -1 (Connection timed out) after 300.2 ms
ipctest: 140 checks, 0 failed
 05:18:54 up 10:10,  1 user,  load average: 0,84, 1,03, 0,89
```

## 11. WASM-first review

Asked by the owner on 2026-12-04: the kernel and its system calls are meant to be designed
for WebAssembly from the start. This lists every part of this branch that carries a Linux
mechanism over without adapting it to wasm, with what it costs and what a wasm-first
version would look like. Facts only; nothing here was changed. Line numbers are in
`937081d`.

The wasm facts the entries rely on:

- Each process has its own wasm memory. The kernel reaches it only through that process's
  copy shim, a small module that imports the kernel's memory and the process's memory and
  does `memory.copy` between them (`boot/host.mjs` `SHIM`; `kernel/proc.c:12-19`). The
  kernel can call any process's shim, not only the current one's (`procs[pid].copy_in`,
  `copy_out`, set in `kernel/proc.c:207`). No shim imports two process memories.
- `memory.copy` checks both ranges before it writes anything: an out-of-range copy writes
  nothing. The shim checks the range itself and returns an error (`cfdffc8`).
- wasm memory grows and never shrinks. A memory object that nothing references any more is
  freed by the engine.
- A call that must wait returns -ERESTARTSYS; the host suspends the program's stack with
  JSPI and resumes it on a wake, and the call runs again from the start
  (ARCHITECTURE.md). A wake is a stack resume plus a full second entry.
- A signal reaches a program only when it next enters the kernel.
- C code cannot address a second memory (section 6, fact 2).

### Things carried over from Linux

| # | What | Where | Why it does not fit wasm | What it costs | What a wasm-first version would look like |
|---|---|---|---|---|---|
| 1 | **Store and forward through the kernel.** Every message is copied from the sender's memory into a kernel allocation, kept there, and copied out to the receiver, even when a receiver is already waiting | `kernel/ipc.c:253-255` (msgsnd), `:290-292` (msgrcv), `:787-789` (mq_timedsend), `:812-814` (mq_timedreceive) | It is Linux's `msg_msg` model, where kernel memory is the only memory both sides can reach. Here the kernel can write into any process's memory directly through that process's shim, so a waiting receiver's buffer is reachable at send time. Linux itself hands a message straight to a waiting receiver (`pipelined_send` in `ipc/msg.c` and `ipc/mqueue.c`); this branch does not | Per message: one `kmalloc` and one `kfree`, two copies and 96 bytes of kernel heap for 64 bytes while queued. Measured: a send plus a receive in one process costs 0.10 to 0.11 us (section 4a); a copy costs about 1.36 us per 64 KiB, so 2.7 us of copying for two 64 KiB copies, 0.34 us for an 8 KiB System V message. Against a round trip of 1.7 to 2.0 us the copies matter only for large messages; the allocation and the extra wake (row 2) are paid on every message | When a receiver is parked on the queue and its request fits, the sender's call copies the message from its own memory into a kernel scratch buffer and out through the receiver's shim, writes the receiver's result, and wakes it so its resume returns at once: no allocation, no queue entry. With a shim that imported two process memories it would be one `memory.copy` from sender to receiver (no such shim exists; it would be one more module instance per pair or per call). Storage only when nobody waits |
| 2 | **Wake everyone, everyone retries.** A send or receive wakes every process waiting on the queue; each one resumes, runs the whole call again, and all but one go back to sleep | `kernel/ipc.c:261`, `:298`, `:304`, `:345`, `:795`, `:820` (`wq_wake`) | On Linux a woken task that loses the race costs a context switch. Here each wake is a JSPI stack resume and a full new entry into the kernel (checks, permission, lookups), and for `semop` the operation array is copied in again (`:420`, up to 500 x 6 bytes) | Not measured for queues. For semaphores the same pattern cost 16,400 to 26,288 extra system calls by 16 sleepers during 4000 round trips (section 4a), before `sem_wake` was changed | Wake only as many waiters as can proceed, as `sem_wake` already does for semaphores (`:373-386`), and complete their operation for them (row 1), so a resume returns without a second pass |
| 3 | **Kernel memory for queued data never comes back** | `kernel/ipc.c:37-50` (`IPC_MEM_MAX`, `ipc_alloc`) | Linux frees message memory back to the system. wasm memory cannot shrink, so the kernel's memory grows to the highest total ever queued and stays there. The 16 MiB budget bounds it but does not give it back | Up to 16 MiB of the kernel's memory kept for the rest of the session after one burst of messages (the budget). Not measured in practice | (a) Each queue's messages in its own wasm memory object, dropped when the queue is removed so the engine frees it. The kernel cannot address it from C, so it would be reached through shim functions like the copy shim (one more module instance per queue). (b) One ring buffer per queue, allocated at creation at the size Linux already charges for (`:707-708`) and reused: the memory still never shrinks, but nothing is allocated per message and nothing fragments |
| 4 | **One allocation per message with a linked header** | `struct smsg` `kernel/ipc.c:218`, `struct mqmsg` `:581` | Copied from Linux's per-message allocation. On top of the 12-byte header the kernel allocator adds 8 bytes and rounds to 16 | 96 bytes of kernel heap for a 64-byte message, 20 more than the 76 the data and header need (measured, section 4a); a `kmalloc` and `kfree` per message inside the 0.10 to 0.11 us pair | A per-queue ring (row 3 b) with an 8-byte record header, and for POSIX queues a heap of offsets into the ring |
| 5 | **Two shim calls where one would do.** `user_ok` asks the process's shim for its memory size before every copy out, so that a fault does not lose the message; and System V type and text go out in two copies | `kernel/ipc.c:248`, `:290-292`, `:772`, `:812` | On Linux a fault part way through a copy is possible, so the range must be proved first. Here `memory.copy` writes nothing when out of range and the shim reports it, so checking each copy's result before the message is taken off the queue gives the same guarantee. The kernel keeps `type` apart from the text (`struct smsg`), while the user's buffer has them side by side | One extra call into the shim (`mem_pages`) per send and receive, and a second `copy_out` per `msgrcv`. Not measured alone; inside the 0.10 to 0.11 us pair | Copy, check the result, then dequeue; keep the type just before the text in kernel memory so one `memory.copy` moves both |
| 6 | **System V semaphores live in the kernel, so every operation is a system call** | `kernel/ipc.c:357-466` | Linux does the same for System V; its fast path for POSIX semaphores is an atomic on memory both processes map, plus `futex` only to sleep. wasm has atomics and `memory.atomic.wait32` / `notify`, but only on a shared memory, and processes here do not share one | 0.09 to 0.11 us for a +1 and -1 pair with nobody waiting (two calls, section 4a), against an atomic in the program's own memory (a few ns; not measured here) | A counter in memory shared between the processes, changed with wasm atomics, the kernel used only to sleep and wake: option C of section 5, which needs shared memory (section 6). System V's own rules (SEM_UNDO, atomic arrays, GETNCNT, permissions) still need the kernel |
| 7 | **`mq_notify` sends a signal** | `kernel/ipc.c:756-763` | SIGEV_SIGNAL is how Linux tells a process asynchronously. Here a signal is seen only when the process next enters the kernel, so a process that is computing learns of the message no sooner than at its next system call | Delay until the next system call; not bounded and not measured | The event is already a readable descriptor: queue descriptors work with `poll` (`:652-657`). A wasm-first design would make that the main path (as epoll on a queue descriptor is on Linux) and keep SIGEV_SIGNAL for POSIX programs |
| 8 | **Absolute timeouts read the host clock on every entry** | `kernel/ipc.c:108` (`host_epoch`), `:112` (`host_now`) | A call into JavaScript, which Linux does not have. The timestamps were already moved off it (`now_sec`, `:57-65`, section 4a); the timeouts were not | About 70 ns per timed call that is about to wait (the estimate of section 4a), not per message | The same as `now_sec`: the clock the host reports at each resume plus an offset taken once |
| 9 | **Linux's 32-bit structure layouts**, with every time split in two 32-bit halves, and a conversion in the libc to the public structures with a 64-bit `time_t` | `abi/abi.h` (IPC section), `libc/src/ipc.c:15-24` and the `*_STAT`/`IPC_SET` paths | Required by decision 8 (Linux-shaped calls). wasm32 has native 64-bit integers, so the split exists only for the asm-generic 32-bit layout | A second structure and a field-by-field copy per `msgctl`/`semctl`/`shmctl` status call; times kept as 32-bit seconds in the kernel (they run out in 2106). Negligible | A layout with 64-bit times end to end, which would differ from Linux's 32-bit asm-generic one |
| 10 | **System V shared memory assumes processes can share memory** | `kernel/ipc.c:888` (ENOSYS), `libc/src/ipc.c:111-131` | The whole model (attach a segment at an address, all attachers see each write) assumes one physical memory mapped into several address spaces. Separate wasm memories cannot alias | Not built | The options are section 6 (copy at switches, one instance per sharing group, a second memory per segment, one shared memory for all, copy at explicit points). The segment object is agreed with the memory area |

### Already adapted to wasm on this branch

- Timestamps without a host call per operation (`now_sec`, `kernel/ipc.c:57-65`).
- Only the semaphore waiters that can proceed are woken (`sem_wake`, `:373-386`).
- One budget for all IPC memory, because wasm memory never shrinks (`:37-50`); it bounds
  row 3 but does not solve it.
- `semctl` and wasm32 varargs: the `sys/sem.h` macro passes a `union semun` and a plain
  `int` the same way (section 3).
- Wait records do not depend on counting calls, which the libc's `sigtake` between a park
  and its retry would break (section 8).

### Not wasm questions, left out of the table

The linear scan for typed `msgrcv` (`:278-283`), the linear key and name lookups (`:152-155`,
`:673-676`) and the scan of all processes in `undo_clear_sem` (`:407-411`) are algorithm
choices that cost the same on any machine; their numbers are in section 4a.


