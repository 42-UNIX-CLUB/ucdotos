# File system calls: the files area

Part of the syscall parity work of 2026-12-01 (eight areas, one branch each). This file
covers the `files` area on branch `feat/syscalls-files` (commit `eb33f6c`, pull request
#84): every call in the area, its status, how it is built, what was measured and exactly
how, how it is tested, what is left for the owners to choose, and where the area does not
fit WebAssembly yet (section 7).

The numbers were measured on 2026-12-01 and 2026-12-03 under Node on one shared laptop,
while other sessions were building and testing. Section 3.0 gives the machine, the
versions, the base commits and the build directories; each measurement says its command,
its run count, which statistic it reports and the load; the raw output is in appendix A.
Treat the timings as noisy. Nothing here was run in a browser. Section 8 lists what was
corrected on 2026-12-04, when every number was checked against the raw output.

## 1. Status of every call

| Call or feature | Status | Where |
|---|---|---|
| `sendfile` (71) | done. Source: a regular file (any destination), a pipe (any destination), or any other readable file into a pipe or a regular file. A socket or terminal source into a socket or terminal gives `EINVAL` (a short write there would lose bytes already read). | `kernel/fileio.c` |
| `copy_file_range` (285) | done: regular files only, `EINVAL` for overlapping ranges of one file, flags must be 0 | `kernel/fileio.c` |
| `splice` (76), `tee` (77), `vmsplice` (75) | done. `SPLICE_F_NONBLOCK` makes only the pipe side non-blocking, as on Linux; `MOVE`, `MORE`, `GIFT` are accepted hints | `kernel/fileio.c`, `kernel/pipe.c` |
| `pselect6` (72) | done, with the signal mask and the time-left write-back. `select` and `pselect` in the libc now use it. `fd_set` has Linux's 1024 bits (was 32) | `kernel/fileio.c`, `libc/src/fileio.c` |
| `socketpair` (199) | done for `AF_UNIX`, `SOCK_STREAM`. `SOCK_DGRAM` and `SOCK_SEQPACKET` give `EINVAL`: unix datagram sockets are not built | `kernel/sock.c` |
| `accept4` (242) | done | `kernel/fileio.c` |
| `recvmmsg` (243), `sendmmsg` (269) | done for unix stream sockets. Only the first message may wait (see 2.4); the timeout is accepted and never used | `kernel/fileio.c` |
| `fadvise64` (223), `readahead` (213), `sync_file_range` (84) | done: argument checks as Linux, no work (the file system is in memory). `sync_file_range` with `WAIT_AFTER` waits for the store, which is more than Linux promises | `kernel/fileio.c` |
| `close_range` (436) | done, with `CLOSE_RANGE_CLOEXEC`; `CLOSE_RANGE_UNSHARE` is accepted (a descriptor table is never shared) | `kernel/fileio.c` |
| `openat2` (437) | done, with every `RESOLVE_*` flag | `kernel/fs_sys.c`, `kernel/vfs.c` |
| named FIFOs | done: `open` waits for the other side as POSIX says, `O_NONBLOCK` and `O_RDWR` as Linux, hangup only after a writer came and went | `kernel/pipe.c` |
| `F_GETPIPE_SZ`, `F_SETPIPE_SZ` | done: power-of-two sizes from 4 KiB, up to 1 MiB for users and 16 MiB for root (assumed: Linux lets root go further) | `kernel/pipe.c` |
| `F_DUPFD_QUERY` | done | `kernel/fileio.c` |
| `FIONREAD`, `FIONBIO`, `FIOCLEX`, `FIONCLEX` | done for every file (regular files: bytes from the offset to the end; pipes, unix sockets, ptys: bytes queued) | `kernel/fileio.c` and each driver |
| `SEEK_DATA`, `SEEK_HOLE` | done, as on a file system without holes: data from the offset to the end, the hole at the end | `kernel/syscall.c` |
| `POLLRDHUP` on unix sockets | done (for epoll, asked by the linux-only area) | `kernel/sock.c` |
| terminal ioctls | added: `TIOCINQ`, `TIOCOUTQ`, `TIOCSPTLCK`, `TIOCGPTLCK`, `TIOCGPTPEER`, `TIOCEXCL`, `TIOCNXCL`, `TIOCGEXCL`, `TIOCNOTTY`, `TIOCGETD`, `TIOCSETD`, `TIOCGSID`, `TCGETS2`, `TCSETS2` (and W2, F2), `TCSBRKP`, `TIOCSBRK`, `TIOCCBRK` | `kernel/tty.c` |
| `isatty` | fixed: it asks `TCGETS`, as glibc does. `/dev/null` is no longer a terminal. The boot console is not one either now (it never answered `TCGETS`, which the shell already used) | `libc/src/unistd.c` |
| `mount` (40), `umount2` (39), `pivot_root` (41) | `EPERM` for a caller without privilege, as Linux; `umount2` with unknown flags `EINVAL`; root gets `ENOSYS`. No mount table: see 4.3 | `kernel/fileio.c` |
| libc | `sendfile` (`sys/sendfile.h`), `copy_file_range`, `splice`, `tee`, `vmsplice`, `close_range`, `posix_fadvise`, `readahead`, `sync_file_range`, `pselect`, `socketpair`, `accept4`, `sendmmsg`, `recvmmsg`, `posix_openpt`, `grantpt`, `unlockpt`, `ptsname`, `ptsname_r`, `glob`/`globfree` (`glob.h`), `ftw`/`nftw` (`ftw.h`, with `FTW_CHDIR`, `FTW_DEPTH`, `FTW_PHYS`, `FTW_MOUNT`) | `libc/src/fileio.c`, `glob.c`, `ftw.c` |
| sparse files | not built. Options with numbers in 4.1 | |
| `F_GETOWN`, `F_SETOWN`, `F_SETSIG`, `O_ASYNC` | not built: `EINVAL`, and `F_SETFL` drops `O_ASYNC`. Options in 4.5 | |
| `F_GETLEASE`, `F_SETLEASE`, `F_NOTIFY` | not built (`EINVAL`) | |
| `TIOCSTI`, `TIOCPKT`, modem lines | not built (`ENOTTY`) | |
| `GLOB_BRACE`, `GLOB_TILDE`, `FTW_ACTIONRETVAL` | not built (GNU extensions) | |

Offsets and lengths that Linux passes in two registers on a 32-bit machine are one 32-bit
argument here (`fadvise64`, `readahead`, `sync_file_range`), the convention `pread64`
and `fallocate` already use. Offsets passed by pointer (`sendfile`, `copy_file_range`,
`splice`) are 64-bit, as on Linux. The libc's `off_t` is 32 bits; `sendfile` converts.

## 2. How it is built

### 2.1 Moving bytes without the program

Every file's `read` and `write` take a program address and copy through the process's
copy functions (`cur->copy_in`, `copy_out`, `mem_pages`: the multi-memory shim).
`kio_rw()` in `kernel/fileio.c` swaps those three for kernel ones for the length of one
call. The same `read` or `write` then works on a kernel address. Nothing on the ordinary
path changes (no new branch in `copy_from_user`), and every kind of file is a source or a
destination with no code added to it.

On top of that, a regular file's bytes (`inode->data`) or a pipe's ring go straight to
the other file's `write`, or the other file's `read` fills the ring. Each byte is copied
once, with no bounce buffer. The helpers that touch the ring are in `kernel/pipe.c`
(`pipe_splice_out`, `pipe_splice_in`). Two cases use a kernel buffer: a file sent into
itself (its buffer may move while it grows), and a non-regular, non-pipe source into a
regular file (a write there never waits, so nothing read can be lost).

Blocking: a call that has moved nothing and would wait returns `-ERESTARTSYS` and is run
again from the start, as every blocking call is. A call that has moved something and
would then wait returns the count instead. One call moves at most 16 MiB (`XFER_MAX`,
assumed: about 2 ms of copying, inside a time slice); callers loop, as they must on Linux
too. Change `XFER_MAX` to change it.

### 2.2 Pipes

The ring size is a power of two, so the index is a mask. A write of at most `PIPE_BUF`
(4096) bytes goes in whole or waits (POSIX; it used to be split when the room was
short). `POLLOUT` now means at least `PIPE_BUF` bytes of room, as Linux's one free page.
An emptied ring starts again at the front, which gives splice longer runs. The cases
that wait are out of line, so the common read and write stay small (measured in 3.2).

### 2.3 Named FIFOs

A FIFO is the same pipe object hung on its inode (`inode->priv`). It gets a buffer when
the first side opens and loses it, with any unread bytes, when the last side closes, as
on Linux. The small object stays until the inode is freed (`fifo_release`).

`open` waits for the other side. A blocked call is run again from the start when it
wakes, so a waiting open is remembered per process (`fwait[pid]`: inode, side, the other
side's open count, the system call count, the credentials generation) instead of being
counted in the pipe. A waiter counts while it sleeps and has made no system call since,
the test the record locks use. An open that a signal ends with `EINTR` therefore leaves
nothing behind: fiotest checks that a writer then gets `ENXIO`. While a waiter is between
being released and its retry, a read or write that would see "no writer" or "no reader"
waits 20 ms and looks again (`PEER_POLL_MS`), so a reader does not see end of file before
the writer it was paired with has finished opening.

### 2.4 Things that differ from Linux

- `recvmmsg` and `sendmmsg`: only the first message may wait; the others are taken or
  sent only if that is possible at once. A call that waits is run again from the start,
  so waiting on message 3 would send or take messages 1 and 2 twice. Without
  `MSG_WAITFORONE` Linux waits for all `vlen`. The timeout is never used. Changing this
  needs per-call state that survives a retry.
- A new pseudo-terminal starts unlocked. On Linux a new master is locked until
  `unlockpt`. `term` never calls `unlockpt`, so locking by default would break it until
  it does. `TIOCSPTLCK` works both ways. Owners: keep this, or lock by default and add
  `unlockpt` to `term` (4.6).
- A locked or exclusive slave fails to open with `ENOENT` (from `dev_open`), where Linux
  says `EIO` or `EBUSY`.
- `socketpair`: datagram and seqpacket unix sockets give `EINVAL`; Linux has them.
- `sendfile` from a socket or terminal into another socket or terminal gives `EINVAL`.
- `pselect6` leaves a mask swapped by an earlier interrupted call to the kick path in
  `signal.c`. The signals area has replaced that path (`sig_mask_begin`, `sig_mask_end`,
  `left_uaddr`, on `feat/syscalls-signals`); at the merge `sys_pselect6` should use those
  three, as their `ppoll` does. `ppoll` itself (its mask, its time left, its
  `sigsetsize` check) is theirs.


### 2.5 A kernel bug found on the way

**The bug.** The kernel fuzzer, with the new `files` case, killed init with `SIGHUP`.
`hangup()` in `kernel/tty.c` worked out the terminal's session from "the first running
process whose group is the foreground group". After a pid was reused, a stale foreground
group number named a process of init's session, and init got the hangup. On Linux the
session is the terminal's own. Fixed: the pty records its session when its foreground
group is set (`TIOCSPGRP`: `t->sid = cur->sid`), and hangup uses that. The old search is
only the fallback for a terminal whose group was never set.

**How it was found** (2026-12-01, `build-files-new` with the branch as it was before the
fix, command `node tools/run.mjs --build=build-files-new --init=/bin/kfuzz --args="705 20000 files"`,
4 workers, 20,000 calls each, one run at a time, timeout 300 to 600 s; load average 1.82
at 01:19, not recorded at the other times):

| When | Runs | Result |
|---|---|---|
| 01:18 | 1 | no verdict (no `kfuzz: PASS` or `FAIL` line) |
| 01:22, with `--debug`, in a loop of seeds 702, 704, 705 | 3 of seed 705 | no verdict in all 3 (also 1 of 3 of seed 704); loop stopped by hand |
| 01:34, with `--debug` | 1 | verdict not recorded |
| 01:35, temporary print when pid 1 exits | 3 | 2 ended with pid 1 exiting with code 257 (256 + `SIGHUP`), 1 PASS |
| 01:36, temporary print in `hangup()` too | 3 | 2 ended the same way, 1 PASS |
| 01:42, print of the session chosen | 1 of a loop of 4 | ended the same way; the print showed the session chosen was init's (1) while the caller's was 7; loop stopped by hand |
| 01:54, after the fix, prints removed | 4 | 4 PASS |

So before the fix: no verdict in 9 of the 11 runs whose end was recorded, and every one
of the 5 that had the print ended with init killed by `SIGHUP`. After: 4 of 4. Then seeds
701 to 711 with `files` (one run each, `timeout 110`): all PASS except 710, see 6.

**The kfuzz stall of the processes branch, measured with this fix** (2026-12-03). The
processes branch's new kfuzz case 61 made some runs end with no verdict
(`docs/syscalls/processes.md` section 3.1 on that branch; the time session traced part of
it to a pty hangup reaching the supervisor). To see whether this fix removes it:

- Two private detached worktrees of `feat/syscalls-processes` at `e93861a`, made with
  `git worktree add --detach`: `proc-base` (unchanged) and `proc-hup` (the three lines of
  the fix and nothing else: `int sid;` in `struct pty`, `t->sid = cur->sid` at
  `TIOCSPGRP`, `int session = t->sid;` at the top of `hangup()`).
- Built with `make B=build-pb -j8` and `make B=build-ph -j8`.
- Command, the one in processes.md: `node tools/run.mjs --build=build-pb|build-ph --init=/bin/kfuzz --args="SEED 20000 p=4"`
  (ktest after the run), seeds 7001, 7003, 7005, 7009, 8 rounds each, so 32 runs per
  build. Loop order: round, then seed, then `pb` and `ph` one after the other, so the two
  builds alternate; 4 runs at a time; `timeout 300` each. Verdict: a line starting with
  `kfuzz: PASS` or `kfuzz: FAIL`. Load average was not recorded (8 logical processors,
  other sessions active).

| Build | No verdict | PASS | FAIL | Fuzz phase, shortest to longest |
|---|---|---|---|---|
| processes as it is (`proc-base`) | 8 of 32 | 24 | 0 | 54.8 to 65.8 s |
| processes + this fix (`proc-hup`) | 0 of 32 | 32 | 0 | 55.8 to 70.7 s |

The 8 runs without a verdict: 7001 rounds 5 and 6, 7005 rounds 3, 6 and 7, 7009 rounds 3,
6 and 7. All 8 ended with node exiting (code 0), none hung; the last line of 7 of them is
a worker "killed by signal 11", of one the "heap ... after setup" line. Fisher's exact
test, two-sided, 8 of 32 against 0 of 32: p = 0.0048 (computed as 2 x C(32,8) / C(64,8)).
Not tested: other seeds, the time branch's kfuzz, a browser. The time session's 2 stalls
in 30 runs with a no-op `SIGHUP` handler were not seen in these 32 runs; 32 may be too few.

**A negative result first** (2026-12-03, same day): 120 runs of seeds 7, 8 and 5 with
`--args="SEED 2000 p=4"` (ktest after), 60 on this branch (`build-files-new`) and 60 on
`main` (`b46a945`, a new build `make B=build-base-kf -j8` in the `files-base` worktree),
each 30 with 6 runs at a time and 30 one at a time, `timeout 120`: no run stalled; the
longest fuzz phase took 5.7 s. These runs use each tree's own kfuzz, which has no
processes case 61, which is why they could not show the stall. Some runs failed one ktest
check after the fuzzing, the timing check "a spinning process is preempted (parent sleeps
40 ms, wakes on time)": branch 5 of 30 with 6 at a time and 2 of 30 one at a time; main 3
of 30 and 0 of 30. Every other check passed in those runs. 2 of 30 against 0 of 30 is too
few to tell the trees apart.

### 2.6 Merging with main

Checked on 2026-12-04 by reading `main` at `28d5f5c` and with
`git merge-tree --write-tree origin/main eb33f6c`. Nothing here was built or run.

- Conflicts: `kernel/tty.c`, `CLAUDE.md`, `docs/DEVELOPMENT.md`, `docs/STATUS.md`.
- The `kernel/tty.c` conflict comes from #70 ("Ctrl+C stops a loop of short programs"),
  not from #72. #70 adds `int session` to `struct pty`, set at `TIOCSPGRP` only while the
  caller's session leader lives, and cleared by `tty_pid_gone()` when that pid is freed;
  it uses it in `kill_foreground()`. This branch adds `int sid` at the same place, set at
  `TIOCSPGRP` without that check, and uses it in `hangup()`. The two fields mean the same
  thing; a merge needs one of them.
- #72 ("kfuzz: the supervisor outlives a hangup") changes only `bin/kfuzz.c` and merges
  without a conflict. It and this branch's `tty.c` fix solve different halves of the
  stall, and a merge should keep both: #72 makes the supervisor ignore `SIGHUP` while its
  workers run, which covers a hangup that rightly reaches its session (a worker in that
  session set the terminal's foreground group); the `tty.c` fix stops the kernel from
  choosing a wrong session from a stale group number, which can hit any session, init's
  included, kfuzz or not. With #72 alone the kernel bug stays; with the fix alone a
  supervisor in the terminal's own session still gets the hangup.
- #73 ("large files keep their contents outside kernel memory") changes what
  `inode->data` means: for a file of 256 KiB or more it is the table of arena chunks, and
  the bytes are in separate memories (`IS_ARENA(i)`, `kernel/arena.c`). Two parts of this
  branch assume the bytes are at `inode->data`: `reg_send()` in `kernel/fileio.c` reads
  `i->data + *pos` directly (sendfile, copy_file_range and splice from a regular file),
  and `kio_rw()` runs a file's own write with kernel copy functions, while main's
  `reg_write()` for an arena file takes a direct per-process shim to the arena
  (`arena_one`, `arena_write_n` with `user` 1) that would read the kernel address as a
  process address. After a plain merge, a large file as source or destination of these
  calls would move wrong bytes. A merge has to route both through `arena_read` and
  `arena_write` with `user` 0. Derived from reading the code, not tested.
- Main's arenas also change sections 3.4 and 4.1: a large file written and removed now
  gives its memory back. The 3.4 numbers are from `main` before #73.

## 3. Measurements

### 3.0 Environment, base trees, builds

- Machine: Intel Core i7-8665U (4 cores, 8 threads), 15 GiB of memory, Linux
  7.2.8-2-cachyos. Shared: up to seven other sessions were building and testing at the
  same time. Load averages below are the one-minute figure from `uptime`, printed before
  and after a run where the command did so.
- Versions, read on 2026-12-04: Node v26.10.0, clang 23.1.1, LLD 23.1.1, GNU Make 4.4.1.
  No update between 2026-12-01 and 2026-12-04 is known, but the versions were not read on
  the days of the runs.
- Every program ran under Node with `tools/run.mjs` (console only, the kernel and the
  program in one Node process).

| Name | Tree | Commit | Built with | Used for |
|---|---|---|---|---|
| `build-files` | the `files` worktree before any change | `b46a945` (`main` on 2026-12-01) | `make B=build-files -j6`, 00:52, 27.6 s | "main" in 3.1 |
| `build-files-new` | the `files` worktree, the branch | `eb33f6c` in the end; earlier, the uncommitted tree of that moment | `make B=build-files-new -j6`, rebuilt by every `make ... test`; kernel last rebuilt 02:11 | "branch" in 3.1, 3.3, tests, kfuzz |
| `build-base` | `files-base`: `git worktree add --detach .../files-base main` | `b46a945` | `make B=build-base -j6 PROGS="pipebench"` | "main" in 3.2 |
| `build-files-pb` | the `files` worktree with `pipebench.c` (later `sparsebench.c`) copied into `bin/` | the branch at 02:09 to 02:12 | `make B=build-files-pb -j6 PROGS="pipebench"`, later `PROGS="sparsebench"` | "branch" in 3.2; 3.4 and 4.1 |
| `build-base-kf` | `files-base` | `b46a945` | `make B=build-base-kf -j8` | "main" in the negative kfuzz result of 2.5 |
| `build-pb`, `build-ph` | `proc-base`, `proc-hup` (2.5) | `e93861a`, `e93861a` + 3 lines | `make B=build-pb -j8`, `make B=build-ph -j8` | the stall A/B of 2.5 |

The benchmark programs that are not in a test suite are kept in
`research/prototypes/files/` with the reason for each choice; `fiotest`'s bench mode is in
`bin/fiotest.c`.

Kernel size: 149,783 bytes (`build-files/kernel.wasm`) against 164,485 bytes
(`build-files-new/kernel.wasm` of the final tree), +14,702 bytes. An earlier build of the
branch at 01:05 was 163,057 bytes.

### 3.1 The cheap system call path, before and after

**Command** (01:14 to 01:16 on 2026-12-01): 8 rounds; in each round
`node tools/run.mjs --build=build-files --init=/bin/sysbench --args="--json"`, then the
same with `build-files-new`. From each run's JSON the `value` of each row in ns is kept,
which is sysbench's best batch (each batch at least 1 ms and 200 clock steps, about
600 ms per row; `docs/PERFORMANCE.md`). The table gives, over the 8 runs of each build, the
best run and the median run (mean of the 4th and 5th of 8 sorted). Load average 3.08
before, 2.22 after. The branch was the tree of 01:14: all the new calls, before the pipe
change of 3.2, the pty fix of 2.5 and the review fixes. Raw output: appendix A.1.

| Row | main (`build-files`) | branch (`build-files-new`) |
|---|---|---|
| `getppid` | 8.13 / 8.66 | 8.12 / 9.07 |
| read 64 B from `/dev/zero` | 29.42 / 30.54 | 28.93 / 29.56 |
| write 64 B to `/dev/null` | 14.04 / 15.30 | 13.91 / 13.96 |
| pipe write + read, 64 B | 55.29 / 55.64 | 55.72 / 55.95 |
| open + close | 125.13 / 133.34 | 124.85 / 127.65 |
| `stat` | 95.20 / 95.91 | 92.03 / 93.55 |
| `clock_gettime` | 71.55 / 71.70 | 71.58 / 71.75 |

No measurable difference: every gap is inside the spread of its column (appendix A.1).
The cheap path was not measured again on the final tree; the pipe row of 3.2 was.

### 3.2 Pipes, before and after

**Program**: `research/prototypes/files/pipebench.c`. One process writes then reads the
same pipe; five sizes; per size a batch of n write + read pairs, n = 16 MiB / size / 16
with at least 200 (64 B: 16,384; 512 B: 2,048; 4 KiB: 256; 16 KiB and 64 KiB: 200); 30
batches; it prints the best batch in ns per write + read, and the cold first batch.

**Command** (02:10:35 to 02:10:36 by `uptime`, 2026-12-01): 6 rounds; in each round
`node tools/run.mjs --build=build-base --init=/bin/pipebench` in `files-base`, then
`node tools/run.mjs --build=build-files-pb --init=/bin/pipebench` in `files`. The table
gives best and median (mean of the 3rd and 4th of 6 sorted) of the 6 per-run bests, in
ns. Load average 2.50 before, 2.54 after. The per-run figures of these 6 rounds were
written to a scratch file that is gone; only the summary below was printed. The branch's
`kernel/pipe.c` is the final one (no change to it after 02:10:20 is in the session log).

| Size | main (`build-base`) | branch (`build-files-pb`) |
|---|---|---|
| 64 B | 53.8 / 54.2 | 52.9 / 53.3 |
| 512 B | 79.2 / 79.3 | 71.1 / 73.7 |
| 4 KiB | 142.2 / 145.3 | 125.9 / 130.8 |
| 16 KiB | 546.8 / 552.6 | 533.9 / 536.1 |
| 64 KiB | 2457.0 / 2539.6 | 2594.0 / 2656.2 |

A first version, with the FIFO checks inside `pipe_read` and `pipe_write`, was 7% slower
at 64 B: 4 alternating rounds at 02:09:51 (load 2.60) gave main 53.8 to 54.2 ns and that
version 58.0 to 63.1 ns (appendix A.2). Moving the waiting cases out of line
(`read_empty`, `write_stuck`, `noinline`) fixed that; 3 quick rounds right after (64 B and
64 KiB only) gave main 53.9 to 54.0 ns and the branch 53.2 to 54.5 ns at 64 B.

The 64 KiB row is about 5% slower on the branch and is not explained. That size is almost
all memory copying, and the copy code is the same.

### 3.3 Throughput against read and write

**Program**: `fiotest bench` (`bin/fiotest.c`, function `bench`). It writes an 8 MiB file
(`/tmp/fiotest/bench`), then for each chunk size CH of 4 KiB, 64 KiB and 1 MiB runs each
row 15 times and prints the best run in ms and in MB/s (8,388,608 bytes / 1000 / best
ms, so MB = 10^6 bytes), and the cold first run. Rows:

- file copy, read + write: `read(in, buf, CH)` then `write(out, buf, r)` until the end;
- file copy, sendfile: `sendfile(out, in, NULL, CH)` until 0;
- file copy, copy_file_range: `copy_file_range(in, NULL, out, NULL, CH, 0)` until 0;
- file copy, copy_file_range, dest +100 B: the same with the output offset starting at 100;
- pipe, write + read: write CH then read CH, 8 MiB in all;
- pipe, vmsplice in + out: `vmsplice` CH into the pipe, `vmsplice` CH out of it;
- file to pipe to file, read + write: read CH from the file, write it to the pipe, read it
  back, write it to the output file;
- file to pipe to file, splice: `splice` file to pipe, then pipe to file.

The pipe is resized to CH or 64 KiB, whichever is bigger (`F_SETPIPE_SZ`). Every row opens
the files again; each output file is truncated on open. At the end the output of one
copy is compared with the input byte for byte (the check "bench output intact").

**Commands** (2026-12-01, all on `build-files-new`):

| Run | Time, load | Command | Rows printed |
|---|---|---|---|
| A | 02:11:00, 2.02 | `node tools/run.mjs --build=build-files-new --init=/bin/fiotest --args=bench` | all rows except dest +100 B (not written yet) |
| B, C, D | 02:11:22 to 02:11:24, 2.49 | the same, 3 times, output filtered to the file copy rows | file copy rows |
| E, F | 02:11:56, not recorded | the same, 2 times, after adding dest +100 B (the code as it is now) | file copy rows |

The table gives the range over the runs that printed the row (6 runs for the first three
columns, 2 for dest +100 B, run A alone for the last four), in MB/s. Raw output: appendix
A.3.

| CH | file copy: read + write | sendfile | copy_file_range | copy_file_range, destination 100 B along | pipe: write + read | vmsplice in + out | file to pipe to file: read + write | splice |
|---|---|---|---|---|---|---|---|---|
| 4 KiB | 6,166 to 7,294 | 5,480 to 6,460 | 4,912 to 6,334 | 4,907 to 4,967 | 16,259 | 14,267 | 3,843 | 4,218 |
| 64 KiB | 6,182 to 9,162 | 5,257 to 7,217 | 5,326 to 7,190 | 8,308 to 10,103 | 17,413 | 18,662 | 5,266 | 7,999 |
| 1 MiB | 5,714 to 8,229 | 5,374 to 7,178 | 5,239 to 7,253 | 7,159 to 10,515 | 12,940 | 15,052 | 4,829 | 7,277 |

What this shows:

- Splice from a file through a pipe into a file is 1.10 times as fast as read + write at
  4 KiB and 1.52 and 1.51 times at 64 KiB and 1 MiB (run A only).
- A file copy inside the kernel (sendfile, copy_file_range) is 5% to 36% slower than read
  + write in the same run (ratios per run, all 6 runs and both calls: 0.64 to 0.95).
  Moving the destination 100 bytes along makes copy_file_range 1.37 to 1.80 times faster
  than without the shift in the same run at 64 KiB and 1 MiB (runs E and F), and then 1.10
  to 1.42 times faster than read + write. At 4 KiB the shifted copy is slower (0.87 and
  0.91 of the unshifted). The explanation, not proven by a separate test: the kernel's big
  buffers come from `kmalloc` with the same alignment, so source and destination addresses
  are equal modulo 4 KiB and the processor's loads and stores alias. The fix is an option
  for the owners (4.4).
- An earlier version of the bench (01:14, load 2.75 before and 2.61 after, 2 runs on
  `build-files-new`) printed "file copy, read + write 64 KiB" 0.95 and 0.87 ms against
  "sendfile" 0.47 and 0.60 ms. The code of that version was not kept; the note from the
  time says the in-kernel calls asked for the whole 8 MiB in one call. Raw output:
  appendix A.4.
- The sysparity tester of the review session (uc-os-dev) measured, at 4 KiB, in ns per
  call against the native Linux of the same machine: sendfile into a pipe plus the read
  250 (714 native), copy_file_range 289 (945), splice 275 (708), vmsplice 249 (753),
  close_range 40 (161), openat2 + close 628 (1,126), fadvise64 49 (160),
  F_GETPIPE_SZ 40 (178), FIONREAD 64 (199). Loaded machine; the reviewer's figures, their
  method is on their branch (`feat/syscall-conformance`), not repeated here.

### 3.4 Sparse files today

**Program**: `research/prototypes/files/sparsebench.c`, part 1. **Command** (2026-12-01,
02:12:44, load not recorded): copied into `bin/`, `make B=build-files-pb -j6
PROGS="sparsebench"`, `node tools/run.mjs --build=build-files-pb --init=/bin/sparsebench`.
One run. It opens a new file in `/tmp` (not stored), does one `pwrite` of one byte at
offset 268,435,456 (256 MiB), times it once, then truncates and removes the file. Memory
from `sysinfo()`: `bufferram` is the kernel heap in use (`kmem_used()`), `totalram -
freeram` what the kernel has claimed from the browser (`kernel/syscall.c`). Raw output:
appendix A.5.

| | |
|---|---|
| time of the write | 31.6 ms |
| kernel heap in use, before / after | 7,679 KiB (7.5 MiB) / 531,967 KiB (519.5 MiB) |
| memory claimed from the browser, before / after | 9 MiB / 521 MiB |
| truncate and remove | 0.3 ms |
| after removing the file | heap 7,679 KiB, claimed 521 MiB (wasm memory never shrinks) |

The buffer doubles to the next power of two above the end (`reg_reserve`), so a write at
N bytes costs up to 2N. 256 MiB plus one byte took 512 MiB. This is the branch's kernel,
which has `main`'s file code from before #73 (2.6).

## 4. Open: an owner needs to choose

### 4.1 The data layout of a regular file (sparse files)

Today a file is one contiguous buffer (`inode->data`, `size`, `cap`). Persistence (`store.c`)
already stores files as 64 KiB blocks (`'B'` keys).

Measured in a program (same engine, same wasm, not in the kernel): part 2 of
`research/prototypes/files/sparsebench.c`, the same run as 3.4 (2026-12-01, 02:12:44,
`build-files-pb`). Sequential and random figures: best of 10 over an 8 MiB file; the
single write and the scattered writes: one run each. Raw output: appendix A.5.

| Layout | one byte at 256 MiB | 8 MiB in 64 KiB writes | 8 MiB in 64 KiB reads | 2048 random 4 KiB reads | 1000 scattered 512 B writes in 1 GiB |
|---|---|---|---|---|---|
| A. a table of 64 KiB blocks, a hole is a null entry | 0.080 ms; 16 KiB table + one 64 KiB block | 0.400 ms | 0.376 ms | 0.485 ms | 21.4 ms; 972 blocks = 60.75 MiB + 63 KiB table |
| B. sorted extents, binary search | 0.045 ms; one 4 KiB extent | 0.333 ms | 0.470 ms | 0.568 ms | 1.5 ms; 1000 extents of 4 KiB, 3.9 MiB |
| today: one buffer | 31.6 ms; 512 MiB | (one memcpy per call) | (one memcpy per call) | | up to 2 GiB |

Facts and trade-offs:

- A. Simple and predictable; reads cost a table lookup per block crossed; matches the
  store's 64 KiB blocks one to one, so a block that changed is a block to store, and a
  missing block can simply not be stored. Wastes up to 64 KiB per scattered small write.
  A smaller block (4 KiB) wastes less and costs a bigger table and more lookups (not
  measured).
- B. Least memory for scattered writes and for big holes; a write that joins two extents
  must merge them (the simulation left merging out, so its write figures are optimistic);
  lookups are a binary search. The store would have to cut extents into its 64 KiB blocks.
- Either one ends the "a file is one buffer" rule that `reg_read`, `reg_write`,
  `reg_truncate`, `kio_rw`'s zero-copy path, a future `mmap` of files (memory area) and the image's files
  (slices of the initrd) rely on: each would change. A file in one piece could stay one
  buffer (a layout per inode) to keep today's speed for small files.
- Neither returns memory to the browser: wasm memory never shrinks. They stop the waste,
  they do not undo it.
- Small, separate step that needs no layout change: grow the buffer to the size needed
  instead of the next power of two when the write is far past the end. That alone would
  have made the 256 MiB case 256 MiB instead of 512 MiB.
- Also open in STATUS.md: whether to cap file size at all.
- Main's #73 (2.6) already keeps files of 256 KiB and more in arena chunks of 256 KiB that
  can be given back; a layout chosen here would have to fit with it.

### 4.2 Pipe and pty buffer sizes, back-pressure

- Pipes: 64 KiB each, allocated at creation (Linux allocates pages as they fill).
  Options: keep; allocate lazily on the first write (a pipe that never carries data costs
  only its small object); start small and grow up to the `F_SETPIPE_SZ` size.
- Unix sockets: 512 KiB per direction, allocated at connect, so 1 MiB per connection
  and per `socketpair`. Options: keep; allocate on the first send; a smaller default
  with `SO_SNDBUF`/`SO_RCVBUF` to raise it.
- Pty input: 4 KiB, and a write to the master that does not fit is dropped (STATUS.md,
  clipboard). Linux makes the master's writer wait. Options: keep dropping; make the
  master's write short or wait (`term` writes to a non-blocking master, so it would get
  `EAGAIN` and must keep the rest itself); a bigger input buffer.

