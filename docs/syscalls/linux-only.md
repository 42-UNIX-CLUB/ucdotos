# Linux-only interfaces

Branch `feat/syscalls-linux-only`, 2026-12-01. One of eight areas of the syscall parity
work (see the survey of the same day). This file covers the calls Linux has and POSIX does
not: epoll, eventfd, signalfd, timerfd, inotify, extended attributes, memfd_create and file
seals, rseq, pidfds, file handles, and a decision paper on io_uring and Linux AIO.

Nothing here is merged. Everything below was run on this branch under Node, unless it says
otherwise. Nothing was run in a browser.

## 1. Status of every call

| Call (asm-generic number) | Status | Notes |
|---|---|---|
| epoll_create1 (20) | done | `EPOLL_CLOEXEC` |
| epoll_ctl (21) | done | ADD, MOD, DEL; `EPOLLET`, `EPOLLONESHOT`, `EPOLLEXCLUSIVE` (accepted with Linux's checks; one process wakes at a time anyway), `EPOLLWAKEUP` dropped as Linux does without `CAP_BLOCK_SUSPEND`; `EPERM` for regular files and directories; nesting with `ELOOP` and the depth limit |
| epoll_pwait (22) | done | the signal mask is applied for the wait and put back after, through the state `rt_sigsuspend` uses; never restarted (EINTR after a handler, even with `SA_RESTART`) |
| epoll_pwait2 (441) | done | 64-bit `timespec`, as every time in this ABI |
| eventfd2 (19) | done | `EFD_SEMAPHORE`, `EFD_NONBLOCK`, `EFD_CLOEXEC`; blocking read and write |
| timerfd_create (85) | done | `CLOCK_REALTIME`, `MONOTONIC`, `BOOTTIME`, `REALTIME_ALARM`, `BOOTTIME_ALARM` (the last two need root, for `CAP_WAKE_ALARM`) |
| timerfd_settime (86), timerfd_gettime (87) | done | `TFD_TIMER_ABSTIME`; `TFD_TIMER_CANCEL_ON_SET` accepted but never fires: there is no `clock_settime` yet (time area); `TFD_IOC_SET_TICKS` |
| signalfd4 (74) | done | reads the caller's pending signals in the mask, with `ssi_pid`, `ssi_uid`, `ssi_code`, `ssi_status`; one instance per signal, because the kernel keeps one pending bit per signal (signals area) |
| pidfd_open (434) | done | always close-on-exec; readable when the process exits, `POLLHUP` too once it is reaped; a pidfd names a process, not a pid number (pids are reused at once here) |
| pidfd_send_signal (424) | done | with or without a siginfo; `EPERM` for a kernel or `SI_TKILL` code sent to another process |
| pidfd_getfd (438) | done | root, or every uid and gid of the target equal to the caller's (ptrace's rule, without capabilities) |
| memfd_create (279) | done | `MFD_CLOEXEC`, `MFD_ALLOW_SEALING`, `MFD_NOEXEC_SEAL`, `MFD_EXEC`; `MFD_HUGETLB` is `EINVAL`; `/proc/N/fd/M` reads `/memfd:NAME (deleted)` |
| fcntl `F_ADD_SEALS`, `F_GET_SEALS` | done | `SEAL`, `SHRINK`, `GROW`, `WRITE`, `FUTURE_WRITE`, `EXEC`; `F_SEAL_WRITE` never gives `EBUSY` because there are no mappings yet (memory area) |
| rseq (293) | done | registration, unregistration and Linux's checks; cpu is always 0 and no critical section is ever aborted (section 4) |
| inotify_init1 (26), inotify_add_watch (27), inotify_rm_watch (28) | done | every event but `IN_UNMOUNT`; `IN_ONESHOT`, `IN_MASK_ADD`, `IN_MASK_CREATE`, `IN_ONLYDIR`, `IN_DONT_FOLLOW`; `FIONREAD`; merging of identical events; `IN_Q_OVERFLOW` after 16384 queued events. Differences in section 4 |
| setxattr ... fremovexattr (5 to 16) | done | tmpfs's rules (section 4); kept in memory only |
| name_to_handle_at (264) | done | the handle is the inode number and a number drawn once per boot (8 bytes, type 1): inode numbers start again after a reload, so an old handle gives `ESTALE` instead of opening another file; `/proc` gives `EOPNOTSUPP` |
| open_by_handle_at (265) | done | root only (`CAP_DAC_READ_SEARCH`); a removed file gives `ESTALE` |
| setxattrat, getxattrat, listxattrat, removexattrat (463 to 466) | not built | Linux 6.13; easy on top of `kernel/xattr.c` |
| io_uring_setup, io_uring_enter, io_uring_register (425 to 427) | ENOSYS | decision paper, section 10 |
| io_setup, io_destroy, io_submit, io_cancel, io_getevents (0 to 4) | ENOSYS | decision paper, section 10 |
| eventfd (no 2), epoll_create, signalfd (no 4), inotify_init | not in asm-generic | the C library maps them onto the newer calls, as glibc does |

C library: `<sys/epoll.h>`, `<sys/eventfd.h>`, `<sys/signalfd.h>`, `<sys/timerfd.h>`,
`<sys/inotify.h>`, `<sys/xattr.h>`, `<sys/pidfd.h>`, `<sys/rseq.h>` (the structure only:
glibc has no wrapper either), `<sys/memfd.h>` (see section 7), and `name_to_handle_at`,
`open_by_handle_at` in `<fcntl.h>`. All in `libc/src/linux.c`. Numbers, constants and
layouts are in `abi/abi.h`, with Linux's values. `struct epoll_event` is 16 bytes with
`epoll_data_t` at offset 8: Linux's layout on every architecture except x86-64.

## 2. The readiness mechanism

Every file in this kernel signals readiness through wait queues. A wait queue (`waitq`) is
a 64-bit mask of pids; `wq_add` adds the caller, `wq_wake` wakes everyone in it and clears
it. A file's `poll(file, add)` method returns its ready mask.

epoll needs the opposite direction: a file must tell epoll when it changes, so that
`epoll_wait` looks only at what changed. The design, in `kernel/epoll.c`:

