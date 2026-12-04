# Limit enforcement prototype (RLIMIT_NOFILE, RLIMIT_NPROC, RLIMIT_CPU)

A throwaway change to the kernel that enforces three resource limits. It was written on
2026-12-01 to measure what enforcing them would cost, for the owners' choice in
`docs/syscalls/processes.md` section 5.3. It is **not** part of the kernel: nothing in the
build reads this directory, and the branch enforces no limit. Whether to enforce any limit
is still an owner decision.

Files:

| File | What it is |
|---|---|
| `limit-enforcement.patch` | the kernel change, 51 lines, against `kernel/proc.c` and `kernel/syscall.c` |
| `enftest.c` | a behaviour check written on 2026-12-04, after the fact (see "Behaviour") |
| `README.md` | this file |

## 1. What each part does, and why it is written that way

### 1.1 RLIMIT_NOFILE (two hunks)

`fd_alloc` in `kernel/proc.c` searches for a free descriptor only below
`min(soft limit, NFD)` instead of below `NFD` (64). `sys_dup3` in `kernel/syscall.c`
refuses a target descriptor at or above the soft limit with `EBADF`.

Why:
- `fd_alloc` is the one place every new descriptor comes from: `open`, `openat`, `pipe`,
  `socket`, `accept`, `dup` and `fcntl(F_DUPFD)` all call it. One compare there covers all
  of them, with no new state.
- `dup2` and `dup3` do not go through `fd_alloc` (the caller names the slot), so they
  need their own check. Linux answers `EBADF` there, so the prototype does too.
- Lowering the limit below descriptors that are already open leaves them open, as Linux.
  The prototype does nothing about them, which is the same behaviour.
- The comparison is done on `u64` so that an infinite limit (`~0`) needs no special case.

### 1.2 RLIMIT_NPROC (one hunk)

In `proc_spawn` (`kernel/proc.c`), before a slot is taken: when the parent is not root and
permissions are enforced (`vfs_enforce >= 2`), count the live and zombie processes whose
real uid is the parent's, and fail with `EAGAIN` when the count reaches the parent's soft
limit.

Why:
- Linux counts processes per real uid, zombies included until they are reaped, and
  compares against the limit of the process that forks. The count here includes the parent
  itself, as Linux's per-user counter does.
- Root is exempt, as Linux exempts privileged processes. `vfs_enforce >= 2` is the same
  condition `may_admin()` in `kernel/resource.c` uses: below level 2 every process is
  treated as privileged.
- A scan of 64 slots instead of a per-user counter: no new state to keep correct on every
  exit, setuid and reap, and 64 slots cost little next to a spawn (about 50 us).
- **Left out:** `sys_pclone` in `kernel/fork.c` (fork, `fork_call`) and exec after a
  set-user-ID change (Linux checks both). The record shows `kernel/fork.c` was saved
  before the edit together with the other two files, but never changed. No reason was
  written down at the time. The behaviour check confirms the gap (section 3).

### 1.3 RLIMIT_CPU (one hunk)

In `slice_over` (`kernel/syscall.c`), the time-slice check that runs on every 256th system
call: when the soft limit is not infinite, add the process's accounted CPU time and the
run in progress. At the hard limit, send `SIGKILL` and stop the call (`kick_ret =
-ERESTARTSYS`, return 1, the path a signal kill already uses). At the soft limit, send
`SIGXCPU` (24; `abi/abi.h` has no name for it, so the number is written out) with code
`0x80` (`SI_KERNEL`, as Linux).

Why:
- `slice_over` already reads the clock (`host_now()`). Putting the check after that read
  adds no clock read, and the fast path of `syscall_pid` is not touched at all.
- With no limit set, the whole cost is one load and one compare every 256th call.
- The CPU time used is the same sum `cpu_at()` in `kernel/resource.c` computes for
  `getrusage` and `times`, so the limit and the reported usage agree.
- A program that loops without any system call is never checked. That is the known limit
  of preemption at system call boundaries on wasm, not something the prototype can fix.

## 2. How to apply and build it

The patch was re-created on 2026-12-04 against the branch tip and applies cleanly there:

```sh
# a separate worktree or copy of the repository, never the shared tree
git checkout e93861a            # feat/syscalls-processes, "docs: record the counts behind the kfuzz stall"
git apply research/prototypes/limit-enforcement/limit-enforcement.patch
cp research/prototypes/limit-enforcement/enftest.c bin/enftest.c   # only for the behaviour check
make B=build-limits
node tools/run.mjs --build=build-limits --init=/bin/enftest
```

To undo: `git apply -R research/prototypes/limit-enforcement/limit-enforcement.patch` and
delete `bin/enftest.c`.

A comparison with the same tree without the patch (the method used on 2026-12-01):

