# File system calls: the files area

Part of the syscall parity work of 2026-12-01 (eight areas, one branch each). This file
covers the `files` area on branch `feat/syscalls-files`: every call in the area, its
status, how it is built, what was measured, how it is tested, and what is left for the
owners to choose.

All numbers were measured on 2026-12-01 under Node, on the shared laptop described in
PERFORMANCE.md, while seven other sessions were building and testing (load average 1.4
to 4.8, given next to each table). Treat them as noisy. Nothing here was run in a browser.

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

The kernel fuzzer, with the new `files` case, killed init with `SIGHUP`. `hangup()` in
`kernel/tty.c` worked out the terminal's session from "the first running process whose
group is the foreground group". After a pid was reused, a stale foreground group number
named a process of init's session, and init got the hangup. On Linux the session is the
terminal's own. Fixed: the pty records its session when its foreground group is set
(`TIOCSPGRP`), and hangup uses that. The old search is only the fallback for a terminal
whose group was never set. Seed 705, which failed in 3 of 4 runs before, passed 4 of 4.

## 3. Measurements

### 3.1 The cheap system call path, before and after

`sysbench --json`, 8 alternating runs of `main` (`b46a945`) and the branch, best / median
in ns. Load average 3.1 to 2.2. Taken before the pipe change of 3.2 (which only touches
the pipe code).

| Row | main | branch |
|---|---|---|
| `getppid` | 8.13 / 8.66 | 8.12 / 9.07 |
| read 64 B from `/dev/zero` | 29.42 / 30.54 | 28.93 / 29.56 |
| write 64 B to `/dev/null` | 14.04 / 15.30 | 13.91 / 13.96 |
| pipe write + read, 64 B | 55.29 / 55.64 | 55.72 / 55.95 |
| open + close | 125.13 / 133.34 | 124.85 / 127.65 |
| `stat` | 95.20 / 95.91 | 92.03 / 93.55 |
| `clock_gettime` | 71.55 / 71.70 | 71.58 / 71.75 |

No measurable difference: every gap is inside the spread of its column. The kernel grew
from 149,783 to 163,057 bytes (build with this whole branch, before the last fixes).

### 3.2 Pipes, before and after

A one-process write + read loop at five sizes, 6 alternating runs, best / median ns per
write + read. Load average about 2.5.

| Size | main | branch |
|---|---|---|
| 64 B | 53.8 / 54.2 | 52.9 / 53.3 |
| 512 B | 79.2 / 79.3 | 71.1 / 73.7 |
| 4 KiB | 142.2 / 145.3 | 125.9 / 130.8 |
| 16 KiB | 546.8 / 552.6 | 533.9 / 536.1 |
| 64 KiB | 2457 / 2540 | 2594 / 2656 |

A first version, with the FIFO checks inside `pipe_read` and `pipe_write`, was 7% slower
at 64 B (54 to 58 ns); moving the waiting cases out of line fixed that. The 64 KiB row is
about 5% slower and is not explained. That size is almost all memory copying, and the copy
code is the same.

### 3.3 Throughput against read and write

`fiotest bench`: 8 MiB moved, CH bytes per call, best of 15 runs, MB/s. Two runs, load
average 2.0 to 2.5. "read + write" is the same loop through a buffer in the program.

| CH | file copy: read + write | sendfile | copy_file_range | copy_file_range, destination 100 B along | pipe: write + read | vmsplice in + out | file to pipe to file: read + write | splice |
|---|---|---|---|---|---|---|---|---|
| 4 KiB | 6,200 to 7,300 | 5,500 to 6,500 | 4,900 to 6,300 | 4,900 | 16,259 | 14,267 | 3,843 | 4,218 |
| 64 KiB | 6,200 to 9,200 | 5,300 to 7,200 | 5,300 to 7,200 | 8,300 to 10,100 | 17,413 | 18,662 | 5,266 | 7,999 |
| 1 MiB | 5,700 to 8,200 | 5,400 to 7,200 | 5,200 to 7,300 | 7,200 to 10,500 | 12,940 | 15,052 | 4,829 | 7,277 |

What this shows:

- Splice from a file through a pipe into a file is 1.1 times as fast as read + write at
  4 KiB and 1.5 times at 64 KiB and 1 MiB.
- A file copy inside the kernel (sendfile, copy_file_range) is 5 to 25% slower than read
  + write when both files' buffers line up. Moving the destination 100 bytes along makes
  the same call 1.4 to 1.9 times faster, and then faster than read + write. The kernel's
  big buffers come from `kmalloc` with the same alignment, so source and destination
  addresses are equal modulo 4 KiB: the processor's store and load addresses alias. The
  fix is an option for the owners (4.4). An earlier run with the whole 8 MiB in one call
  measured sendfile at 0.47 ms against 0.95 ms for read + write (one run, not repeated).