### 4.3 mount

There is no mount table. The tree has one file system plus `/proc` (its inodes have a
`kind`; `openat2`'s `RESOLVE_NO_XDEV` treats it as another file system). What a mount
table would mean here:
- a. none: keep `EPERM`/`ENOSYS` (now);
- b. a table of (directory, file system) pairs checked during the walk, with the kinds
  that make sense in a browser: `tmpfs` (a tree that is never stored), `proc`, a bind
  mount, the persistent store, a remote tree;
- c. bind mounts only (what containers and chroot setups mostly use).
Each walk would check a mount flag on directories (the dentry has spare bits); not
measured.

### 4.4 Buffer alignment (the 4 KiB aliasing of 3.3)

- a. leave it;
- b. start each big file buffer at a per-file offset ("colour", for example the inode
  number times 64 modulo 4096): needs the offset stored per inode (`inode->spare` is a
  free byte) and every `kfree(i->data)` to subtract it. Costs up to 4 KiB per file
  buffer. Measured gain, at 64 KiB and 1 MiB per call: 1.37 to 1.80 times for in-kernel
  file copies (3.3; at 4 KiB the shift made them slower).

### 4.5 `O_ASYNC`, `F_SETOWN`, `F_SETSIG`

Signal-driven I/O: a `SIGIO` when a file becomes ready. Needs an owner per open file
(`struct file` has no field for it) and a call from every place that wakes readers or
writers. Options: not built (now: `EINVAL`); built on the readiness mechanism the
linux-only area is making for epoll; `F_SETOWN`/`F_GETOWN` stored but no signal (some
programs only set it). Not measured.

### 4.6 A new pty locked or unlocked

See 2.4. Linux: locked. Here: unlocked, because `term` does not call `unlockpt`.


## 5. Tests

### 5.1 fiotest

`bin/fiotest.c` is new: 141 checks of this area's calls, each a `CHECK(name, condition)`
that prints `ok` or `FAIL` with the errno, then `fiotest: N checks, M failed`. It runs as
pid 1 (root) in a fresh boot, works in `/tmp/fiotest`, and starts copies of itself as
children for the cases that need a second process (a FIFO writer, a late writer, a reader
whose open is ended by a signal). Run it with
`node tools/run.mjs --build=B --init=/bin/fiotest`; `make test` runs it as "file calls".

| Group (function) | Checks | What it checks |
|---|---|---|
| `copies` | 20 | sendfile: with and without an offset, past the end, into an `O_APPEND` file (`EINVAL`), from a write-only or closed descriptor (`EBADF`), file into pipe, pipe into file, a pipe with an offset (`ESPIPE`), a file into itself while it grows. copy_file_range: both offsets, file positions, past the end, flags, overlapping ranges of one file (`EINVAL`), ranges apart in one file, a directory (`EISDIR`), a pipe (`EINVAL`), `O_APPEND` (`EBADF`), 3 MiB compared byte for byte |
| `splices` | 18 | splice: file into pipe at an offset and at the file position, pipe into file at an offset, pipe into pipe, an offset on the pipe side (`ESPIPE`), no pipe (`EINVAL`), a pipe into itself (`EINVAL`), an empty pipe with `SPLICE_F_NONBLOCK` (`EAGAIN`), pipe into socket and socket into pipe, a pipe with no writer (0). sendfile from a socket into a pipe and into a file. tee copies and leaves the bytes, from a file (`EINVAL`), empty and non-blocking (`EAGAIN`). vmsplice into and out of a pipe, on a file (`EBADF`) |
| `selects` | 9 | select: zero timeout on an empty pipe, readable and writable, the time left written back when ready at once and after a timeout, descriptor 40, a closed descriptor (`EBADF`), nfds over 1024 (`EINVAL`). pselect with a mask (the pending signal runs, `EINTR`, the old mask is back) and without |
| `descriptors` | 16 | close_range: `CLOSE_RANGE_CLOEXEC`, a range, past the table, first > last, unknown flags. `F_DUPFD_QUERY`. posix_fadvise, readahead, sync_file_range results and errors. `FIONBIO`, `FIOCLEX` and `FIONCLEX`, `FIONREAD` on a pipe and on a file. `isatty(/dev/null)`. `SEEK_DATA` and `SEEK_HOLE`. umount2 with unknown flags (`EINVAL`) and mount as root (`ENOSYS`) |
| `pipes` | 11 | `F_GETPIPE_SZ` is 65536, `F_SETPIPE_SZ` rounding and its minimum of one page, on a file (`EBADF`), a write of at most `PIPE_BUF` with too little room waits whole (`EAGAIN`), growing keeps queued data, shrinking below it (`EBUSY`) |
| `sockets` | 13 | socketpair both ways, `FIONREAD`, end of file, `SOCK_NONBLOCK` and `SOCK_CLOEXEC`; sendmmsg sets each `msg_len`; recvmmsg fills two buffers, `MSG_DONTWAIT` (`EAGAIN`); the errors for `AF_INET`, `SOCK_DGRAM`, an unknown family and type; `POLLRDHUP` when the peer is gone; accept4 on a closed descriptor, with flags, with unknown flags |
| `openat2s` | 23 | the `open_how` checks (size below 24, bigger with a zero tail, a non-zero tail `E2BIG`, unknown flag, mode without `O_CREAT`, `O_PATH` with `O_TRUNC`, unknown resolve bits, `BENEATH` with `IN_ROOT`, `RESOLVE_CACHED` with `O_CREAT`); `O_CREAT` mode; each `RESOLVE_*` flag, inside and outside |
| `fifos` | 12 | no hangup before a writer came; a non-blocking writer once a reader is there; `S_IFIFO`; data through; `lseek` and `pread` (`ESPIPE`); hangup then end of file; `O_RDWR` does not wait; unread bytes go at the last close; a blocking writer and a blocking reader wait for the other side (child processes); a reader whose wait a signal ended is not counted; an unlinked FIFO still works |
| `ptys` | 10 | posix_openpt, grantpt, unlockpt, ptsname; the slave opens and is a terminal; `FIONREAD` on it; `TCGETS2`, `TCSETS2`; `TIOCGETD`; `TIOCGPTPEER`; `TIOCSPTLCK` both ways; ptsname_r with a short buffer (`ERANGE`); grantpt on a non-master (`EINVAL`) |
| `walks` | 9 | glob: sorted, hidden names, `GLOB_MARK`, `GLOB_APPEND`, `GLOB_NOMATCH` and `GLOB_NOCHECK`, `GLOB_DOOFFS`, across levels. nftw: every name with `FTW_PHYS`, `FTW_DEPTH`, `FTW_CHDIR`, a missing path |

`--args=bench` runs only the throughput rows of 3.3 and one check that the output is
intact.

### 5.2 Results

| Suite | Result |
|---|---|
| `make B=build-files-new test`, final tree, 2026-12-01 02:15:10 (load 2.42) | all ten suites passed: ktest 344 checks, 0 failed; ktest admin session 62, 0 failed; libctest 335, 0 failed; fiotest 141, 0 failed; uconftest 66, 0 failed; sh-tests 250 of 250; audiotest 37, 0 failed; nettest 89, 0 failed; routertest 24, 0 failed; platform-local 27 passed, 0 failed |
| `node tools/run.mjs --build=build-files-new --init=/bin/kfuzz --args="regress"`, final tree, 02:15:42 | 7 kept seeds, PASS (ktest after seed 105: ok) |
| kfuzz with `files` (new opt-in case 61), `--args="SEED 20000 files"`, one run per seed, 01:55 to 02:05 | seeds 701 to 711: all PASS except 710, where ktest failed after the run (see 6) |

One ktest expectation changed: opening a FIFO used to give `ENXIO`. It now checks that a
non-blocking reader opens it and that a non-blocking writer without a reader gets `ENXIO`.

kfuzz's new case is opt-in (`kfuzz SEED N files`): adding a case to the default switch
would change every kept seed's sequence.

Not tested: a sendfile or splice that blocks half way under load with several processes;
an inet socket as a sendfile destination; the desktop screenshots; anything in a browser;
anything merged with main (2.6).

## 6. Known problems

- kfuzz seed 710 with `files`, 20,000 calls, 4 workers: once, ktest failed after the run
  (2026-12-01, 02:05, load average about 2.5, other sessions busy). The failing check was
  not captured. Not reproduced in 4 reruns (one at 02:05, three at 02:06). ktest's
  preemption check fails under load (2.5 shows it failing in 7 of 60 runs on this branch
  and 3 of 60 on main), but it is not known that it was this one.
- The 64 KiB pipe row is about 5% slower than on `main` (3.2), not explained.
- In-kernel file copies are slower than read + write while buffers alias (3.3, 4.4).
- After a merge with main, large files in arenas break sendfile, copy_file_range and
  splice from or into them unless the merge adapts `reg_send` and `kio_rw` (2.6).

## 7. WASM-first review

The owners asked on 2026-12-04 that the kernel and its system calls be built for
WebAssembly from the ground up. This section lists every part of this branch that carries
a Linux mechanism over without adapting it to wasm, or adapts it only partly. For each:
what it is, where, why it does not fit, what it costs, and what a wasm-first version would
look like. Facts only, no recommendation; nothing here was changed. Line numbers are those
of commit `eb33f6c`. "Not measured" means no number exists.

The facts about the machine these items depend on: each process is its own wasm memory;
the kernel reaches it only through that process's copy shim (`memory.copy` between two
memories); a module's memories are fixed when it is instantiated; wasm memory grows in
64 KiB pages and never shrinks; there is no way to map or share a page between memories
(no shared memory in this system yet); there is one thread, and a call that waits is run
again from the start.