```sh
make B=build-nolimits                                  # in a tree without the patch
node tools/bench/ab.mjs --a=TREE_WITHOUT:build-nolimits --b=TREE_WITH:build-limits --runs=10 --mode=node
```

`ab.mjs` runs `/bin/sysbench --json` from each side alternately (A, B, A, B, ...) and
prints the best, median and worst of every row for both sides and the ratio of the
medians, B over A.

## 3. Behaviour (checked on 2026-12-04, never checked before)

On 2026-12-01 only the cost was measured. On 2026-12-04, while writing this file, the
patch was applied to a private copy of `e93861a`, built as `B=build-processes-enf2`, and
checked with `enftest.c`. The "Linux" column comes from the Linux manual pages
(`getrlimit(2)`, `fcntl(2)`, `dup(2)`, `fork(2)`), not from a run on Linux.

| Check | Linux | Prototype | Same? |
|---|---|---|---|
| soft `NOFILE` 16, `dup` until it fails | last descriptor 15, then `EMFILE` | last 15, then `EMFILE` | yes |
| `fcntl(0, F_DUPFD, 20)` with soft limit 16 | `EINVAL` | `EMFILE` | **no** |
| `dup2(0, 20)` with soft limit 16 | `EBADF` | `EBADF` | yes |
| `open` after closing, below the limit | a descriptor | a descriptor | yes |
| child, `CPU` soft 1 s, hard 2 s, spinning on `getppid` | `SIGXCPU` at 1 s, `SIGKILL` at 2 s | killed by signal 9 after 2,000 ms of CPU | outcome yes, path no (next row) |
| `SIGXCPU` caught in 1.5 s of CPU, soft 1 s, hard 10 s | 1 (then one per second) | the child never got past 1 s; killed by `SIGKILL` at 10 s | **no** |
| uid 1000, `NPROC` 1, `spawn` | `EAGAIN` | `EAGAIN` | yes |
| uid 1000, `NPROC` 1, `fork_call` (clone) | `EAGAIN` | succeeded | **no** |

The same build passed `ktest` (344 checks, 0 failed), `proctest` (102, 0 failed; 106 with
`--admin`) and `libctest` (335, 0 failed). None of them sets a limit low enough to hit it.

**The `SIGXCPU` defect, measured.** With a temporary debug print in the private copy
(removed afterwards; the patch file does not contain it), the child with soft 1 s and hard
10 s received 3,317,355 `SIGXCPU` sends between 1 s and 10 s of CPU, and its main loop
made no progress after 1 s. The cause: `sig_send` calls `sig_kick`, which moves the
process's call counter so that its next system call takes the slow path. The slow path
runs `slice_over` again, the CPU time is still above the soft limit, so `SIGXCPU` is sent
again, on every call. Linux sends `SIGXCPU` once at the soft limit and then once per
second. A version that matched Linux would need to remember when the next `SIGXCPU` is due
(one more field per process, 8 bytes as a `double`). This was not changed: the patch is
kept as it was measured.

**The `F_DUPFD` difference:** `fd_alloc` returns `EMFILE` when its search range is empty.
Linux checks `F_DUPFD`'s argument against the limit first and answers `EINVAL`. A matching
version would compare the argument in `fcntl` before calling `fd_alloc`.

**The cost numbers below were taken with no limit set** (sysbench sets none). The cost of
the CPU check when a limit is set (a few floating point operations every 256th call) was
not measured.

## 4. How each number in `processes.md` section 5.3 was produced

All numbers come from one run of `tools/bench/ab.mjs`, on 2026-12-01 at 02:34 to 02:38
UTC, recorded in the session's log:

```sh
cd /home/slayer/Documents/ucdotos-wt/processes
node tools/bench/ab.mjs --a=.:build-processes2 --b=.:build-processes-enf --runs=10 --mode=node
```

- **A** = `build-processes2`: the branch without the patch (`kernel.wasm` built at 02:20:48
  UTC, 156,806 bytes).
- **B** = `build-processes-enf`: the branch with the patch (`kernel.wasm` built at
  01:34:05 UTC, 157,041 bytes, and its own `initrd.tar` built at 01:34:26 by a full
  `make B=build-processes-enf`).
- 10 runs per side, alternating. Each run boots the machine under Node and runs
  `/bin/sysbench --json`, which prints one value per row: the best of its timed batches
  inside that run (`bin/sysbench.c`). `ab.mjs` reports, per side, the best, median and worst of the 10 values.
- Machine: Intel Core i7-8665U (4 cores, 8 threads, 1.9 GHz base, frequency scaling on),
  15 GiB RAM, CachyOS Linux, Node under the same user. The Node version was not recorded
  that day; it is v26.10.0 on 2026-12-04. Load average just before the run 1.36, just after
  2.06. Other agent sessions were working on the same machine; what they ran at that moment
  is not recorded.