- The sysparity tester of the review session (uc-os-dev) measured, at 4 KiB, in ns per
  call against the native Linux of the same machine: sendfile into a pipe plus the read
  250 (714 native), copy_file_range 289 (945), splice 275 (708), vmsplice 249 (753),
  close_range 40 (161), openat2 + close 628 (1,126), fadvise64 49 (160),
  F_GETPIPE_SZ 40 (178), FIONREAD 64 (199). Loaded machine; the reviewer's figures.

### 3.4 Sparse files today

A program that writes one byte at 256 MiB into a new file (`/tmp`, not persistent):

| | |
|---|---|
| time of the write | 31.6 ms |
| kernel heap in use, before / after | 7.5 MiB / 519.5 MiB |
| memory claimed from the browser, before / after | 9 MiB / 521 MiB |
| after removing the file | heap 7.5 MiB, claimed 521 MiB (wasm memory never shrinks) |

The buffer doubles to the next power of two above the end (`reg_reserve`), so a write at
N bytes costs up to 2N. 256 MiB plus one byte took 512 MiB.

## 4. Open: an owner needs to choose

### 4.1 The data layout of a regular file (sparse files)

Today a file is one contiguous buffer (`inode->data`, `size`, `cap`). Persistence (`store.c`)
already stores files as 64 KiB blocks (`'B'` keys).

Measured in a program (same engine, same wasm, not in the kernel), 8 MiB file:

| Layout | one byte at 256 MiB | 8 MiB in 64 KiB writes | 8 MiB in 64 KiB reads | 2048 random 4 KiB reads | 1000 scattered 512 B writes in 1 GiB |
|---|---|---|---|---|---|
| A. a table of 64 KiB blocks, a hole is a null entry | 0.080 ms; 16 KiB table + one 64 KiB block | 0.400 ms | 0.376 ms | 0.485 ms | 21.4 ms; 60 MiB of blocks + 63 KiB table |
| B. sorted extents, binary search | 0.045 ms; one 4 KiB extent | 0.333 ms | 0.470 ms | 0.568 ms | 1.5 ms; 1000 extents, 3.9 MiB |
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
  buffer. Measured gain, at 64 KiB and 1 MiB per call: 1.4 to 1.9 times for in-kernel
  file copies.

### 4.5 `O_ASYNC`, `F_SETOWN`, `F_SETSIG`

Signal-driven I/O: a `SIGIO` when a file becomes ready. Needs an owner per open file
(`struct file` has no field for it) and a call from every place that wakes readers or
writers. Options: not built (now: `EINVAL`); built on the readiness mechanism the
linux-only area is making for epoll; `F_SETOWN`/`F_GETOWN` stored but no signal (some
programs only set it). Not measured.

### 4.6 A new pty locked or unlocked

See 2.4. Linux: locked. Here: unlocked, because `term` does not call `unlockpt`.

## 5. Tests

| Suite | Result (2026-12-01, `build-files-new`) |
|---|---|
| `fiotest` (new, `bin/fiotest.c`, in `make test` as "file calls") | 141 checks, 0 failed |
| ktest | 344 checks, 0 failed; with `--args=users --admin` 62, 0 failed |
| libctest | 335, 0 failed |
| shell, sound, network, router, uconf, platform | 250 passed; 37; 89; 24; 66; 27 passed; 0 failed in each (`make test`, before the last fixes of this file) |
| kfuzz regress (7 kept seeds) | PASS |
| kfuzz with `files` (new opt-in case 61) | seeds 701 to 711, 20,000 calls each: all PASS, except one run of seed 710 in which ktest failed afterwards (see 6) |

One ktest expectation changed: opening a FIFO used to give `ENXIO`. It now checks that a
non-blocking reader opens it and that a non-blocking writer without a reader gets `ENXIO`.

kfuzz's new case is opt-in (`kfuzz SEED N files`): adding a case to the default switch
would change every kept seed's sequence.

Not tested: a sendfile or splice that blocks half way under load with several processes;
an inet socket as a sendfile destination; the desktop screenshots; anything in a browser.

## 6. Known problems

- kfuzz seed 710 with `files`, 20,000 calls, 4 workers: once, ktest failed after the run
  (2026-12-01, about 01:20, load average about 2.5, five other sessions busy). The
  failing check was not captured. Not reproduced in 4 reruns. ktest's preemption check is
  known to fail under load (STATUS.md), but it is not known that it was this one.
- The 64 KiB pipe row is about 5% slower than on `main` (3.2), not explained.
- In-kernel file copies are slower than read + write while buffers alias (3.3, 4.4).