### 7.1 A regular file is one contiguous buffer that doubles

- What: a file's bytes are one `kmalloc` block, grown to the next power of two above the
  end (`reg_reserve`, `kernel/vfs.c:797`, from `main`). This branch builds on it:
  `SEEK_DATA` and `SEEK_HOLE` report no holes (`kernel/syscall.c:35`), and `reg_send()`
  (`kernel/fileio.c:65`) reads `i->data + *pos` directly.
- Why it does not fit: kernel memory never shrinks, so the doubled buffer is claimed for
  the rest of the session; Linux keeps file data in pages it can free.
- Cost: a write of one byte at 256 MiB took 31.6 ms and left 521 MiB claimed after the
  file was removed (3.4); a write at N bytes claims up to 2N.
- Wasm-first version: contents in separate memories that can be dropped (main's #73 arenas
  do this for files of 256 KiB and more, in 256 KiB chunks), and holes as absent blocks or
  extents (4.1), so that `SEEK_DATA` and `SEEK_HOLE` report real holes and the store skips
  them. This branch's direct use of `i->data` would then go through the layout's read and
  write functions (2.6).

### 7.2 Pipe bytes are copied twice, through a ring in kernel memory

- What: `pipe_write` copies the writer's bytes into the ring, `pipe_read` copies them out
  to the reader (`kernel/pipe.c:38` to `78`): two `memory.copy`, as Linux's two copies
  through pipe pages.