The full output:

```
row             unit    A best   A med  A worst  |  B best   B med  B worst  med B/A
getppid         ns        8.75    8.99     10.1  |    8.74    8.89     9.23  0.989
read            ns        32.2    34.8     35.9  |    32.1    33.0     35.0  0.949
write           ns        14.2    15.1     16.2  |    14.2    15.3     15.7  1.014
pipe            ns        57.4    61.4     64.5  |    55.4    57.4     61.7  0.934
open_close      ns         126     136      145  |     126     142      147  1.041
stat            ns        97.1     107      111  |    96.4     107      125  0.998
clock_gettime   ns        71.8    75.5     79.3  |    71.5    77.1     81.4  1.021
spawn_wait      us        51.3    60.2     63.2  |    51.7    58.7     63.0  0.975
spawn_sh        us        81.9    91.7     96.8  |    88.2    90.8     93.5  0.991
```

How each quoted number maps to it:

| Quoted in 5.3 | Row | What it is |
|---|---|---|
| `RLIMIT_NOFILE`: "open + close best 126 / 126 ns, median +4%" | `open_close` | best A / best B; "+4%" is the median ratio B/A, 1.041. The `pipe` row, which also allocates descriptors through `fd_alloc`, and the `read` row moved the other way (0.934, 0.949): the medians are noise at this level |
| `RLIMIT_NPROC`: "spawn + wait best 51.7 / 51.3 us" | `spawn_wait` | best B / best A. **The order is reversed** compared with the other two rows (A is 51.3, B is 51.7). Section 3.2 of `processes.md` quotes the same pair in the A / B order ("spawn 51.3 / 51.7 us") |
| `RLIMIT_CPU`: "getppid 8.75 / 8.74 ns" | `getppid` | best A / best B |

Section 3.2's sentence about the prototype ("every row's best equal within 2%, medians
within the noise in both directions: pipe 0.93, read 0.95, open + close 1.04, spawn 0.98")
comes from the same table.

## 5. What can and cannot be reconstructed exactly

- **The kernel change: exactly.** The edits were made with a script of exact text
  replacements, and that script is in the session's log twice (01:02 and 01:33 UTC on
  2026-12-01, identical replacements). Re-running it on `e93861a` on 2026-12-04 found every
  anchor exactly once. `limit-enforcement.patch` is the result.
- **The binary that was measured: not exactly.** On 2026-12-01 the edits were applied to
  the uncommitted working tree for one build and then reverted (a copy of each file was
  taken first, restored right after, and a search confirmed no trace of the patch was
  left). That working tree was never committed in that state. It differed from `e93861a`
  at least by these later changes, all known from the log: `getpriority(PRIO_PROCESS)`
  became a direct lookup, `times` stopped reading the clock, `proctest` got its `bench`
  mode, and documentation. None of these is on a path sysbench measures, but the
  measured `kernel.wasm` (157,041 bytes) is not the one this patch builds today (157,181
  bytes; the branch without the patch is 156,806 bytes, so the patch adds 375 bytes).
- **A is not exactly the branch either:** `build-processes2` was built at 02:20 from the
  working tree of that moment, before the last edits that went into `9eae419`.
- **The Node version and the other load on the machine** during the measurement were not
  recorded.

## 6. Decisions along the way

In the order they were taken, from the session's log:

1. **Prototype only, not on the branch** (01:02). Whether to enforce limits is an owner
   decision, so the code was built in a separate build directory to measure, and the
   sources were restored at once.
2. **Three limits, not all sixteen.** These three are the ones the kernel can see and stop
   at one existing point each. `RLIMIT_AS` and `RLIMIT_DATA` cannot be enforced by the
   kernel (a program grows its memory with `memory.grow`, with no system call), `STACK` is
   fixed at link time, `FSIZE` belongs to the files area, and the others have nothing to
   enforce yet (section 5.3).
3. **The first build was only the kernel** (01:02: `make ... build-processes-enf/kernel.wasm`
   with the image copied from the main build). It was never measured.
4. **Rebuilt in full at 01:33** "so the cost comparison matches this version": the review
   fixes had changed `kernel/proc.c` in the meantime. This is the build that was measured.
5. **The comparison was made against `build-processes2`, not `build-processes`** (02:34).
   The log does not say why. `build-processes2` was the build the other measurements of
   that hour used (`proctest bench` at 01:49). The two sides differ in more than the patch
   (section 5). None of the known differences is on a path sysbench measures, but no run
   was made against a tree that differs only by the patch.
6. **Only cost was measured on 2026-12-01.** The behaviour check in section 3 and the
   two defects it found are from 2026-12-04.
