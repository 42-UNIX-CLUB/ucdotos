# IPC system calls: POSIX message queues, System V IPC, shared memory

Area: IPC (branch `feat/syscalls-ipc`, 2026-12-01). Code: `kernel/ipc.c`, `libc/src/ipc.c`,
`libc/include/mqueue.h`, `libc/include/sys/{ipc,msg,sem,shm}.h`. Tests: `bin/ipctest.c`.
Measurements: `bin/ipcbench.c`.

Every number below was measured on this machine (8 cores, Linux 7.2, Node 26, headless
Chromium through `tools/browser.mjs`) with other sessions building at the same time. The
load average is given with each table.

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
the System V calls' own cost; the round trips were not measured again since.

### One way: the child sends, the parent receives (microseconds per message, best of 3)

| | Node, 64 B | Node, 4096 B | Chromium, 64 B | Chromium, 4096 B |
|---|---|---|---|---|
| pipe (64 KiB buffer) | 0.15 | 0.30 | 0.13 | 0.58 |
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

All under Node, best of 20 batches, the two builds alternated three times (load 3 to 5);
each old behaviour is kept behind a compile switch for measuring against.

**Timestamps without a call into JavaScript** (`-DIPC_CLOCK_EACH` gives the old way). Every
System V operation records a time (`stime`, `rtime`, `otime`, `ctime`); each read of the
wall clock was a call to the host's `epoch()`, about 70 ns. They are now the clock the host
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
last, msgrcv plus msgsnd costs 0.5 to 1.0 us with 1 or 64 messages queued and 3.5 to 4.3 us
with 1024 (about 3 ns per message looked at). With the default 16 KiB per queue a queue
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
| A. Copy at switches | The kernel keeps the segment. Each attached process has a copy at its `shmat` address. When a process resumes and the last writer to run was another attached process, the kernel copies the newest bytes over (holder to kernel to resumer). | Under fact 3, yes, as far as any process can observe, because no two processes ever run at once. Exceptions: two attachments of one segment in one process diverge; writes since the last park are lost if the process traps; it stops being true the day processes run in parallel (Workers). | Nothing while only one attached process runs. Two copies of the segment each time attached writers alternate: from the 1.36 us per 64 KiB above, about 2.7 us for 64 KiB (a round trip is 1.7 us), about 45 us for 1 MiB if the rate held (larger copies leave the caches; not measured). Memory: one copy per attacher plus the kernel's. | A hook in `proc_resumed` (one line in `kernel/proc.c`), detach on exec and copy on fork (`kernel/fork.c`), and a libc/kernel contract for `shmat` (the libc allocates the region, the kernel fills it). No build, host or browser change. Not prototyped: the costs are estimates from the copy rate. |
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
| `ipctest fuzz SEED 20000` (3 workers, raw system calls, garbage pointers and arguments; a trap fails it, the kernel heap must come back to the byte) | seeds 1 to 14, 21 to 25 and 31 to 33: no trap, heap equal every time |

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
  one lives in IPC's own record), and the case now sleeps 10.2 ms. The general fix is on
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