- Why it does not fit: wasm could copy from the writer's memory straight into the reader's
  memory with one `memory.copy`, if one module imported both memories. A shim is bound to
  its memories when it is instantiated, so that means one shim instance per pair of
  processes, made while the system runs. Main's #73 already makes such per-process shims
  for arenas (`arena_pairs`).
- Cost: today a 64 KiB write + read takes 2,594 ns at best (3.2), two copies of 64 KiB.
  For a reader that is already waiting, one of the two copies would go away. The cost of
  making a pair shim was not measured.
- Wasm-first version: a reader that waits leaves (pid, address, length) behind, the way a
  waiting FIFO open leaves its record in `fwait` (2.3); the writer then copies straight
  into the reader's memory through a pair shim and wakes it. The ring stays for the case
  where no reader waits.

### 7.3 splice, tee, vmsplice and sendfile through a pipe copy instead of moving pages

- What: Linux's splice moves page references between a file and a pipe; vmsplice with
  `SPLICE_F_GIFT` hands pages over; tee duplicates references. Here splice copies the
  file's bytes into the ring and out of it (`pipe_splice_in`, `pipe_splice_out`,
  `kernel/pipe.c:232`, `257`), tee copies ring to ring (`sys_tee`,
  `kernel/fileio.c:200`), and vmsplice is a copy between the program and the ring
  (`sys_vmsplice`, `kernel/fileio.c:214`); `SPLICE_F_MOVE` and `SPLICE_F_GIFT` are
  accepted and do nothing.