1. **Which queues does a file use?** epoll calls the file's poll method with `add = 2`.
   A capture sink (`wq_sink`) makes `wq_add` record each queue instead of adding a pid.
   Poll methods were changed from `if (!m && add) wq_add(&q)` to
   `if (POLL_WAIT(add, !m)) wq_add(&q)`: with `add` 0 or 1 they behave exactly as before,
   with 2 they name every queue that can change the answer, ready or not. Nine methods
   changed (pipe, tty master and slave, unix socket, inet socket, console, clipboard,
   input, sound, router channel). A new kind of file needs only this to work with ppoll,
   select and epoll.
2. **Remembering them.** Each recorded queue gets a link in a hash table keyed by the
   queue's address (128 buckets), and **bit 0** of the queue is set. Pid 0 is never a
   process, so the bit was free.
3. **Waking.** `wq_wake` was `m = *q; *q = 0; wake each pid`. Now it returns at once when
   the mask is 0, keeps bit 0, and when bit 0 is set calls `ep_woken(q)`, which puts the
   items watching that queue on their epoll's ready list and wakes the epoll's own queue.
   A queue nobody watches never sees bit 0 and pays nothing.
4. **epoll_wait** polls only the items on the ready list (with `add = 2`, which also
   refreshes the links when a file's queues change, for example a socket that connected).
   Level-triggered items that reported go back to the end of the list, as on Linux, so a
   busy file cannot starve the others. Items not looked at (maxevents reached) stay at the
   front.
5. **Safety without cleaning queues.** Bit 0 is written only while the queue is known to be
   alive: set right after the file's poll method named it, cleared by `ep_woken` when it
   finds no link left. Removing a link never writes to the queue, because the object that
   holds it may be freed already (a unix socket polls its peer's queue). A link to a freed
   queue costs memory until its item goes. If the address is reused by a new queue that
   someone watches, the old item gets a spurious wake-up, which only makes epoll poll that
   file again.
6. **Lifetime.** An item lives until `EPOLL_CTL_DEL`, the epoll's close, or the last
   reference to the watched file going (`file_put` calls `ep_file_gone` while any item
   exists). A duplicate descriptor keeps the item alive, as on Linux.
7. **A file naming more queues than fit** (2 inline links; today no file names more than
   2) is polled at every wait instead, and a blocked `epoll_wait` then looks again every
   10 ms. This path passes the whole suite in a build with 1 inline link
   (`make WARN="... -DEP_NLINK=1"`).

eventfd, timerfd, signalfd, pidfd and inotify descriptors are ordinary files with
wait queues and poll methods, so they work with ppoll, select and epoll through the same
path. signalfd and pidfd readers wait on a queue per pid, in side tables inside
`kernel/lnxfd.c` (`sig_wq[NPROC]`, `pidfd_wq[NPROC]`, 1 KiB together; `struct proc` is not
touched): a signal wakes only the readers of the process that got it, an exit only the
readers of the process that exited. One global queue each was measured first and cost too
much (section 5).

**What was not changed:** ppoll and select. They still poll every descriptor on every call
(they have to: they get a new set each time). Their code is untouched, and the poll methods
behave exactly as before for them.

How to take the mechanism out: revert `POLL_WAIT` to the old conditions, `wq_add` and
`wq_wake` in `kernel/proc.c` to their earlier three lines, and drop `kernel/epoll.c`. The
other descriptors do not depend on epoll.

### Alternatives that were weighed

| | Idea | Facts |
|---|---|---|
| A | epoll as a stored ppoll: every `epoll_wait` polls every watched file | No change to existing files. O(watched) per wait, like ppoll today: about 290 ns for 24 descriptors against 68 ns flat (section 5). Edge-triggered mode cannot be done correctly: a file that is always writable (most sockets) would report `EPOLLOUT` on every wait, and an `EPOLLIN | EPOLLOUT | EPOLLET` loop (nginx, tokio) would spin. |
| B | this design | Existing calls unchanged; 8 bytes of new code in `wq_wake`'s path, measured as no difference (section 5); O(ready) waits; correct edge-triggered mode. Costs a capture flag check in `wq_add` (only on blocking paths). |
| C | Linux's design: every wait queue becomes a list of entries with callbacks | Every `waitq` grows from 8 bytes to a list head; every `wq_add` allocates or embeds an entry; every driver changes. More memory per queue and per waiter, and a larger change to code other areas own, for the same O(ready). |

The owner's instruction for this area was to build the mechanism and to present any change
to how existing files signal readiness as an option first. B does not change what any
existing caller sees; it adds a third value of `add`. If the owners see the `POLL_WAIT`
change as such a change, the choice is between A and B above.

## 3. Shared files touched

For merging with the other seven areas. Every hook is one line behind a test of a counter
that is 0 while the feature is unused.

| File | Change |
|---|---|
| `abi/abi.h` | a new section at the end: numbers, constants, structures; `FIONREAD` and `ESTALE` guarded with `#ifndef` |
| `kernel/kernel.h` | `POLL_WAIT`, `struct wq_sink`, the comment on bit 0; prototypes of the hooks below; `after_unblock` declared |
| `kernel/proc.c` | `wq_add` (capture), `wq_wake` (bit 0, early return); `file_put` (epoll items, `IN_CLOSE_*`); `proc_free` (pidfd identity); `proc_exit` (pidfd readers) |
| `kernel/fork.c` | rseq registration on clone, its end on exec, and on a failed clone |
| `kernel/signal.c` | `wq_wake(&sig_wq)` in `sig_send`; `after_unblock` no longer static |
| `kernel/syscall.c` | one `case` group to `lnx_syscall`; `F_ADD_SEALS` and `F_GET_SEALS` in `sys_fcntl` |
| `kernel/vfs.c` | `inode_free` (seals, xattrs); seal checks in `reg_write` and `reg_truncate`; inotify in `reg_read`, `reg_write`, `reg_truncate`, `vfs_mknod_at`, `vfs_unlink_at`, `vfs_link_at`, `vfs_rename_nd`, `vfs_symlink_at` |
| `kernel/fs_sys.c` | `IN_OPEN` in `install`; `IN_ATTRIB` in chmod, chown, utimensat; `F_SEAL_EXEC` in chmod; `fs_at_find` and `fs_open_inode` for the handle and xattr code |
| `kernel/procfs.c` | `/proc/N/fd/M` names of the new descriptors |
| nine poll methods | `POLL_WAIT` (section 2) |
| `libc/include/fcntl.h` | the two handle calls |
| `bin/kfuzz.c` | a new case 61: the new calls with mostly valid arguments, and a sequence that puts the shared objects and new descriptors in an epoll, waits, and closes in random order |

New files: `kernel/epoll.c`, `kernel/lnxfd.c` (eventfd, timerfd, signalfd, pidfd, memfd,
rseq, the dispatcher), `kernel/inotify.c`, `kernel/xattr.c` (attributes and handles),
`libc/src/linux.c`, the eight headers, `bin/linuxtest.c`, `bin/pollbench.c`.

## 4. Behaviour that differs from Linux

- **rseq.** UC.OS has one CPU and never preempts or signals a program between two system
  calls, and Linux forbids system calls inside an rseq critical section. So a critical
  section can never be interrupted: the kernel writes `cpu_id = 0` once at registration and
  never has to abort one. If the owners choose a thread model with real parallelism, this
  must become a real implementation.
- **inotify.** There is no dentry cache, so an event about a file inside a watched
  directory is found through the file's one remembered name (`inode->alias`): a file with
  several hard links reports content events (`IN_MODIFY`, `IN_OPEN` and the rest) only to
  the directory of that name. `IN_DELETE_SELF` and `IN_IGNORED` come when the last name
  goes, not when the last descriptor closes. Reading a directory (`getdents64`) sends no
  `IN_ACCESS`. A watch holds its inode, as Linux pins it.
- **Extended attributes** are kept in memory. The persistent store does not save them, so
  they are gone after a reload (open question in section 8). Rules are tmpfs's: `user.*`
  only on regular files and directories, with the file's permissions, at most 128 KiB per
  inode; `trusted.*` only for root, and listed only for root; `security.*` readable by
  everyone, settable by root; `system.*` (POSIX ACLs) `EOPNOTSUPP`.
- **fstat on the anonymous descriptors** (epoll, eventfd, timerfd, signalfd, pidfd,
  inotify) reports a FIFO, as for pipes. Linux reports mode 0600 with no file type.
  `/proc/N/fd/M` does read `anon_inode:[eventfd]` and so on.
- **signalfd** keeps one pending instance per signal, because the signal code does
  (signals area). Signals that are blocked but ignored by default (`SIGCHLD`, `SIGWINCH`,
  `SIGURG`) are dropped by `sig_send` before they become pending; Linux queues them when
  they are blocked. The common `signalfd(SIGCHLD)` pattern (systemd, sd-event) therefore
  does not work yet. This is a one-line change in `kernel/signal.c`, which the signals area
  owns.
- **timerfd** counts expirations after the first from the clock when the program reads or
  polls, so the kernel timer fires once per read, not once per interval. A 1 ms timer
  nobody reads costs one callback. The kernel timer list (`kernel/timer.c`) is a sorted
  list with O(n) insertion; the time area may replace it.
- **Accepted and ignored:** `EPOLLRDHUP` (no file reports it yet; sockets report
  `EPOLLHUP`; see section 7), `TFD_TIMER_CANCEL_ON_SET` (no `clock_settime`), `IN_EXCL_UNLINK`.
- **Lookups that are linear:** `epoll_ctl` finds an item in its instance's list. Measured
  (section 5) at about 1.6 ns per item, under 100 ns at the 64-descriptor limit, so it stays
  a list; an fd-indexed table would add 256 bytes to every instance. If the descriptor limit
  is raised (Linux programs expect 1024), it should become a hash keyed by fd; the memfd seal check walks the list of memfds, but only for
  a write to a file with no name, and only while some memfd has seals.
- **Limits.** Kernel memory never shrinks (wasm memory only grows), so every object has a
  bound. Mechanical choices; change the `#define`s at the top of each file.

  | Object | Bound | Worst case |
  |---|---|---|
  | epoll items | 16384 in the machine, then `ENOSPC` (Linux: `max_user_watches`) | 1.3 MiB |
  | inotify instances | 128 in the machine, then `EMFILE` (Linux: `max_user_instances`) | 128 x 64 bytes |
  | inotify watches | 8192 in the machine, then `ENOSPC` | 256 KiB |
  | queued inotify events | 16384 per instance and 16384 in the machine, then one `IN_Q_OVERFLOW` | about 0.8 MiB with short names, 5 MiB with 255-byte names |
  | extended attributes | 64 KiB per value (`E2BIG`), 128 KiB per inode for `user.*` and 128 KiB for all namespaces together, 4 MiB in the machine (`ENOSPC`) | 4 MiB |
  | eventfd, timerfd, signalfd, pidfd, memfd metadata | one per open file: 64 processes x 64 descriptors | 4096 x 176 bytes, 0.7 MiB |
  | memfd contents | none, like any regular file | the open question about capping file size (STATUS.md) |
  | signalfd and pidfd wait tables | static | 1 KiB |

## 5. Measurements

Under Node 26, on a machine shared with seven other sessions. Base: `main` at `b46a945`.
New: this branch. Each number is the best batch of a run, in nanoseconds per call.
`bin/pollbench.c` (new) and `bin/sysbench.c` (existing), both following
`docs/PERFORMANCE.md`. Runs alternate base and new, half of them starting with each, so
neither always runs first.

An A/A control (base against itself, 8 rounds) varied by up to 10% between identical builds
at load 3 to 4, so differences smaller than that are noise.

**pollbench, 16 rounds each, load average 1.2 to 1.6:**

| Row | base min | new min | base median | new median |
|---|---|---|---|---|
| getppid | 8.1 | 8.2 | 8.4 | 8.3 |
| pipe write+read 1 byte (nothing watches it) | 51.6 | 52.4 | 55.8 | 56.3 |
| ppoll 1 idle | 95.2 | 94.7 | 104.7 | 104.3 |
| ppoll 8 idle | 147.9 | 142.6 | 160.8 | 158.4 |
| ppoll 24 idle | 290.2 | 260.6 | 313.8 | 287.6 |
| ppoll 1, 1 ready | 95.7 | 94.5 | 102.0 | 103.1 |
| ppoll 8, 1 ready | 147.4 | 142.8 | 152.6 | 155.4 |
| ppoll 24, 1 ready | 297.5 | 267.9 | 318.8 | 297.2 |
| pipe write+read, watched by 3 epolls | | 60.1 | | 63.8 |
| epoll 1 idle | | 68.1 | | 73.8 |
| epoll 8 idle | | 68.1 | | 74.2 |
| epoll 24 idle | | 68.1 | | 73.2 |
| epoll 1 watched, 1 ready | | 96.5 | | 104.6 |
| epoll 8 watched, 1 ready | | 97.4 | | 107.2 |
| epoll 24 watched, 1 ready | | 99.1 | | 106.1 |

"idle" means nothing is ready and the timeout is 0. A process has 64 descriptors, so 24
pipes is the largest set the benchmark can make. epoll stays flat as the set grows; ppoll
grows by about 8.5 ns per descriptor. At one descriptor ppoll is faster (95 against 68 idle,
but 95 against 97 with one ready). A pipe that epoll watches costs about 8 ns more per
round trip (two wake-ups, each a hash lookup).

At load 4 to 5 an earlier run showed the unwatched pipe 4% to 8% slower in the new build;
the A/A control at the same load varied as much, and the quiet run above shows no
difference. I did not find anything on that path that changed: the kernel files are
compiled one by one, `pipe_read` and `pipe_write` call `wq_wake` as before, and `wq_wake`
now returns earlier when its queue is empty.

**sysbench, 6 runs each, load 1.6 to 1.8:**

| Row | base min | new min | base median | new median |
|---|---|---|---|---|
| getppid | 8.8 | 9.0 | 9.4 | 9.1 |
| read 64 B /dev/zero | 32.5 | 32.5 | 34.9 | 33.3 |
| write 64 B /dev/null | 15.1 | 15.1 | 15.6 | 15.7 |
| pipe write+read 64 B | 63.3 | 59.2 | 67.6 | 62.9 |
| open + close | 140.4 | 132.8 | 151.3 | 138.3 |
| stat | 105.4 | 103.2 | 113.4 | 104.9 |

`open + close` passes the two new inotify tests (`install` and `file_put`) and the epoll
test in `file_put`: no cost is visible.

**Kernel memory per object** (`linuxtest mem`: the kernel heap before and after making 20
of each, divided by 20; allocations are rounded up to 16 bytes plus an 8-byte header):

| Object | Bytes |
|---|---|
| epoll item (one watched descriptor) | 80 |
| epoll instance, with its open file | 80 |
| eventfd | 80 |
| timerfd | 112 |
| signalfd | 48 |
| pidfd | 48 |
| memfd, empty | 176 |
| inotify watch | 32 |
| inotify event without a name | 32 |
| first extended attribute of an inode (name 6 bytes, value 4) | 80 |
| each further one | 32 |

For comparison, Linux on 64-bit spends about 128 bytes on an epoll item plus about 56 per
wait queue it hooks into (one or two for a socket). An item here is 80 bytes with its two
queue links inline. It was 96 with three inline links; no file uses three.

**epoll_ctl** (`pollbench ctl`; the item looked for is the last one in the list):

| Watched | ADD + DEL | MOD |
|---|---|---|
| 1 | 95 | 47 |
| 16 | 123 | 68 |
| 56 | 181 | 135 |

**Waking readers** (`pollbench wake-sig N`, `wake-pid N`): N processes block in epoll on a
signalfd or a pidfd that the event does not concern; the parent sends itself a blocked
signal 1000 times (with a 0.1 ms sleep between), or spawns and reaps a short process 200
times. "Readers' CPU" is the CPU time those N processes used, divided by the number of
events. It includes their own start-up spread over the run.

| | 1 reader | 8 readers | 32 readers |
|---|---|---|---|
| signal, one global queue | 7.0 us | 101 us | 910 us |
| signal, a queue per pid | 0.4 us | 3.2 us | 17.9 us |
| exit, one global queue | 9.6 us | 151 us | 1610 us |
| exit, a queue per pid | 2.3 us | 11.7 us | 57.4 us |

Each needless wake-up of a blocked reader cost 28 to 50 us (resuming its stack, running
`epoll_wait` again, parking it again). That is why the queues are now per pid.

**timerfd while another process computes** (`pollbench timer-spin`: a 20 ms interval timer,
a second process calling `getppid` in a loop). The host fires the kernel's timer list only
when the JavaScript event loop reaches its timer phase, which a busy process delays; it
does wake sleeping processes whose deadline has passed at every yield. A blocking read now
waits with the time left as its deadline, so it is woken at a yield.

| | Before | Now |
|---|---|---|
| blocking `read`, 25 expirations | 205 s, longest gap 12.2 s | 505 ms, longest gap 24.9 ms |
| `epoll_wait`, 10 expirations | not run | 80 s, longest gap 8.2 s |

The expirations were always counted right (10280 in 205 s); only the wake-up was late.
`epoll_wait` and ppoll on a timerfd still depend on the host firing kernel timers at each
yield, which the time area has done on its branch (section 7).

**Not measured:** the cost of a write to a file while an inotify watch exists somewhere
(each write then makes two hash lookups); anything in a browser.

## 6. Tests

| Suite | Result on this branch |
|---|---|
| `node tools/run.mjs --init=/bin/linuxtest` (new) | 220 checks, 0 failed (several runs); 212 of 212 (before the last four checks were added) in a build with `-DEP_NLINK=1`, which sends eventfd and sockets through the fallback of section 2 |
| kernel, `--init=/bin/ktest` | 344 checks, 0 failed |
| kernel with users, `--args=users --admin` | 62 checks, 0 failed |
| C library | 335 checks, 0 failed |
| shell and tools | 250 passed |
| sound | 37 checks, 0 failed |
| network | 89 checks, 0 failed |
| router | 24 checks, 0 failed |
| dotfile parser | 66 checks, 0 failed |
| platform link | 27 passed, 0 failed |
| desktop screenshots | six taken and looked at: same as before |
| kfuzz | `regress` PASS (ktest ok); seeds 1, 2, 3 (20,000 calls, no ktest), 11 to 14, 31 to 35 and, after the review fixes, 41, 42, 51 and 52 (30,000 calls, ktest ok after each): all PASS, heap difference 0, no names left behind. With the new case, a verbose run of 8,000 calls made 77 successful `epoll_ctl` calls and 41 waits that returned events. All traps seen in seed 2 with stack traces were inside kfuzz's own workers (`memcpy` from deliberately bad pointers), none in the kernel; the base build on the same seed has a similar number |

`linuxtest` covers, among others: level, edge and one-shot modes; a full pipe's write end
and the edge when room appears; hangup and error bits reported without being asked for; a
duplicate descriptor keeping an item alive; fairness between level-triggered items;
blocking waits woken by another process; timeouts; epoll inside ppoll and inside epoll;
loops and depth; EINTR with `SA_RESTART`; `epoll_pwait`'s mask; a listening unix socket;
eventfd's semaphore mode and its maximum; timerfd's one-shot, interval counting, absolute
times and disarming; signalfd from another process; pidfd across the reuse of a pid;
memfd's seals and memory being given back; rseq's error cases and a new program starting
unregistered; inotify's events, cookies, merging, one-shot, overflow-free reading,
`FIONREAD`; every xattr error; handles going stale after unlink; the `/proc` names.

**Not tested:** anything in a browser; inotify's `IN_Q_OVERFLOW` (16384 events); the
65536-item and 8192-watch limits; epoll with the pty master and slave (the code path is the
same `POLL_WAIT` as the others); xattrs and handles as a non-root user beyond what kfuzz's
workers (uid 1000) do; `TFD_TIMER_CANCEL_ON_SET`.

## 7. Dependencies on other areas

| Area | What this area needs from it |
|---|---|
| signals | Blocked signals that are ignored by default must be kept pending (see section 4), or `signalfd(SIGCHLD)` does not work. Fixed on the signals branch (2026-12-01). Agreed interface: that branch exports `sig_dequeue(p, mask, &k_siginfo)` and `sig_pending_set(p)`; whichever branch merges second moves `wq_wake(&sig_wq[p->pid])` into `sig_send_info` after the enqueue and switches `sfd_read` and `sfd_poll` to those two functions (the signals branch removes the `sig_pid`, `sig_code`, `sig_status` arrays this code reads today). To make that small, every use of signal state in this area goes through four helpers marked `MERGE`: `sfd_pending` and `sfd_take` in `kernel/lnxfd.c` become `sig_pending_set` and `sig_dequeue`; `mask_begin` and `mask_end` in `kernel/epoll.c` become the signals branch's `sig_mask_begin` and `sig_mask_end`, and `after_unblock` goes back to static. That branch also changed how EINTR is decided (the C library decides it); epoll_wait uses `block_nr`, which keeps "never restarted" there. Real-time signals and queued siginfo for signalfd to read more than one instance. `ppoll` with a signal mask, and ppoll and select returning EINTR (never restarted) as Linux does: today ppoll ignores its mask argument and restarts with `SA_RESTART`. |
| time | `clock_settime`, for `TFD_TIMER_CANCEL_ON_SET`. If the timer list is replaced, timerfd uses `timer_set` and `timer_cancel` only. The host change that fires kernel timers at each yield (done on the time area's branch): without it, epoll and ppoll on a timerfd wake seconds late while another process computes (section 5). `linuxtest` does not depend on it. |
| files and network | `EPOLLRDHUP`: unix sockets (`sock_poll` in `kernel/sock.c`, when the peer closed or shut down its writing side, `s->hup`) and TCP (`tcp_poll` in `kernel/tcp.c`, when the FIN arrived) should report it with `POLLRDHUP` 0x2000. Neither file is this area's. The files branch now reports it for unix sockets, with `socketpair`; `linuxtest` has a socketpair case that is skipped while `socketpair` is missing and must pass after the merge (not run against that branch yet). TCP is still unowned. |
| memory | `mmap` of a memfd (shared buffers between processes, which is what memfd is mostly used for) and `MAP_SHARED`; then `F_SEAL_WRITE` must fail with `EBUSY` while writable shared mappings exist, and `F_SEAL_FUTURE_WRITE` must block new writable mappings. A `<sys/mman.h>` that declares `memfd_create`: until it exists, the prototype is in `<sys/memfd.h>`; once it does, it should include that file. |
| threads | With threads, epoll waits, signalfd masks and rseq all have per-thread parts. The readiness mechanism does not depend on the thread model, but `wq_wake` waking pids does. |
| processes | `waitid(P_PIDFD)`; a pidfd for a thread (`PIDFD_THREAD` is accepted and treated like a process). The pidfd identity counter (`pidgen` in `kernel/lnxfd.c`) could move into `struct proc` if the processes area adds a generation there. |
| files | `fstat` mode for anonymous descriptors (section 4); `O_TMPFILE` (memfd shows how to make an unnamed inode). A `syscall()` function in the C library: many Linux programs call these calls through it, and the C library has none. |

## 8. Open questions for the owners

1. **Do extended attributes persist?** (a) Memory only, as now: lost on reload; (b) saved
   by the persistent store with the file: a new record type in `kernel/store.c` and
   `boot/store.mjs`, and a store schema change; (c) only `user.*` persisted. Packages that
   use them: `tar --xattrs`, `rsync -X`, some of dpkg's maintainer scripts through
   `setcap` (`security.capability`).
2. **Should `lx` forward these calls to the kernel?** Today `lx` returns ENOSYS for epoll,
   eventfd, signalfd, inotify and pidfd, fakes xattrs (get gives `ENODATA`, list gives an
   empty list) and builds memfd from a file in `/tmp`. Section 11 has what forwarding
   would need per call. `lx` is another area's code.
3. **Should `linuxtest` join `make test`** and the table of suites that must stay green?
4. **The limits** in section 4: keep, raise, or make them per user as Linux does.
5. **The `POLL_WAIT` change** (section 2), if it counts as a change to how existing files
   signal readiness: B (as built) or A.

## 9. Review

The uc-os-dev session reviewed a snapshot of this branch taken at about 01:15, before the
tests, the C library part and this file existed. Its findings and what was done:

| Finding | Done |
|---|---|
| no functional tests | `bin/linuxtest.c` |
| no C library wrappers or headers | `libc/src/linux.c` and eight headers |
| no decision paper, no `docs/syscalls/linux-only.md` | this file, section 10 |
| blocked default-ignore signals dropped before signalfd sees them | signals area (section 7); the reviewer told that session too |
| one global queue each for signalfd and pidfd readers | kept, documented in section 2: one queue is 8 bytes; per-process queues would add 8 bytes to every `struct proc` and a field in another area's structure |
| rename cookies could repeat between plain renames and `RENAME_EXCHANGE` | one counter, `fsn_cookie()` |
| a failed copy in `epoll_wait` left items marked ready but on no list | the list is put back together first; unreachable in practice, since the whole buffer is checked before anything is copied |
| an unconnected unix socket named no queue, so epoll never heard of it after it connected | it names its receive queue with `add = 2`; a new check, which fails without the fix |
| linear lookups; `EPOLLRDHUP`, `TFD_TIMER_CANCEL_ON_SET`, `IN_EXCL_UNLINK` ignored | the seal check skips every file that has a name; the rest is documented in section 4 |
| file handles assumed inode numbers survive a reload | they do not: handles carry a number drawn once per boot and give `ESTALE` after a reload |
| linuxtest in `tools/test.sh` | left to the owners (section 8, question 3): it changes what must stay green |

A second round from the same session asked for measurements of the `epoll_ctl` lookup, the
global signalfd and pidfd queues, memory bounds, timerfd against a busy process, and
`EPOLLRDHUP`; the results are in sections 4, 5 and 7. The cross-system tester (sysparity)
then compared 33 calls with Linux 7.2.8 on the build machine: two differences in extended
attributes were fixed (a name with nothing after `user.` is `EINVAL`; reading a `trusted.*`
attribute without privilege is `ENODATA`, writing it `EPERM`), both with new checks.

## 10. io_uring and Linux AIO: a decision paper

Both are asynchronous I/O interfaces. Neither is POSIX. Both return ENOSYS today.

**Who uses them.** io_uring: liburing users (QEMU, some databases, `tokio-uring`), and
libuv (Node) for file operations since libuv 1.45, which falls back to its thread pool on
ENOSYS. Several deployments turn io_uring off on purpose: Linux has a
`kernel.io_uring_disabled` sysctl, and Google has said it disabled io_uring on ChromeOS,
Android apps and its production servers because of the number of security bugs found in it
(Google security blog, 2023). Software meant to run everywhere therefore already copes
with ENOSYS. Linux AIO (`io_setup` and the rest, used through libaio): databases with
`O_DIRECT` (MySQL InnoDB, ScyllaDB); glibc's POSIX `aio_*` functions do not use it (they
use threads in user space).

**What makes them hard here.** io_uring's normal setup maps two rings and an array of
submission entries from the kernel into the process with `mmap`. In UC.OS each process has
its own wasm memory and the kernel cannot share pages with it. Linux 6.5 added
`IORING_SETUP_NO_MMAP`, where the process supplies the ring memory itself; with that, the
kernel could read submissions and write completions through the copy shim, at
`io_uring_enter`. libaio reads its completion ring directly at the address `io_setup`
returns, and falls back to the `io_getevents` system call when the ring's magic number does
not match.

| Option | What it gives | Cost |
|---|---|---|
| A. ENOSYS, as now | Programs take their fallback paths (libuv's thread pool, plain read and write) | nothing |
| B. Synchronous emulation of Linux AIO | `io_submit` does each read or write at once and queues a completion for `io_getevents`; `io_setup` returns an id that is not a ring, so libaio uses the system call | about 200 lines; no speed gain (one thread); a program that relies on overlapping I/O gets none |
| C. Synchronous io_uring with `IORING_SETUP_NO_MMAP` only | Programs that ask for that flag work; the rest get `EINVAL` from setup and fall back | large (io_uring has about 60 operations); liburing asks for `NO_MMAP` only when told to, so most programs would still take setup's error path; no speed gain |
| D. Wait for the thread and Worker decision | With shared memory and a second thread, completions could really overlap, and rings could be shared | depends on the decision in DECISIONS.md section 3 |

No recommendation, as the rules ask. Facts that matter for the choice: no program in the
image uses either interface; `lx` returns ENOSYS for both as well.

## 11. What the "any distribution in the browser" goal needs from this area

Distribution programs run only through `lx` today (riscv64, `docs/LINUX-BINARIES.md`),
which has its own system call layer on top of this kernel.

| Call | `lx` today | Better in the kernel? | Native wasm programs need it? |
|---|---|---|---|
| epoll | ENOSYS | Yes: readiness of real files lives in the kernel. `struct epoll_event` has the same 16-byte layout on riscv64, so `lx` could pass the guest's buffer straight through; the signal mask of `epoll_pwait` has to be handled inside `lx`, which emulates the guest's signals | Yes, for event loops (libuv, glib, nginx ported to UC.OS) |
| eventfd | ENOSYS | Yes, plain forwarding | Yes, with epoll |
| timerfd | not handled (ENOSYS) | Yes; `struct itimerspec` matches riscv64 byte for byte for valid values | Yes, with epoll |
| signalfd | ENOSYS | No: the guest's signal mask and pending signals live in `lx`. It must be emulated there | Yes |
| pidfd | ENOSYS | Probably, but it depends on whether a guest's pids are the kernel's pids; I did not check how `lx` maps them | Yes, for process supervisors |
| inotify | ENOSYS | Yes, with `lx`'s path translation for `add_watch` | Yes: file managers, editors, build watchers |
| xattr | faked | Yes, with path translation | `tar`, `rsync`, packages using `setcap` |
| memfd | emulated with a file in `/tmp` | Yes, if `lx` also needs seals or no leftovers in `/tmp`; mapping it stays `lx`'s work | Yes, once mmap exists |
| rseq | ENOSYS (glibc carries on) | No: the area is in guest memory, and `lx` could write cpu 0 itself | No |
| file handles | not handled | Yes, with path translation | systemd uses them for mount ids and falls back without |

## 12. WASM-first review

Asked for by the owner on 2026-12-04. The question for each part of this branch: is it a
Linux mechanism carried over as it is, or was it designed for how this machine works?
Facts only, no recommendation, and nothing below has been changed in the code. Line numbers
are at commit `7e63d7e`.

Three facts about the machine decide most of the answers:

- **A blocked process is a parked JSPI stack.** Waking it means the host resumes the
  stack, the libc retries the call, and the kernel runs the call again from the start.
  Section 5 measured 28 to 50 us for each needless wake-up of a reader blocked in
  `epoll_wait`. A whole `epoll_wait` that finds nothing costs 68 ns. On this machine the
  wake-up costs about 400 to 700 times as much as the scan, so what matters is how many
  resumes a design causes, more than how much it scans. Linux has the opposite balance: a
  wake-up there is a cheap context switch.
- **Kernel memory never shrinks.** It is one wasm memory, and `memory.grow` cannot be
  undone. Linux gives pages back through the slab allocator. Here every peak is kept until
  reload, which is why every object kind has a bound (section 4).
- **There are no interrupts and no shared memory between processes.** Timers fire only
  when the host's event loop reaches its timer phase. Each process has its own memory, so
  the kernel can only reach it through the copy shim.

### 12.1 Parts that carry a Linux mechanism over

**1. epoll's ready list fed by wake-up callbacks.**
- Where: `kernel/epoll.c:35-121` (links, `ep_woken`, `ep_capture`), `kernel/proc.c:32-42`
  (`wq_add` capture, bit 0 in `wq_wake`), `kernel/kernel.h:56-61` (`POLL_WAIT`, `wq_sink`).
- What: this is Linux's shape. Each watched file hooks its wait queues, a wake-up puts the
  item on a ready list, and `epoll_wait` looks only at that list. The bit-0 trick and the
  capture sink adapt it to the pid-mask queues. The goal is still Linux's goal: less
  scanning per call.
- Why it does not fit: scanning was never the expensive part here. With 24 descriptors
  the design saves about 0.2 us per call (68 ns against 290 ns for ppoll). One resume
  costs 28 to 50 us. The design does nothing to the number of resumes. A process woken by
  a ready item still resumes, re-enters `epoll_wait` and runs `collect` again.
- Cost, measured: 80 bytes per item, plus about 8 ns more per wake-up of a watched pipe
  (section 5). Not measured: what share of real event-loop time goes to resumes rather
  than to the kernel.
- What a wasm-first version would look like: one built to cut resumes. Both sides are
  wasm, and the kernel can write into a parked process's memory through the copy shim. So
  at wake-up time, the kernel could write the ready events straight into the buffer the
  parked `epoll_wait` gave and resume the process with the count as its result, with no
  retry. Several wake-ups before the process runs again could be merged into one resume.
  Both changes touch the block/retry contract (`host.block`, `-ERESTARTSYS`), which is
  shared by every blocking call, not only epoll.

**2. `epoll_wait` re-run from the start on every wake-up.**
- Where: `kernel/epoll.c:317-343` (`ep_wait`), `kernel/epoll.c:301-315`
  (`mask_begin`, `mask_end`).
- What: this follows the kernel's general retry rule rather than a Linux design. Each run
  checks the descriptor and the buffer again (`user_ok`), runs `collect` again, and for
  `epoll_pwait` sets and restores the signal mask through the `rt_sigsuspend` state.
- Why it does not fit: Linux sleeps inside the call and continues from where it slept.
  Here, every spurious or merged wake-up repeats all of the call's set-up work.
- Cost: not measured separately. It is part of the 28 to 50 us per wake-up above.
- What a wasm-first version would look like: as in item 1, results delivered at wake-up
  so the call is not re-run. Or the set-up kept between runs in the process (like
  `sleep_until`), so a re-run only collects.

**3. One host call per woken pid.**
- Where: `kernel/proc.c:42`. The loop is older than this branch; epoll and the per-pid
  signalfd and pidfd queues use it.
- What: `wq_wake` calls `host_wake(pid)` once for each bit, which is one crossing into
  JavaScript per process.
- Why it does not fit: the queue is already a 64-bit mask. The host could take the whole
  mask in one call.
- Cost: in section 5, waking 32 readers on one global queue cost 910 us per signal.
  The per-pid queues brought that to 18 us by waking fewer processes, not by making each
  wake cheaper. The crossing itself was not measured apart from the resume.
- What a wasm-first version would look like: `host_wake_mask(u64)`, one crossing per
  wake-up. That is a change to `boot/host.mjs` and the kernel's imports.

**4. Pointer-linked items in the kernel heap.**
- Where: `kernel/epoll.c:37-55` (`struct epitem`, `struct eventpoll`), `kernel/epoll.c:182`
  (`find`, a linear list), the hash tables `wtab` and `ftab` (`kernel/epoll.c:58-59`).
- What: separately allocated items in linked lists, as in Linux (which uses a red-black
  tree and slab caches).
- Why it does not fit: each `kzalloc` costs an 8-byte header and rounding to 16 bytes, and
  freed blocks stay in the kernel's heap for good. Following pointers through a wasm memory
  costs a bounds-checked load for each hop. The machine has a small, fixed size: 64
  processes with 64 descriptors each (NPROC, the descriptor limit).
- Cost, measured: 80 bytes per item. `epoll_ctl MOD` takes 47 ns with 1 watched and 135 ns
  with 56 (section 5). The bound is 16384 items, at most 1.3 MiB kept for good.
- What a wasm-first version would look like: tables of fixed size that use the small limits.
  For example, one slot per (process, descriptor) for each instance, in one allocation made
  when the instance is created. The ready list would be a bitmask of descriptors (64 bits for 64
  descriptors), and the lookup an index instead of a list walk. Memory would be known in
  advance and never fragment. This version is tied to the 64-descriptor limit; if that
  limit grows (Linux programs expect 1024), the tables grow with it.

**5. Polling every 10 ms for files with too many queues.**
- Where: `kernel/epoll.c:26`, `kernel/epoll.c:341`.
- What: a file that names more than 2 wait queues is polled at each wait, and a blocked
  `epoll_wait` wakes every 10 ms to look again.
- Why it does not fit: each look is a full resume (item 1), 100 times a second, even when
  nothing has changed.
- Cost: no file in the tree names more than 2 queues today, so this path runs only in the
  `-DEP_NLINK=1` test build. Not measured.
- What a wasm-first version would look like: no time-based polling. Either every file is
  limited to the inline links, or the links are grown on demand.

**6. timerfd built on host timer callbacks.**
- Where: `kernel/lnxfd.c:82-131` (`tfd_fire`, `tfd_arm`, `tfd_poll`).
- What: like Linux's hrtimer, an armed timerfd starts a kernel timer, and its callback
  wakes the readers. The expirations are counted lazily from the clock
  (`kernel/lnxfd.c:89`). That part was designed for this machine: a 1 ms timer that nobody
  reads costs one callback.
- Why it does not fit: there are no timer interrupts. The host runs the kernel's timer
  list only when its event loop reaches the timer phase, and a busy process delays that.
  A blocking `read` was changed to sleep with the time left (`kernel/lnxfd.c:115-119`),
  because sleeping processes are checked at every yield. `ppoll` and `epoll_wait` on a
  timerfd still rely on the callback.
- Cost, measured (section 5, `pollbench timer-spin`, 20 ms timer beside a busy process):
  a blocking read now takes 505 ms for 25 expirations; it was 205 s. `epoll_wait` took 80 s
  for 10 expirations, with a longest gap of 8.2 s.
- What a wasm-first version would look like: deadlines instead of callbacks. While epoll
  or ppoll gathers readiness, each timerfd would report its next due time, and the call
  would block with the earliest one, as the blocking read does now. The time area's host
  fix, which fires kernel timers at every yield, attacks the same problem from the host
  side (section 7).

**7. inotify events as separate variable-size allocations.**
- Where: `kernel/inotify.c:44-63` (`queue`: one `kzalloc` per event, sized by its name),
  `kernel/inotify.c:112-135` (`in_read`: two copies through the shim per event).
- What: a linked queue of events, as Linux's fsnotify keeps them, with Linux's merging of
  identical events in a row.
- Why it does not fit: allocations of many sizes break up a heap that never shrinks. A
  burst of events leaves its peak behind for good. Reading makes 2 copies per event
  instead of one per read.
- Cost: 32 bytes for an event without a name (section 5). The bound is 16384 events in the
  machine, up to 5 MiB with 255-byte names. Not measured: read speed, and fragmentation
  after bursts.
- What a wasm-first version would look like: one ring buffer per instance, made at
  `inotify_init1` with a fixed size. Events would be written into it already in the Linux
  record format, so `read` becomes one or two shim copies (two when the ring wraps) and
  memory is fixed per instance. Overflow would be reported as now (`IN_Q_OVERFLOW`).

**8. Extended attributes kept in kernel memory.**
- Where: `kernel/xattr.c:14-49` (side hash, `xnode`, `xattr`), `kernel/xattr.c:85-119`
  (`do_set`: one `kmalloc` per attribute).
- What: attributes are kept in memory beside the inode, like tmpfs.
- Why it does not fit: tmpfs can give the memory back; this heap cannot. Up to 4 MiB of
  attributes would stay in kernel memory for good, and none of it survives a reload,
  because `kernel/store.c` does not save it (open question 1, section 8).
- Cost, measured: 80 bytes for the first attribute of an inode, then 32 bytes each, plus
  the name and value (section 5).
- What a wasm-first version would look like: attributes kept where persistent file data
  is kept, as records of the store that `boot/store.mjs` writes to IndexedDB, and read on
  demand. Or packed into one block per inode, freed and reused with that inode, instead of
  one allocation per attribute. Either touches the persistence area's code and its open
  questions (`docs/PERSISTENCE.md`).

**9. memfd as a sealed file with no name.**
- Where: `kernel/lnxfd.c:361-426`.
- What: Linux's API: a file with no name in no directory, with seals.
- Why it does not fit: on Linux, the reason for memfd is shared memory. Two processes map
  the same pages (`MAP_SHARED`), as Wayland buffers, sealed shared memory and JIT
  double-mapping do. Here each process has its own wasm memory, nothing can be mapped into
  two processes, and the kernel has no `mmap` on `main` (the memory area's work). A memfd
  is therefore an ordinary file whose contents live in kernel memory, reached by `read` and
  `write` through the copy shim. The `F_SEAL_WRITE` check for writable mappings
  (`kernel/lnxfd.c:399`) has nothing to check.
- Cost: 176 bytes empty (section 5), plus its contents in kernel memory, which never
  shrinks. Not measured: anything that maps a memfd, since there is no mapping.
- What a wasm-first version would look like: a memfd backed by its own wasm memory object,
  kept by the host. The host could import that memory into each process that maps it
  (multi-memory, as the copy shim already uses), so the processes really share it. This
  depends on the open decision about threads and shared memory (`docs/DECISIONS.md`
  section 3 and `docs/WORKER-PROCESSES.md`).

**10. rseq as a registration with nothing behind it.**
- Where: `kernel/lnxfd.c:431-456`, `rseqs[NPROC]` at `kernel/lnxfd.c:284-292`.
- What: Linux's registration rules, kept so glibc's start-up succeeds. On Linux, rseq
  exists to make per-CPU data safe when the scheduler preempts or migrates a thread.
- Why it does not fit: here there is one CPU, and no preemption or signal can come between
  two system calls. The mechanism has nothing to do. The kernel writes `cpu_id = 0` once.
- Cost: 12 bytes per process slot (768 bytes in all), and two shim copies at registration.
- What a wasm-first version would look like: either this registration with no effect, or
  `ENOSYS`, which glibc accepts and then carries on without rseq. A real version only makes
  sense if a thread model with parallel execution is chosen.

**11. The readiness change itself (`POLL_WAIT`, `add = 2`).**
- Where: `kernel/kernel.h:59`, nine poll methods (section 3).
- What: a third mode for every poll method, so epoll can learn which queues a file uses.
  It serves item 1.
- Why it does not fit: it adds a Linux idea (subscribing to a file's queues) on top of
  every file kind. A wasm-first design of item 1 would decide whether this is needed at all.
- Cost, measured: no difference in getppid, pipe, ppoll or sysbench rows beyond the noise
  of an A/A control (section 5).
- What a wasm-first version would look like: whatever item 1 becomes. Option A in section 2
  (epoll as a stored ppoll) needs no third mode.

### 12.2 Parts that were adapted to the machine

Listed so the review is complete.
- **Wait queues per pid** for signalfd and pidfd (`kernel/lnxfd.c:214`, `kernel/lnxfd.c:282`):
  chosen after measuring the cost of resumes (section 5).
- **Lazy timerfd counting** (`kernel/lnxfd.c:89-96`): it costs no host callback for each
  interval.
- **Memory bounds** on every object kind (section 4): they exist because the heap never
  shrinks.
- **Batching of `collect`** (`kernel/epoll.c:263-299`): events go to the program 16 at a
  time, one shim copy per batch.
- **`MFD_HUGETLB` is `EINVAL`**: a wasm memory has no huge pages.
- **pidfd generations** (`kernel/lnxfd.c:283`): pids are reused at once here, so a counter
  per slot tells an old process from a new one.
- **The io_uring and AIO paper** (section 10) starts from the copy shim and the absence of
  shared pages.

### 12.3 Parts with nothing specific to wasm

- **eventfd** (`kernel/lnxfd.c:30-80`): a counter and two queues.
- **signalfd** (`kernel/lnxfd.c:213-279`): it reads the pending set that the signal code
  keeps. Its 128-byte record is Linux's ABI, and `lx` needs it as it is. Its wake-ups cost
  what item 1 describes.
- **File handles** (`kernel/xattr.c:217-265`): `open_by_handle_at` walks the whole tree to
  find an inode number (`by_ino`, line 241). That is slow because there is no inode index,
  not because of wasm.