- Why it does not fit: there are no pages to share between memories, so the Linux
  mechanism cannot exist here; the copies are what is left of it.
- Cost: splice file to pipe to file makes 2 copies against 4 for read + write and was 1.10
  to 1.52 times as fast (3.3). vmsplice in + out against write + read: 14,267 against
  16,259 MB/s at 4 KiB, 18,662 against 17,413 at 64 KiB, 15,052 against 12,940 at 1 MiB
  (run A only).
- Wasm-first version: a pipe that holds references (inode, offset, length) for bytes
  spliced from a file and copies once, into the reader or the destination file. It needs
  the file's bytes to stay where they are while referenced; today a growing file moves
  (`reg_send` copies through a kernel buffer for that reason, `kernel/fileio.c:74` to `88`).

### 7.4 Buffers placed with the same alignment: the 4 KiB aliasing

- What: big kernel buffers (file contents, pipe rings, kernel copy buffers) all come from
  `kmalloc` with the same alignment, so a copy between two of them has source and
  destination equal modulo 4 KiB (`reg_send`, `kernel/fileio.c:65`; `kio_rw`,
  `kernel/fileio.c:32`).
- Why it does not fit: the slowdown is the x86 processor's, under the engine's
  `memory.copy`, but every kernel allocation is in one linear memory where the kernel
  chooses the addresses, so placement is the kernel's own choice and it does not make it.
- Cost: in-kernel file copies 5% to 36% slower than read + write in the same run; with the
  destination 100 bytes along, 1.37 to 1.80 times faster than unshifted at 64 KiB and
  1 MiB (3.3).
- Wasm-first version: an offset per buffer ("colour"), option 4.4 b.

### 7.5 Page-sized constants from Linux

- What: `PIPE_MIN` 4096, "one page" (`kernel/pipe.c:9`); `PIPE_DEF` 65536, "16 pages"
  (`kernel/pipe.c:8`); `F_SETPIPE_SZ` rounds up to a power of two of at least one page
  (`pipe_size`, `kernel/pipe.c:143`); `POLLOUT` means at least `PIPE_BUF` (4096) bytes of
  room, Linux's one free page (`kernel/pipe.c:90`, `96`).
- Why it does not fit: Linux's page is 4 KiB; a wasm page is 64 KiB and the kernel heap
  has byte granularity, so nothing in this kernel needs 4 KiB units. `PIPE_BUF` (4096) and
  what `F_SETPIPE_SZ` returns are values programs see, which is a reason to keep them in
  the ABI.
- Cost: the rounding claims up to twice what was asked (100,000 gives 131,072, checked by
  fiotest). Not measured otherwise.
- Wasm-first version: ring sizes in bytes, with the ABI's answers kept as Linux gives
  them; or a power of two kept only for the index mask, which is the one place it helps.

### 7.6 Buffers allocated whole at creation

- What: a pipe gets 64 KiB at `pipe()` (`kernel/pipe.c:122`); a FIFO at its first open
  (`kernel/pipe.c:207`); a unix socket 512 KiB per direction at connect and socketpair
  (`SOCK_BUF`, `kernel/sock.c:6`, `145`, `146`, `213`, `214`); a pty a fixed 4 KiB input
  buffer inside `struct pty` (`IN_SZ`, `kernel/tty.c:8`). Linux allocates pipe pages as
  they fill and socket memory per packet.
- Why it does not fit: kernel memory never shrinks, so the peak of these allocations stays
  claimed for the session; freeing them only makes the space reusable inside the kernel.
- Cost: 1 MiB per socketpair or connection; 64 KiB per pipe even if it never carries a
  byte; a shell pipeline of 10 programs has 9 pipes, 576 KiB (arithmetic, not measured).
  The pty input that does not fit is dropped (4.2).
- Wasm-first version: allocate on the first byte and grow; or keep big buffers in
  memories that can be dropped, as main's arenas do for files. Options with the trade-offs
  in 4.2.

### 7.7 Page-cache calls kept as no-ops

- What: `fadvise64` and `readahead` check arguments and do nothing
  (`kernel/fileio.c:342`, `350`); `sync_file_range` does nothing except that
  `SYNC_FILE_RANGE_WAIT_AFTER` waits for the store (`kernel/fileio.c:357`, `365`).
- Why it does not fit: they are hints to Linux's page cache; this kernel has none. It has
  other things these hints could steer: files whose contents are still in the browser's
  storage or on the network (`S_LAZY_BIT`, `store_need_data`, remote files), and, on
  main, large files in arenas.
- Cost: one system call each (the reviewer measured fadvise64 at 49 ns, 3.3); no effect.
- Wasm-first version: `POSIX_FADV_WILLNEED` and `readahead` fetch a lazy or remote file's
  contents early; `POSIX_FADV_DONTNEED` lets a file that is stored drop its contents from
  memory and fetch them again when read. Not built, not measured.

### 7.8 select and pselect: Linux's bitmaps, polled again on every wake

- What: `sys_pselect6` copies in up to three 1024-bit sets, polls every descriptor in
  them, and on a second pass registers as a waiter on each (`kernel/fileio.c:253` to
  `322`). A wake runs the whole call again from the start, sets copied in again.
- Why it does not fit: it is Linux's design made correct for the run-again model, not a
  design for that model. Every wake costs a full scan, and the registration on every file
  is done again each time.
- Cost: not measured.
- Wasm-first version: a readiness set kept in the kernel between calls (the epoll that
  the linux-only area is building), which select could sit on.

### 7.9 Waiting by polling where an event is missing

- What: while a FIFO opener is between being released and its retry, a read or write that
  would see "no writer" or "no reader" waits 20 ms and looks again (`PEER_POLL_MS`,
  `kernel/pipe.c:27`, used at `36` and `57`); finding such an opener scans every process
  slot (`fifo_waiting`, `kernel/pipe.c:173`).
- Why it does not fit: it is an adaptation to the run-again model, but by timer: in a
  browser every wake is a timer and a stack resume.
- Cost: not measured; the window is normally shorter than one time slice.
- Wasm-first version: an explicit event: the opener's retry, or its exit, wakes the
  waiting reader or writer.

### 7.10 recvmmsg and sendmmsg: only the first message may wait

- What: messages after the first are sent or taken only if that is possible at once, and
  the timeout is never used (`mmsg`, `kernel/fileio.c:382`). Linux waits for all of them
  without `MSG_WAITFORONE`.
- Why it does not fit: a call that waits runs again from the start, so waiting on message
  3 would repeat messages 1 and 2. The call keeps no state across the wait.
- Cost: a program that relies on Linux's behaviour gets fewer messages per call; not
  measured.
- Wasm-first version: progress kept per process across the wait (index and count), as
  `fwait` keeps a FIFO open, so the retry resumes where it stopped.

### 7.11 32-bit offsets and a 4 GiB file limit

- What: the libc's `off_t` is 32 bits (`libc/include/stddef_extra.h:7`); `fadvise64`,
  `readahead` and `sync_file_range` take one 32-bit offset (section 1); `kio_rw` refuses
  positions at or past 4 GiB (`kernel/fileio.c:38`, `39`).
- Why it does not fit: it follows wasm32's 32-bit memory, which is right for a file held
  in kernel memory, but not for files held elsewhere (main's arenas, up to 512 MiB in all
  today, the store, remote files), which are not bound by the kernel's address space.
  Linux on 32-bit machines uses 64-bit offsets throughout.
- Cost: a program using `off_t` cannot seek past 2 GiB; nothing past 4 GiB is reachable
  at all.
- Wasm-first version: a 64-bit `off_t` in the libc and 64-bit offsets in every call (the
  calls that take an offset by pointer, sendfile, copy_file_range and splice, already have
  them), independent of where the bytes are kept.

### 7.12 Parts checked that fit

- `kio_rw` (`kernel/fileio.c:32`) moves bytes between files with one `memory.copy` by
  pointing the process's copy functions at kernel memory for one call; no bounce buffer
  except the two cases of 2.1.
- `XFER_MAX` (`kernel/fileio.c:25`) bounds one call to 16 MiB so that a copy stays inside
  a time slice on a single thread (8 MiB took 0.47 to 0.60 ms in one call, 3.3).
- Every new blocking path returns `-ERESTARTSYS` with nothing done, or the count of what
  was done, so the run-again model never repeats a transfer.
- `openat2`'s checks run only on the slow path of the walk; `mount` gives `EPERM` without
  a table; `isatty` asks `TCGETS`.

## 8. Corrections made on 2026-12-04

Every number in this file was checked against the raw output in the session log. What did
not match, and what replaced it:

| Where | Written before | Raw output says | Now |
|---|---|---|---|
| 3.3, in-kernel copies against read + write | "5 to 25% slower" | per-run ratios 0.64 to 0.95 | 5% to 36% slower |
| 3.3 and 4.4, gain from the 100-byte shift | "1.4 to 1.9 times" | 1.37, 1.49, 1.80, 1.80 | 1.37 to 1.80 times |
| 3.3, how many runs | "Two runs, load average 2.0 to 2.5" | 6 runs for the file copy rows (A to F), 2 for the shifted row, 1 for the pipe and splice rows; load 2.02 and 2.49, the last two not recorded | as now in 3.3 |
| 3.3, the one-call sendfile figure | "one run, not repeated" | two runs: 0.47 and 0.60 ms against 0.95 and 0.87 ms | two runs, both given |
| 3.3, the table | ranges rounded to hundreds | | the exact range of the runs |
| 2.5, seed 705 | "failed in 3 of 4 runs before, passed 4 of 4" | before: no verdict in 9 of 11 recorded runs; after: 4 of 4 | the run-by-run table in 2.5 |
| 3.1, the kernel size | 149,783 to 163,057 bytes "before the last fixes" | 163,057 was the build of 01:05; the final kernel is 164,485 | 149,783 to 164,485 bytes |
| 5, the other suites | "before the last fixes of this file" | the `make test` of 02:15:10 ran on the final tree, all ten suites | the final run |
| 6, seed 710 | "about 01:20" | the failing run printed at 02:05 | 02:05 |
| 4.1, the block table's data | "60 MiB of blocks" | 972 blocks of 64 KiB, which is 60.75 MiB (the program rounds down) | 972 blocks, 60.75 MiB |
| The merge note of 2026-12-03 (outside this file) | the `kernel/tty.c` conflict is with #72 | #72 changes only `bin/kfuzz.c`; the `tty.c` conflict is with #70 | 2.6 |

Numbers that matched and were kept: all of 3.1, 3.2 and 3.4; the pipe and splice columns
of 3.3; the 4.1 timings; the test counts of 5.

## Appendix A. Raw output

Copied from the session log of 2026-12-01 and from the logs of 2026-12-03, because the
scratch files they were in can be wiped.

### A.1 sysbench, 3.1

Each line is one run; `build-files` is main, `build-files-new` the branch; values in ns,
sysbench's best batch per row.

```
 01:14:47 up  1:37,  1 user,  load average: 3,08, 3,44, 2,93
build-files getppid=11.48 read=55.92 write=15.87 pipe=63.83 open_close=143.14 stat=103.34 clock_gettime=73.34
build-files-new getppid=8.12 read=28.93 write=13.91 pipe=60.26 open_close=128.43 stat=93.01 clock_gettime=71.72
build-files getppid=8.14 read=30.92 write=14.40 pipe=56.53 open_close=126.32 stat=97.63 clock_gettime=71.55
build-files-new getppid=8.17 read=29.02 write=13.91 pipe=55.95 open_close=138.14 stat=92.57 clock_gettime=71.80
build-files getppid=9.49 read=32.63 write=14.04 pipe=55.58 open_close=125.13 stat=95.70 clock_gettime=71.57
build-files-new getppid=8.13 read=29.87 write=13.96 pipe=55.72 open_close=125.29 stat=94.34 clock_gettime=71.58
build-files getppid=8.19 read=30.16 write=14.09 pipe=55.36 open_close=130.63 stat=95.20 clock_gettime=71.71
build-files-new getppid=9.24 read=29.25 write=13.96 pipe=55.95 open_close=160.22 stat=94.08 clock_gettime=71.75
build-files getppid=10.11 read=38.55 write=17.96 pipe=70.66 open_close=164.52 stat=96.12 clock_gettime=71.70
build-files-new getppid=9.29 read=29.05 write=14.26 pipe=57.03 open_close=124.94 stat=95.03 clock_gettime=71.90
build-files getppid=8.13 read=29.43 write=15.26 pipe=55.70 open_close=136.12 stat=95.28 clock_gettime=71.92
build-files-new getppid=8.91 read=34.97 write=14.06 pipe=55.95 open_close=124.85 stat=92.45 clock_gettime=71.73
build-files getppid=8.38 read=29.46 write=15.35 pipe=55.41 open_close=126.32 stat=107.25 clock_gettime=71.64
build-files-new getppid=9.73 read=30.14 write=13.92 pipe=67.45 open_close=126.87 stat=92.03 clock_gettime=71.83
build-files getppid=8.93 read=29.42 write=15.97 pipe=55.29 open_close=136.06 stat=95.39 clock_gettime=71.96
build-files-new getppid=10.45 read=33.04 write=14.69 pipe=55.93 open_close=134.11 stat=121.34 clock_gettime=71.75
 01:16:16 up  1:39,  1 user,  load average: 2,22, 3,07, 2,84
```

### A.2 pipebench, 3.2

Before the out-of-line change, 4 alternating rounds, best batch in ns per write + read
(the program also prints MB/s and the first batch):

| Round | Build | 64 B | 512 B | 4 KiB | 16 KiB | 64 KiB |
|---|---|---|---|---|---|---|
| 1 | main | 54.2 | 79.2 | 141.8 | 547.1 | 2416.7 |
| 1 | branch, first version | 58.0 | 80.3 | 133.2 | 539.7 | 2658.9 |
| 2 | main | 53.8 | 79.4 | 141.0 | 533.5 | 2527.2 |
| 2 | branch, first version | 58.0 | 80.3 | 133.1 | 538.2 | 2665.6 |
| 3 | main | 53.8 | 79.1 | 142.2 | 538.5 | 2590.8 |
| 3 | branch, first version | 58.3 | 84.3 | 146.4 | 558.8 | 2613.2 |
| 4 | main | 54.2 | 79.2 | 141.7 | 555.7 | 2526.7 |
| 4 | branch, first version | 63.1 | 94.3 | 153.8 | 614.9 | 2916.0 |

Load average 2.60 before, 2.47 after. After the change, 3 quick rounds (64 B and 64 KiB):
main 53.9, 54.0, 53.9 and 2362.8, 2556.0, 2382.2; branch 54.5, 53.9, 53.2 and 3245.0,
2564.0, 2737.5. The 6 rounds of the table in 3.2 printed only their summary:

```
    64 B  main best/median 53.8 / 54.2   branch 52.9 / 53.3
   512 B  main best/median 79.2 / 79.3   branch 71.1 / 73.7
  4096 B  main best/median 142.2 / 145.3   branch 125.9 / 130.8
 16384 B  main best/median 546.8 / 552.6   branch 533.9 / 536.1
 65536 B  main best/median 2457.0 / 2539.6   branch 2594.0 / 2656.2
```

### A.3 fiotest bench, 3.3

MB/s of the best of 15 runs, per run (A to F as in 3.3); a dash: the row was not printed.

| CH | Row | A | B | C | D | E | F |
|---|---|---|---|---|---|---|---|
| 4 KiB | file copy, read + write | 7294 | 7023 | 6773 | 7183 | 6166 | 6259 |
| 4 KiB | sendfile | 5600 | 5838 | 6460 | 6063 | 5742 | 5480 |
| 4 KiB | copy_file_range | 4912 | 5194 | 6334 | 6311 | 5704 | 5406 |
| 4 KiB | copy_file_range, dest +100 B | - | - | - | - | 4967 | 4907 |
| 4 KiB | pipe, write + read | 16259 | - | - | - | - | - |
| 4 KiB | pipe, vmsplice in + out | 14267 | - | - | - | - | - |
| 4 KiB | file to pipe to file, read + write | 3843 | - | - | - | - | - |
| 4 KiB | file to pipe to file, splice | 4218 | - | - | - | - | - |
| 64 KiB | file copy, read + write | 6182 | 8378 | 9162 | 9012 | 7963 | 7233 |
| 64 KiB | sendfile | 5257 | 6247 | 7217 | 7012 | 5586 | 5613 |
| 64 KiB | copy_file_range | 5536 | 5326 | 7190 | 7065 | 5606 | 5575 |
| 64 KiB | copy_file_range, dest +100 B | - | - | - | - | 10103 | 8308 |
| 64 KiB | pipe, write + read | 17413 | - | - | - | - | - |
| 64 KiB | pipe, vmsplice in + out | 18662 | - | - | - | - | - |
| 64 KiB | file to pipe to file, read + write | 5266 | - | - | - | - | - |
| 64 KiB | file to pipe to file, splice | 7999 | - | - | - | - | - |
| 1 MiB | file copy, read + write | 6973 | 5714 | 8229 | 8004 | 7385 | 6532 |
| 1 MiB | sendfile | 6272 | 5374 | 7167 | 7178 | 5896 | 5454 |
| 1 MiB | copy_file_range | 5894 | 5353 | 7253 | 7145 | 5853 | 5239 |
| 1 MiB | copy_file_range, dest +100 B | - | - | - | - | 10515 | 7159 |
| 1 MiB | pipe, write + read | 12940 | - | - | - | - | - |
| 1 MiB | pipe, vmsplice in + out | 15052 | - | - | - | - | - |
| 1 MiB | file to pipe to file, read + write | 4829 | - | - | - | - | - |
| 1 MiB | file to pipe to file, splice | 7277 | - | - | - | - | - |

Runs A, E and F ended with `ok    bench output intact`; B to D were filtered to the copy
rows.

### A.4 The first bench version, 3.3

```
 01:14:36 up  1:37,  1 user,  load average: 2,75, 3,41, 2,91
bench: file copy, read + write 64 KiB       best     0.95 ms =    8858 MB/s   first     4.14 ms
bench: file copy, sendfile                  best     0.47 ms =   17709 MB/s   first     1.13 ms
bench: file copy, copy_file_range           best     0.49 ms =   17167 MB/s   first     0.58 ms
bench: pipe, write + read 64 KiB            best     0.47 ms =   17830 MB/s   first     0.77 ms
bench: file -> pipe -> file, read + write   best     1.64 ms =    5100 MB/s   first     1.82 ms
bench: file -> pipe -> file, splice         best     1.16 ms =    7212 MB/s   first     2.72 ms
bench: file copy, read + write 64 KiB       best     0.87 ms =    9619 MB/s   first     3.83 ms
bench: file copy, sendfile                  best     0.60 ms =   13909 MB/s   first     1.18 ms
bench: file copy, copy_file_range           best     0.56 ms =   15000 MB/s   first     0.69 ms
bench: pipe, write + read 64 KiB            best     0.60 ms =   14046 MB/s   first     0.94 ms
bench: file -> pipe -> file, read + write   best     1.72 ms =    4867 MB/s   first     2.20 ms
bench: file -> pipe -> file, splice         best     1.08 ms =    7743 MB/s   first     1.49 ms
 01:14:37 up  1:37,  1 user,  load average: 2,61, 3,37, 2,90
```

### A.5 sparsebench, 3.4 and 4.1

```
1. today's dense files
  before                                       kernel heap in use     7679 KiB, memory claimed from the browser        9 MiB
  one byte written at 256 MiB: 31.6 ms
  after the write                              kernel heap in use   531967 KiB, memory claimed from the browser      521 MiB
  truncated and removed: 0.3 ms
  after removing the file                      kernel heap in use     7679 KiB, memory claimed from the browser      521 MiB
2. the same in the two layouts (in this program's memory)
  block table: one byte at 256 MiB 0.080 ms, table 4097 entries = 16 KiB + one block of 64 KiB
  extents: one byte at 256 MiB 0.045 ms, 1 extent of 4 KiB
  block table: 8 MiB sequential writes of 64 KiB                   0.400 ms
  extents: 8 MiB sequential writes of 64 KiB                       0.333 ms
  block table: 8 MiB sequential reads of 64 KiB                    0.376 ms
  extents: 8 MiB sequential reads of 64 KiB                        0.470 ms
  block table: 2048 random 4 KiB reads in 8 MiB                    0.485 ms
  extents: 2048 random 4 KiB reads in 8 MiB                        0.568 ms
  1000 scattered 512 B writes in 1 GiB: block table 21.44 ms, 972 blocks = 60 MiB of data + 63 KiB table
  1000 scattered 512 B writes in 1 GiB: extents 1.51 ms, 1000 extents = 4000 KiB of data
```

### A.6 The kfuzz runs of 2.5

2026-12-03, the stall A/B: node's exit code was 0 in all 64 runs. `proc-base`: 24 lines
`kfuzz: PASS`, 0 `FAIL`, 8 runs with neither (listed in 2.5); `proc-hup`: 32 `PASS`. The
negative result: branch 25 PASS and 5 FAIL with 6 at a time, 28 and 2 one at a time; main
27 and 3, 30 and 0. Each FAIL line read `kfuzz: FAIL seed N, heap difference 0, 0 names
left behind, ktest FAILED`, and the only failed ktest check in each was "a spinning
process is preempted (parent sleeps 40 ms, wakes on time)".

2026-12-01, seed 705 before the fix, with the temporary print in `proc_exit` and
`hangup()` (lines marked `DEBUG-TEMP`, removed before the commit):

```
[DEBUG-TEMP] hangup pty 3 by pid 4 fg 0 excl 0 locked 0
[DEBUG-TEMP] kill_foreground pty 3 sig 1 fg 0 by 4
[DEBUG-TEMP] hangup pty 3 by pid 7 fg 7 excl 0 locked 0
[DEBUG-TEMP] hangup session 1 cur sid 7 pgid 7; pid1 sid 1 pgid 1
[DEBUG-TEMP] pid 1 exits, code 257, from pid 7
```
