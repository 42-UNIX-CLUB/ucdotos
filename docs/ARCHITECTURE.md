# UC.OS architecture

How the system works, layer by layer. Everything here describes the code as it is on
2026-11-26. If you change behaviour, change this file in the same piece of work.

Contents: 1 the big picture, 2 the host, 3 the system call path, 4 blocking and
scheduling, 5 processes, 6 memory, 7 files and devices, 8 terminals, 9 sockets,
10 screen and input, 11 the desktop stack, 12 the C library, 13 the toolchain,
14 limits and what does not exist, 15 sound, 16 networking, 17 the package manager.

## 1. The big picture

A browser executes only JavaScript and WebAssembly. Nothing can run "below" WebAssembly
in a page. UC.OS therefore compiles the kernel itself to WebAssembly and makes every
program a separate WebAssembly module.

```
+--------------------------------------------------------------------------------+
| page: boot/index.html + boot/page.mjs                                          |
|   a <canvas>, key/mouse listeners, a boot log; fetches kernel.wasm and the     |
|   image (initrd.tar.gz, unpacked with DecompressionStream, else initrd.tar)    |
+--------------------------------------------------------------------------------+
| host: boot/host.mjs  ("firmware")                                              |
|   instantiates the kernel; instantiates programs when the kernel asks;         |
|   parks and resumes program stacks (JSPI); clock, random, console log          |
+--------------------------------------------------------------------------------+
| kernel.wasm (kernel/*.c, about 42 KB)            one instance, its own memory   |
|   processes, fds, ramfs, pipes, ptys, unix sockets, /dev/fb0, /dev/input/event0 |
+----------------+----------------+----------------+----------------+------------+
| init (pid 1)   | wm             | bar, launcher  | term           | sh, tools  |
| one wasm instance and one linear memory per process; libc is linked statically |
+--------------------------------------------------------------------------------+
```

Design choices behind this (all made by the owners, see DECISIONS.md):
- kernel compiled straight to wasm, not a kernel for a real CPU inside an emulator;
- one thread, direct wasm-to-wasm system calls, JSPI for blocking ("hybrid": a Worker
  path for CPU-heavy programs is planned and not built);
- a separate memory per process, bridged by a wasm copy shim;
- `spawn` as the way to start programs; `fork` through a build-time stack transform, for
  the programs that are built with it (section 5);
- Linux-shaped system calls;
- the window manager is an ordinary program, the kernel only exposes devices.

## 2. The host (`boot/host.mjs`)

`boot({ kernel, initrd, cmdline, screen, log, onIdle, onFrame, debug, extend, net })` does this
(`extend` is a research hook, off by default, used only by the Worker prototype in
`boot/worker-proto/`; see WORKER-PROCESSES.md; `net` is passed to `boot/hostnet.mjs`, and
`{ test: url }` puts it in the test mode described in NETWORKING.md):

1. Compiles two hand-assembled modules that are byte arrays in the source: `SHIM` and
   `TRAMPOLINE` (see sections 3 and 6).
2. Instantiates the kernel with the import module `host`:

   | Import | Meaning |
   |---|---|
   | `log(ptr, len)` | console output (kprintf, and writes to /dev/console) |
   | `spawn(pid, ptr, len, cacheable)` | instantiate the wasm program stored at ptr..ptr+len in kernel memory as process pid |
   | `exec(pid, ptr, len, cacheable)` | `execve`: replace the instance of process pid with the program at ptr..ptr+len; the old stack is dropped when it next waits (section 5) |
   | `clone(ppid, cpid)` | `pclone`: make process cpid as a copy of ppid's instance (memory and exported mutable globals), inside the parent's system call; it later starts at `__fork_child` |
   | `migrate(pid, ptr, n)` | `pmigrate`: the same pid goes on in a new instance holding only the n (start, length) ranges listed at ptr; it starts at `__migrate_resume` |
   | `wake(pid)` | resume a process parked in `block()` |
   | `reap(pid)` | the process slot was freed; drop its instance |
   | `now()` | monotonic milliseconds (`performance.now()`) |
   | `epoch()` | milliseconds since 1970 |
   | `random()` | 32 random bits |
   | `memory()` | bytes of memory the device reports (default 4 GiB) |
   | `fb_dirty()` | the framebuffer was written since the host last took the damage box (`fb_damage`); show it on the next animation frame. Called once per frame, not per write |
   | `fetch(id, url, url_len, dst, size, gz)` | fetch a remote file (section 7) straight into the kernel buffer at `dst`, chunk by chunk through the kernel exports `remote_data(id, len)` and `remote_end(id, ok)`; never called back from inside the import (`queueMicrotask`). It uses the `remote(url)` option of `boot()` |
   | `audio_rate audio_open audio_write audio_close audio_volume audio_reset` | the host half of `/dev/dsp` (`boot/audio.mjs`): samples go to the mixer on the browser's audio thread, or to a real-time stand-in under Node. See section 15 |
   | `pointer_lock(on)` | the window manager captured (1) or released (0) the mouse (`EVIOCGRAB`); the page locks or unlocks the browser's pointer (section 10) |
   | `timer(ms)` | call the kernel export `timer_fire` in ms milliseconds (0: on the next turn of the event loop; below 0: cancel). One timeout at a time; each call replaces the last |
   | `hn_caps hn_open hn_send hn_done hn_more hn_close` | the host half of `/dev/hostnet` (`boot/hostnet.mjs`): DNS, HTTP through `fetch()`, and under Node real TCP; on the web platform's origin also its proxy (signed in) and its Wisp relay (members: TCP to ports 80 and 443). `hn_caps` sets bit 3 (TCP) for Node sockets or the relay, bit 5 `HNCAP_RELAY`, bit 6 `HNCAP_PROXY`. See NETWORKING.md section 2 |
   | `store_kick store_fetch store_wipe` | the host half of persistence (`boot/store.mjs`): the kernel has changes to drain, needs the contents of a stored file, or was told to wipe the store. Without a store they do nothing (section 7) |
   | `clip_out(p, n, flags)` | a piece of text from `/dev/hostclip` for the computer's clipboard (flags: 1 first piece, 2 last, 4 cancel); the host joins the pieces and calls the `onClipboard(text)` option of `boot()` (section 11) |

3. Copies the initrd (a ustar archive) and the command line into kernel memory with the
   kernel export `boot_alloc`, calls `fb_resize(w, h)` if there is a screen, then
   `kmain(initrd, len, cmdline)`.

Kernel command line: `init=/path/to/program -- arg1 arg2`. Default init is `/bin/init`.

Kernel exports the host uses: `kmain boot_alloc syscall_pid proc_attach proc_state
proc_crashed proc_account proc_resumed block_timeout console_input input_event fb_resize
fb_addr fb_damage fb_width fb_height audio_played audio_underrun remote_data remote_end
remote_buf remote_scratch import_begin timer_fire hn_alloc hn_push hn_end hostclip_buf
hostclip_ready memory
__indirect_function_table`. (`set_current` still exists and is
harmless; the kernel no longer depends on it.)

The object `boot()` returns: `k` (kernel exports), `memory`, `procs`, `frame()`,
`damage()` (the rectangle written since the last call), `resize(w, h)`,
`input(type, code, value)`, `consoleInput(str)`, `consoleEOF()`, `importFile(path, blob)`
(puts a file from the user's computer into the file system), `hostPaste(str)` (text pasted
into the page becomes the next record of `/dev/hostclip`, at most 1 MiB) and
`clipboardOut` (the last text sent out, for tests). `boot()` takes a `remote(url)`
option, a function returning a Promise of a fetch Response: the page passes `fetch` relative
to its own folder, the Node tools pass `tools/remote-node.mjs`, which reads the build
directory.

The host import `now` is `performance.now.bind(performance)`, not an arrow function:
Chromium calls a bound function from wasm about 2.5 times faster (PERFORMANCE.md).

`checkSupport()` reports what the browser lacks: JSPI (`WebAssembly.Suspending`) and
multi-memory. Browser floor: Chrome/Edge 137+, Firefox 153+, Safari 27+ (Safari is
unverified by us).

### Starting a process

When the kernel calls `host.spawn(pid, ptr, len, cacheable)`:

1. Compile the module (cached by address and length when the file is an unmodified
   initrd file, which is what `cacheable` means).
2. Instantiate a `TRAMPOLINE` with `{ k: { sys: kernel.syscall_pid }, p: { pid } }`.
3. Instantiate the program with `{ host: { syscall: trampoline.c, block } }`.
   `block` is a `WebAssembly.Suspending` function created for this process.
4. Instantiate a `SHIM` with the kernel's memory and the program's exported memory, put
   its three functions into the kernel's function table (three slots, recycled), and
   tell the kernel with `proc_attach(pid, slot, slot+1, slot+2)`. When the process exits
   (or a clone fails), `freeSlot()` empties the three entries before the slot goes back on
   the free list, so the dead process's memory is no longer reachable and can be collected.
   An exec or a migrate hands the slot straight to the new instance.
5. Call `WebAssembly.promising(program._start)()`.

When that promise ends: a thrown `EXIT` symbol is the normal way out (see section 4).
Anything else is a wasm trap (out-of-bounds access, `unreachable`, stack overflow, bad
indirect call): the host calls `proc_crashed(pid, 11)` and the kernel records death by
signal 11. A module that fails to compile or instantiate is `proc_crashed(pid, 4)`.

## 3. The system call path

```
program:    __syscall6(nr, a, b, c, d, e, f)          libc/include/sys/syscall.h (inline)
              -> import host.syscall                   = trampoline export "c" (wasm)
trampoline:   k.sys(pid, nr, a, b, c, d, e, f)        pid is an immutable global set by the host
kernel:       syscall_pid(pid, nr, ...)               kernel/syscall.c: sets `cur`, dispatches
```

- No JavaScript runs on this path. Measured cost of the cheapest call (`getppid`): see
  PERFORMANCE.md section 1 (about 11 to 12 ns warm under Node, 14 to 16 ns in Chromium at
  moderate machine load, 100 to 400 ns for the first cold calls). About a third is the call,
  a third the trampoline hop, a third kernel work.
- `syscall_pid` dispatches the four hottest calls (`getppid`, `getpid`, `read`, `write`)
  itself and has no stack frame; every other call goes to `syscall_slow`. Keep large
  locals out of `syscall_pid`: one big buffer in any inlined case gives every call a frame.
- The pid comes from the trampoline, not from the program, so a program cannot
  impersonate another process, and the kernel never depends on the order in which the
  host resumes stacks. (An earlier design set `cur` from JavaScript on resume; two
  processes woken in the same instant then got each other's identity. `bin/ktest.c` has
  regression tests for this.)
- All arguments and the result are 32-bit (`long` is 32 bits on wasm32). Negative
  results in the range -1..-4095 are `-errno`, as on Linux. `__sysret()` in the libc turns
  them into `-1` plus `errno`.
- The result `-ERESTARTSYS` (512) means "park me, then call again". The inline wrapper
  loops: `while ((r = host.syscall(...)) == -512) host.block();`.

Call numbers follow Linux's generic table (`include/uapi/asm-generic/unistd.h`), the
one every new Linux architecture uses. Implemented today (54 cases):

`getcwd dup dup3 fcntl ioctl mkdirat unlinkat renameat utimensat ftruncate chdir openat
close pipe2 getdents64 lseek read write pread64 pwrite64 ppoll newfstatat fstat exit
exit_group nanosleep clock_gettime sched_yield kill uname getpid getppid getuid sysinfo
setpgid getpgid setsid socket bind listen accept connect getsockname getpeername sendto
recvfrom setsockopt getsockopt shutdown wait4 getrandom`

Private calls (Linux has no equivalent):

| Number | Name | Meaning |
|---|---|---|
| 500 | `spawn(path, argv, envp, fdmap)` | start a program; returns the pid |
| 501 | `getargs(buf, cap)` | the argument and environment blob for `_start` |
| 502 | `procinfo(index, struct procinfo *)` | one row of the process table; `-ESRCH` past the end |
| 503 | `intr()` | 1 if Ctrl-C was pressed for this process since the last call, then clears it |
| 504 | `netstat(index, struct sockinfo *)` | one TCP connection or other socket, with TCP internals (cwnd, RTT, retransmits); `-ESRCH` past the end |
| 505 | `ifinfo(index, struct ifinfo *)` | one network interface with its counters; `-ESRCH` past the end |
| 506 | `ifctl(index, op, value)` | change an interface: up/down, MTU, simulated loss and delay, address, netmask, default route (`IFCTL_*`) |

Anything else returns `-ENOSYS`.

### Adding a system call

1. Add the number (Linux's, if Linux has the call) and any struct to `abi/abi.h`.
2. Add a `case` in `syscall_pid` and a `static long sys_xxx(...)` in `kernel/syscall.c`.
   Take user pointers as `u32` and use `copy_from_user`, `copy_to_user`, `str_from_user`.
3. If it can wait: register on a wait queue and `return block(timeout_ms)`. Remember the
   whole call runs again on wake-up (section 4).
4. Add the wrapper in `libc/src/` and its declaration in `libc/include/`.
5. Add checks to `bin/ktest.c`.

## 4. Blocking, waking and time slicing

The kernel never suspends. Every entry (a system call, or a host call such as
`input_event`) runs to completion on the kernel's single stack. Waiting is done by the
caller, outside the kernel:

1. Kernel code that must wait adds the current process to a wait queue (`wq_add(&q)`)
   and returns `block(timeout_ms)`, which is `-ERESTARTSYS`. A wait queue (`waitq`) is a
   64-bit mask of pids, which is why `NPROC` is 64.
2. The libc wrapper calls `host.block()`. The host asks the kernel for the timeout
   (`block_timeout(pid)`: negative = until woken, 0 = just yield, positive = milliseconds)
   and awaits a promise. JSPI suspends that program's whole wasm stack.
3. Something changes: kernel code calls `wq_wake(&q)`, which calls `host.wake(pid)` for
   every pid in the mask. The host resolves the promise; the stack resumes later.
4. The wrapper calls the same system call again, from the start.

Consequences every kernel author must respect:
- **A blocking call is restarted, not continued.** Do nothing irreversible before you
  know you will not block, or make the partial work visible as a short count (pipes,
  sockets and ttys return short writes; the libc's `write()` loops).
- **Timeouts survive the restart in `proc->sleep_until`.** `nanosleep`, `ppoll` and the
  tty's timed read set it on first entry and clear it when they finish.
- **Spurious wake-ups are normal.** The call simply re-checks and blocks again.
- **A wake-up for a process that is not parked is ignored**, which is correct because it
  will re-check on its next call.
- **Wait queues are never cleaned.** A pid stays in a queue until the queue is woken, even
  after that process died and the pid went to a new process. The new process then gets a
  spurious wake-up, which is harmless (see above).
- **Every return that ends a call must also end its timeout**: clear `proc->sleep_until`
  on every path that does not block, not only the normal one, or the next `nanosleep` or
  `ppoll` of that process inherits a stale deadline.
- **A call can kill its own caller** (Ctrl-C typed by a process at its own terminal, or a
  hangup when it closes the last master of a terminal whose foreground group it is in).
  The caller is then a zombie for the rest of that call: its descriptors are already
  closed, `fd_alloc`, `dup3` and `spawn` refuse it, and code that continues after such a
  point must not touch objects the caller's descriptors held (see `ptm_write`).
- Timeouts longer than 2^31 - 1 ms (about 24.8 days) are handed to the host as that
  maximum (`block_timeout`), because browser and Node timers fire at once beyond it.

Ending a process: `exit` marks the process a zombie and returns `-ERESTARTSYS`. The
wrapper calls `host.block()`, the host sees the process is no longer running and throws
`EXIT`, which unwinds the wasm stack. Killing a parked process is the same: the kernel
marks it and calls `host.wake`, and the resumed `block()` throws.

### Time slicing

Nothing can interrupt running WebAssembly, so the kernel takes the CPU back at system
call boundaries. Every 256th call (counted by the process's system call counter, `nsys`)
it reads the clock (about 120 ns in Chrome, 60 ns under Node); if the process has run longer than
`SLICE_MS` (8 ms, `kernel/kernel.h`) since it last blocked, the call returns `block(0)`
before doing anything. The host resumes the process after one turn of the event loop,
using a `MessageChannel` task (not `setTimeout(0)`, which browsers clamp to 4 ms). On
every such yield the host first wakes sleeping processes whose deadline has passed,
because some event loops serve a stream of messages ahead of timers.

Verified in Chromium: with `yes > /dev/null` running (about 27 million system calls per
second), new windows open, other shells work and Ctrl-C kills it.

**Programs that keep waking each other.** Two processes can hand work back and forth
without ever reaching the slice check: `yes` in a terminal blocks on a full pty, the
terminal empties it and blocks, and each wakes the other through a resolved promise, so
no run lasts 8 ms and the event loop never gets a turn (no frame, no key, no timer). The
host therefore remembers when the event loop last had a turn it knows of (`turnAt` in
`boot/host.mjs`: a yield task, a timer firing, input arriving). A process that resumes from
`block()` more than `TURN_MS` (8 ms) after that turn first waits for one full turn: the same
`MessageChannel` task in a browser, `setImmediate` under Node (Node serves up to 1,000
queued messages before it looks at its timers again; DEVELOPMENT.md, traps). Checked by
`tools/tests/desktop-flood.mjs` and `browser-flood.mjs`: with the fix the page keeps
drawing during `yes` and `yes | cat` in a terminal; without it the page froze.

**Not covered:** a program that loops without making any system call. The shell is
being changed to call `intr()` in its loops for this reason. A pure CPU loop in a C
program still freezes the tab. The planned fix is the Worker half of the hybrid model.

### CPU accounting

The host tells the kernel how long a process ran each time it parks
(`proc_account(pid, ms)`); `procinfo.cpu_us` reports it. `procinfo.state` is 1 running,
2 zombie, 3 sleeping.

## 5. Processes (`kernel/proc.c`)

- Table of `NPROC` = 64 slots; pid = slot index; pid 1 is init; pids are reused at once,
  except that a number still used as the process group id or session id of a live (or
  zombie) process is skipped, as on Linux, so a new process can never land in a group or
  session it did not join. If every free slot is such a number, the lowest free slot is
  used anyway.
- `struct proc`: state, pid, ppid, pgid, sid, exit code, 64 file descriptors (`NFD`) with
  close-on-exec flags, cwd, the three shim function pointers, the argument blob, wait
  bookkeeping, counters.
- **spawn**: the path must be a regular file starting with the wasm magic (`-ENOEXEC`
  otherwise). The child inherits cwd, pgid, sid and every descriptor not marked
  close-on-exec. `fdmap[3]` names the parent descriptors that become the child's 0, 1, 2
  (-1 = inherit as is). Arguments and environment travel as one blob of at most 64 KiB:
  `u32 argc, u32 envc`, then the strings. `libc/crt/crt0.c` fetches it with `getargs`.
- **exit and wait**: exit marks the process a zombie first (so a chain of hangups started
  by closing its descriptors can never come back to it), hands children to init (or to
  nobody when init itself is gone; such children are freed when they exit), closes the
  descriptors and wakes the parent. If nobody can wait for it, the slot is freed at once.
  `wait4` takes a pid, -1 (any child), 0 (any child in the caller's process group) or
  -pgid, and `WNOHANG`; other option bits are ignored and `rusage` is not filled.
  Status encoding as on Linux: `(code & 0xff) << 8` for an exit, the signal number for a
  kill or crash.
- **Signals** (`kernel/signal.c`, `libc/src/signal.c`). Nothing can interrupt running
  WebAssembly, so a signal reaches a program only when it enters the kernel. Default
  actions (terminate, stop, continue, ignore) happen in the kernel at once, when the
  signal is sent, unless it is blocked. A signal with a handler is made pending and the
  target is "kicked": its system call counter is moved so that its next call takes the
  out-of-line time-slice check, which sees the kick. The hot path of `syscall_pid` is
  unchanged. That call (or a blocking call, from `block()`) returns `-ERESTARTSYS` with
  "do not wait"; the libc's wrapper asks for the signal with the private call `sigtake`
  (521), runs the handler on the program's own stack, restores the mask and makes the call
  again. A call that was blocked when the signal came then fails with `EINTR`, unless every
  handler that ran had `SA_RESTART` (and the call is not a sleep). A loop with no system
  call never sees a signal.
  Calls: `rt_sigaction`, `rt_sigprocmask`, `rt_sigpending`, `rt_sigsuspend`, `kill`
  (pid > 0, 0 for the caller's group, -1 for everyone but init and the caller, < -1 for a
  group), `tgkill`, `setitimer`/`getitimer` (`ITIMER_REAL` only, checked when the process
  blocks and at the time-slice check, so a pure compute loop never sees it). A child's exit
  sends `SIGCHLD` to its parent (with `SA_NOCLDWAIT` or an ignored `SIGCHLD` the child is
  freed at once). Stopped processes (`SIGSTOP`, `SIGTSTP`) are reported by `wait4` with
  `WUNTRACED`, continued ones with `WCONTINUED`. execve resets handlers to the default and
  keeps ignored signals, the mask and pending signals.
- **Job control**: `setpgid`, `getpgid`, `setsid`, the tty's foreground group (section 8),
  stop and continue. When the last process of a group is freed, any terminal whose
  foreground group it was forgets it (foreground group 0). The kernel does not generate
  `SIGTTIN` and `SIGTTOU`.
- Credentials: real, effective, saved and file-system uid and gid, supplementary groups,
  umask and the chroot directory, inherited by `spawn` and by a clone. The first process
  starts as root (uid 0); the set*id calls follow Linux's rules. See "Users" below.

### Users, groups and the session (`bin/init.c`, `libc/src/pwd.c`, `bin/su.c`, `bin/sudo.c`)

- `/etc/passwd` has `root` (0), `user` (1000) and `nobody`; `/etc/group` has `root`, `tty`
  (5), `audio` (29), `video` (44), `users` (100), `input` (101), `user` and `nogroup`. The
  desktop user is in audio, video, users and input. The libc reads them (`getpwnam`,
  `getpwuid`, `getgrnam`, `getgrouplist`, `initgroups`, ...).
- `init` runs as root. It starts `routerd` as root (a system service), then makes
  `/run/user/UID` for the desktop user and starts the sound server and every stage of the
  desktop as that user (groups, group, then user, through `fork_call`), with
  `XDG_RUNTIME_DIR` set, the way a display manager does on Linux. `init PROGRAM ARGS` runs
  one program as the desktop user (for tests), `init --root PROGRAM ARGS` as root.
- Per-user services put their sockets in `$XDG_RUNTIME_DIR` (`/run` when the variable is
  not set, as for a test run as pid 1): `audiod.sock`, `clip.sock`, `wm.sock`.
- **Entitled sessions.** UC.OS has no passwords. Whether this session may become root is
  decided at boot: the boot parameter `ucos.admin=1` (the page passes it only when the
  server that serves the page says so, with `<meta name="ucos-admin" content="1">`, or
  when the web platform's `/api/me`, asked at boot, says someone signed in who is an
  administrator; the address bar cannot set it). The page shows the platform state in the
  boot text ("platform: not signed in" or "platform: signed in as LOGIN, member,
  administrator") and keeps the answer in `window.ucosPlatform`. When the platform answers
  and nobody is signed in, the page stops before boot (`signInStop()` in `boot/page.mjs`): a
  box says "You are not signed in. Signed in, the system can reach the internet." with two
  buttons, "Sign in" (to `/auth/login`, outside UC.OS) and "Continue without". The kernel
  and the image go on loading behind it; the machine starts only after the choice, which is
  not kept: every signed-out visit asks again. Without a platform there is no question.
  `window.ucosSignIn` is true while it asks. There is no sign-in inside UC.OS. The kernel honours the set-user-ID and set-group-ID bits of
  a program only in an entitled session. `su` and `sudo` are installed set-user-ID root:
  entitled, they switch without asking; not entitled, they run as the caller and refuse.
  Root may always switch to anyone.

### Fork, exec and migration (`kernel/fork.c`, `libc/src/fork.c`, `tools/wasmfork.c`)

A WebAssembly call stack lives inside the engine and cannot be read or copied. Fork is
built from three pieces:

- **The clone primitive**, the private call `pclone` (520, flags 0). The kernel copies the
  process entry: the same open file descriptions with their close-on-exec flags, cwd,
  process group, session, name, argument blob, signal dispositions and mask; no pending
  signals and no timer. Inside the same call the host (`boot/host.mjs`) makes a new
  instance of the caller's module with a copy of the caller's memory (same size) and the
  caller's values in every exported mutable global (the build exports `__stack_pointer`
  for this), then later calls the child's export `__fork_child`. Nothing else runs in
  between, so a parent cannot die halfway. The parent gets the child's pid.
- **The stack transform**, `tools/wasmfork.c`, run by the build after linking on every
  program whose directory holds a file named `USE_FORK` (today only `bin/forktest/`).
  It finds the functions that can be on the stack when fork happens, wraps each body in a
  `try_table` that saves its locals and the call site into a frame in linear memory when
  the "fork" exception passes, and adds a second copy of each that rewinds: it reloads its
  locals and jumps back to the saved call site. When fork is not called, only a store of
  the call site number per call runs. It stops with a message on SIMD, atomics, tail
  calls and a few other features that clang -O2 does not produce for this tree.
- **The libc** (`libc/src/fork.c`): `fork()` throws, which unwinds the stack to
  `__fork_catch` (where `crt0` runs `main` when fork is linked) while every frame is
  saved, calls `pclone`, and both processes rewind from the saved frames: the parent with
  the child's pid, the child with 0. `vfork()` is `fork()` (a copy, not shared memory).
  In a program built without the transform both fail with `ENOSYS`. `fork_call(fn, arg)`
  works in every program: the child starts fresh and runs `fn(arg)`, then exits.

**execve** (221): same pid, a new program. Descriptors without close-on-exec stay; the
host drops the old instance, so the call never returns to it (it returns `-ERESTARTSYS`
and the old stack is thrown away when it asks to wait). The path must be a regular file
starting with the wasm magic (`ENOEXEC`). The libc has the `exec*` family and
`posix_spawn` (built on `spawn`; file actions open, close and dup2; attributes
SETPGROUP, SETSIGMASK, SETSIGDEF).

**Migration**, the private call `pmigrate` (522, ranges, n, flags 0): the process goes on in
a new instance of its module whose memory has the same size but holds only the listed
ranges of the old one, at the same addresses, so every pointer stays valid; the rest is
zero and costs the browser nothing until written. Same pid and kernel state, no
`SIGCHLD`. All or nothing: on failure the old instance goes on. On success the new instance
starts at the export `__migrate_resume`. It exists to give back memory that wasm cannot
shrink (`__migrate_ranges` and `__malloc_holes` in the libc list the live ranges).

Measured under Node on 2026-11-26 (this machine, quiet): `clonetest bench` with a
1.1 MiB memory, clone 120 us best and 192 us median, clone plus wait 139 / 240 us; a
migration keeping 2 MiB of an 11 MiB memory paused the program for about 2 ms.

## 6. Memory

- The kernel has one linear memory. Its heap (`kernel/klib.c`) is a first-fit free list
  with coalescing, grown 1 MiB at a time with `memory.grow`. `kmalloc kzalloc krealloc
  kfree`. wasm memory never shrinks. A regular file that needs more room is first grown
  where its block is (`kextend`: it takes the free block right after it, and grows the heap
  when that block ends the heap), keeping room ahead of a quarter of the size, at most
  64 KiB. Only when that is not possible does it move to a block twice as large and copy.
- Each process has its own linear memory, exported as `memory`. Its `malloc`
  (`libc/src/malloc.c`) is the same allocator and grows its own memory with no system
  call, at least one 64 KiB page at a time. A request above 0x7fffffff bytes (PTRDIFF_MAX,
  glibc's limit too), a `calloc` whose product does not fit, or memory that cannot grow,
  returns NULL with `errno` ENOMEM. The program stack is 1 MiB, placed first in memory
  (`--stack-first`), so a stack overflow traps instead of corrupting data.
- Because memory never shrinks, code that replaces a big buffer frees the old one before
  allocating the new one (window pixels in libui and the wm, the kernel framebuffer, the
  wallpaper). Allocating first would leave both sizes claimed for good.
- **User memory access.** The kernel cannot address another instance's memory directly.
  Per process, the host instantiates `SHIM`, a module that imports two memories (kernel
  `k`, process `p`) and exports `i(kdst, usrc, len)`, `o(udst, ksrc, len)` and `s()`
  (process size in pages). The kernel calls them through function pointers. `i` and `o`
  check the process-side range themselves (address not 0, address plus length within the
  process memory, computed in 64 bits) and return 0, or `-EFAULT` (-14) without copying.
  `copy_from_user` and `copy_to_user` in `kernel/proc.c` return the shim's result, so a
  copy is one call into the shim. A bad range must never trap inside the kernel, which
  would leave its stack pointer wrong. `user_ok()` (a check against `s()`) remains for the
  other callers: `str_from_user` and the string copies, `pmigrate`, `getrandom`,
  `reg_write`.
- A buggy program cannot corrupt the kernel or another program. Hostile code is not a
  design goal; nobody has audited it for that.
- There is no shared memory between processes. Pixels and data move by copying through
  sockets and pipes.

## 7. Files and devices (`kernel/vfs.c`, `kernel/fs_sys.c`, `kernel/procfs.c`, `kernel/store.c`, `kernel/dev.c`)

The full reference for the file system is `docs/VFS-NOTES.md`; persistence is
`docs/PERSISTENCE.md`. In short:

- One in-memory tree of `struct inode`. Names up to 255 bytes, paths up to 4096 bytes
  for file system calls (255 for the program path of `spawn` and `execve`). Symbolic
  links (at most 40 per walk, then `ELOOP`), hard links (not for directories), FIFO and
  socket nodes (a FIFO cannot be opened yet: `ENXIO`), `chroot`, no mount points. An empty
  path names nothing (`ENOENT`), as on Linux; a relative path with a directory descriptor
  that is not a directory is `ENOTDIR`.
- **Modes, owners, times.** All 12 mode bits, uid and gid are stored and reported. New
  files get the caller's fsuid and fsgid, the mode minus the umask (022 by default,
  inherited), and the directory's group under set-group-ID. Times have nanoseconds (packed
  into 8 bytes inside the kernel), from the host clock, strictly increasing; atime follows
  "relatime" without the 24-hour rule. Files from the image keep the tar's mode, owner and
  mtime. `utimensat` sets the times it is given.
- **Permissions are enforced.** One switch, `VFS_ENFORCE_DEFAULT` in `kernel/kernel.h`,
  is 2: full owner, group and other checks on open, create, unlink, search, exec,
  utimensat, chmod and chown, with the sticky bit; root (uid 0) passes, as on Linux.
  Level 1 only refuses to run a file with no execute bit; level 0 refuses nothing. The
  image belongs to root and only root may write to it, except `/home/user` (uid and gid
  1000); `/root` is 0700, `/var/tmp` 1777; `/tmp` is 1777. Devices: `/dev/fb0` root:video
  0660, `/dev/input/event0` root:input 0660, `/dev/dsp` root:audio 0660, `/dev/console`
  root:tty 0622, `/dev/hostnet` root 0600 (only the router uses it), `/dev/hostclip`
  user:user 0600 (the desktop user's alone; root passes).
- **Locks**, advisory: `flock` (owned by the open file), POSIX record locks with byte ranges
  (owned by the process; a wait that would close a circle of waiting processes is
  `EDEADLK`), OFD locks.
- **`/proc`** (`kernel/procfs.c`): `/proc/self`, `/proc/PID/` (`fd/N` magic links, `exe`,
  `cwd`, `cmdline`, `comm`, `status`, `mounts`), `cpuinfo`, `meminfo`, `mounts`, `uptime`,
  `version`, `filesystems`, and `/proc/ucos-store` (the store's state; PERSISTENCE.md).
  `/dev/fd`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, `/dev/tty`, `/dev/random`,
  `/dev/shm` exist.
- **Inode lifetime.** An inode has a name (`nlink`) and references (`refs`: open files,
  working directories, a bound socket). Unlinking takes the name away; the inode and its
  data are freed when both are gone. An unlinked file stays readable through open
  descriptors. An unlinked directory becomes its own parent: `..` inside it stays put,
  nothing can be created in it (`ENOENT`), `getcwd` there is `ENOENT`, and removing or
  renaming it again is `ENOENT`.
- Each directory has a hash table; directories of up to 16 entries are searched by length
  and bytes without hashing. Lookups and creates stay flat: about 1.3 us per create at
  50,000 entries (VFS-NOTES.md). The path walk has a fast loop for plain components and
  hands anything else (".", "..", a link, `/proc`, a trailing slash) to the full walk.
- At boot the kernel walks the initrd (ustar) and creates inodes whose data pointers
  point into the archive. A file is copied to the heap the first time it is written.
  The loader stops at the first entry whose size runs past the end of the archive, and
  ignores `.` and `..` path components. Symbolic links, hard links, modes, owners and
  times in the tar arrive as such (the build makes every file uid 0, gid 0).
- File sizes and offsets are 32-bit. `lseek` refuses results above 2^31 - 1 (`EINVAL`),
  and the heap refuses any single block above 2 GiB, so a write or `ftruncate` that
  would need more fails with `ENOSPC`. Up to that, a file takes as much kernel memory as
  its size (sparse regions are real zeros), and kernel memory never shrinks.
- **Persistence** (`kernel/store.c`, `boot/store.mjs`, design (a) of PERSISTENCE.md).
  The kernel keeps the truth in memory and notes what changed; the host drains the
  changes in batches into the browser's IndexedDB (under Node, one append-only log file:
  `tools/run.mjs --store=FILE`). The stored layer lies over the image: at boot only the
  metadata is read, contents arrive on first open, and a newer image updates every file
  the user has not changed. Write-behind delay 0.5 s; `fsync`, `fdatasync`, `syncfs` and
  `sync` wait until the data is stored (park-and-retry). When the browser refuses a batch
  for lack of room, nothing is lost (the changes are queued again), writes to stored files
  fail with `ENOSPC`, and deleting files frees room; the bar shows "disk N%" from
  `/proc/ucos-store`. One tab at a time: a tab boots only while it holds the Web Lock
  `ucos-store`; a second tab waits and says why, and boots when the first one closes
  (`?nostore` boots at once, without storage). A store written before users existed gets
  the image's owners for image files once (record `O` marks a store written with users). `?reset` on the page wipes the store, `?nostore` boots without it.
  Remote files are never stored (they come back from the server); files dropped on the
  page are stored like any other user file.
- `struct file` has reference counts, flags, an offset and a `struct fops`
  (`read write poll close ioctl`). Regular files, directories (`getdents64`), devices,
  pipes, sockets and ptys all go through it. `poll(file, add_waiter)` returns the ready
  mask and optionally registers the caller on the right wait queue.
- `getdents64` with a buffer too small for the next entry is `EINVAL`, as on Linux.
  `renameat` honours both directory descriptors; renaming onto a name `.` or `..` is
  `EINVAL`. `pread64`/`pwrite64` check the access mode like `read`/`write`.
  `ftruncate` needs a descriptor open for writing and a non-negative size (`EINVAL`).
  A write of 0 bytes never extends a file.
- Pipes: 64 KiB ring buffer, blocking both ways, short writes, `-EPIPE` with no reader.
  A read of 0 bytes (on a pipe, socket, pty or the console) returns 0 at once.

| Path | What |
|---|---|
| `/dev/null`, `/dev/zero`, `/dev/urandom` | the usual |
| `/dev/console` | writes go to the host log; reads come from `console_input` (tests) |
| `/dev/ptmx`, `/dev/pts/N` | pseudo-terminals (section 8) |
| `/dev/fb0` | the screen (section 10) |
| `/dev/input/event0` | keyboard and pointer (section 10) |
| `/dev/dsp` | sound output, in the shape of OSS (section 15) |
| `/dev/hostnet` | the router's way out of the machine, through the host (section 16) |
| `/dev/hostclip` | the clipboard's link to the computer's clipboard (section 11), at most 1 MiB each way. In: text pasted into the page with Ctrl+V; `ioctl(FIONREAD)` gives the waiting paste's size, one read takes it whole (`EINVAL` with less room), then it is gone; a newer paste replaces an unread one; the host fills it with `hostclip_buf` and `hostclip_ready`. Out: one write is one item, handed to the host 1 KiB at a time through the import `host_clip_out`; the page puts it on the computer's clipboard. |
| `/tmp`, `/run` | empty directories created at boot |
| `/proc` | process and system information (above) |

**Remote files** (`kernel/remote.c`). Large files the image does not carry (Doom's game
data) are listed in `/etc/remote-files`, one per line: `PATH SIZE SHA256 URL [gz]`, read
at boot after the initrd. Such a file shows in `ls` and `stat` with its real size and
`st_blocks` 0 until it arrives. The first `open` asks the host to fetch it (once: other
processes opening it wait for the same fetch; with `O_NONBLOCK` the open starts the fetch
and returns `EAGAIN` until it is done, and `st_blocks` shows the bytes received). The
kernel computes the SHA-256 as the bytes arrive, in its own C code, and refuses a wrong
size or hash. A failed fetch (offline, HTTP error, wrong size or hash) gives `EIO` once to
each waiting process; the file stays as it was and the next open tries again. Opening it
with `O_TRUNC` for writing skips the fetch. Once fetched it is an ordinary file. A file
nobody opens is never fetched. With `gz` in the line the host tries `URL.gz` first and
unpacks it with the browser's `DecompressionStream`. Files from the user's computer arrive
through the same records (`import_begin`, section 10). Up to 32 records at a time.

`sysinfo`: `totalram` = what the device reports, capped at 4 GiB; `freeram` = that minus
everything the kernel and all processes have claimed; `bufferram` = kernel heap in use.

## 8. Terminals (`kernel/tty.c`)

Up to 16 ptys. `open("/dev/ptmx")` gives a master; `ioctl(TIOCGPTN)` gives N; the slave
is `/dev/pts/N`. Layouts and constants are Linux's (`struct termios`, `struct winsize`).

Line discipline: `ICRNL`, `OPOST|ONLCR`, `ICANON` (line editing with UTF-8-aware
erase, `VKILL`, `VEOF`), `ECHO`, `ISIG`, raw mode with `VMIN`/`VTIME` (a timed read
when `VMIN` = 0). Ioctls: `TCGETS TCSETS TCSETSW TCSETSF TIOCGWINSZ TIOCSWINSZ
TIOCGPGRP TIOCSPGRP TIOCGPTN TCFLSH`.

`TIOCSPGRP` needs a positive id of a group that exists (zombies count): `EINVAL` or
`ESRCH` otherwise. It does not check that the group is in the caller's session, as
Linux does.

Ctrl-C (and Ctrl-\\): `SIGINT` (`SIGQUIT`) to every process in the tty's foreground group. A
session leader whose action for it is the default is not killed: it gets a pending flag it
reads with `intr()`. That is how a shell survives Ctrl-C and can stop its own loops. The tty
remembers the session of whoever last set its foreground group (`TIOCSPGRP`): when Ctrl-C
finds nobody running in the foreground group (the job has already ended and the shell has
not taken the terminal back yet, which happens on nearly every key in a loop of programs
that end at once), that session's leader gets the same flag. The tty records the session
only while its leader is alive, and forgets it when that process is freed (`tty_pid_gone`),
so a Ctrl-C on a terminal whose shell is gone never reaches another shell that got the same
number. A leader with its own handler for the signal gets nothing, as before. Ctrl-Z sends
`SIGTSTP` when a program set `VSUSP` (off by default; the shell sets it for the commands it
runs), and never stops a session leader. A pty starts with foreground group 0, so whoever
starts the shell must `setpgid` the child and `TIOCSPGRP` it (`term` does).

Hangup: when the master closes, every process in the foreground job's session gets
`SIGHUP`, the shell included. When the last slave closes, the master reads end-of-file
and polls `POLLHUP`; a terminal emulator closes its window then.

`TIOCSWINSZ` with a new size sends `SIGWINCH` to the foreground group, as on Linux.

## 9. Sockets (`kernel/sock.c`)

`AF_UNIX`, `SOCK_STREAM` only: `socket bind listen accept connect`, then `read`,
`write`, `ppoll`, and `sendto`, `recvfrom`, `sendmsg`, `recvmsg` with flags (`MSG_NOSIGNAL`:
a send to a peer that is gone gives `EPIPE` without `SIGPIPE`; otherwise such a send
raises `SIGPIPE`, as on Linux). `connect` does not check write permission on the
socket file (Linux does). Each direction's receive buffer starts at 4 KiB and doubles as bytes
queue up (the queued bytes move to the front of the larger buffer), up to 512 KiB; it does not
shrink until the connection closes, and if the kernel has no memory for a larger buffer the
write is short (`-ENOMEM` when the buffer is full). Backlog 16, short writes, `-EPIPE` when
the peer is gone, `-ECONNREFUSED` with no listener (and when the backlog is full). A bound
socket keeps its inode alive: unlinking the path while the socket is open is safe. No
datagrams, no `socketpair`, no `accept4` (set close-on-exec with `fcntl` after `accept`).
`accept` reports the peer as an unnamed `AF_UNIX` address.

`AF_INET` and `AF_PACKET` sockets go to `kernel/inet.c`: `sys_socket`, `sys_bind`,
`sys_listen`, `sys_connect` and `sys_accept` hand over any descriptor that is not a unix
socket. See section 16.

## 10. Screen and input (`kernel/fb.c`, `boot/page.mjs`, `boot/keys.mjs`)

**Framebuffer.** `/dev/fb0` is `width * height * 4` bytes in kernel memory, bytes in
order R, G, B, A (what a canvas `ImageData` wants). `ioctl(fd, 0x4600, ...)` is Linux's
`FBIOGET_VSCREENINFO`. Write with `lseek` + `write` or `pwrite64`. The kernel keeps the
bounding box of every write since the last frame (rows from the offset, columns too when a
write stays within one row) and calls `host.fb_dirty()` on the first write after the host
took the box. On the next animation frame the page takes the box with `fb_damage()` and
copies only that rectangle to the canvas; a resize marks the whole new buffer. The page
sizes the framebuffer to the window times the device pixel ratio (capped at 2; `?scale=1`
forces 1). `lseek` works on `/dev/fb0` (`SEEK_END` counts from 0, because the device node
has no size).

**Files from the user's computer.** A file dropped on the page, or picked with the
browser's file picker opened by Ctrl+Alt+O, is copied into `/home/user/Downloads/NAME`
(the directory is made on first use; a second file with the same name replaces the
first). At most 256 MiB. Nothing leaves the browser. A short note at the bottom of the
page says what happened.

**Backup and restore.** Ctrl+Alt+B opens a box on the page (`boot/settings.mjs`, with
`boot/store.mjs`): with a password of at least 12 characters it exports the whole
persisted file system, or only the desktop settings, to an encrypted file (a key derived
with PBKDF2, SHA-256, 600,000 rounds, through the browser's `crypto.subtle`), and restores
one. A system restore needs the same build and replaces the browser's stored layer in one
transaction before UC.OS reloads; a wrong password changes nothing. Details:
PERSISTENCE.md, "Browser backups"; how to use it: README.md.

**Input.** `/dev/input/event0` delivers Linux evdev records
`{ s64 sec; s64 usec; u16 type; u16 code; s32 value; }` (24 bytes):

| Event | Records |
|---|---|
| key press | `(EV_KEY=1, Linux key code, 1)`; auto-repeat has value 2 |
| ...that typed a character | followed by `(EV_MSC=4, 0x10, Unicode code point)`: the browser already applied the keyboard layout |
| key release | `(EV_KEY, code, 0)` |
| pointer | `(EV_ABS=3, 0, x)`, `(EV_ABS, 1, y)` in framebuffer pixels |
| pointer, while captured | `(EV_REL=2, 0, dx)`, `(EV_REL, 1, dy)`: how far it moved, in framebuffer pixels |
| buttons | `EV_KEY` with `0x110` left, `0x111` right, `0x112` middle |
| wheel | `(EV_REL=2, 8, +1 or -1)` |
| screen resized | `(EV_MSC, 0x11, (w << 16) | h)` |
| end of a batch | `(EV_SYN=0, 0, 0)` |

**Mouse capture.** `ioctl(EVIOCGRAB, 1)` on `/dev/input/event0` (Linux's number; here it
means "capture the mouse") calls `host.pointer_lock(1)`: the page locks the browser's
pointer (Pointer Lock), which hides it and keeps it in the page, and sends movement as
`EV_REL` instead of positions. A browser grants the lock only right after a click or key
press; if it refuses, the next click on the page takes it and is not passed on. Esc
always releases it (the browser's rule) and a click takes it again. A browser that
refuses the lock outright (headless Firefox does) gets its clicks passed on as usual, so
buttons keep working without movement. While locked the page never calls
`setPointerCapture`, which browsers refuse with an exception then. `0` releases it.
Only the window manager does this, for a window that asked with `ui_pointer_lock` while
that window is fullscreen, focused and on the current workspace; the window then gets
`UI_EV_MOUSE_REL` events and the cursor is not drawn.

Use the code point for text and the key code for shortcuts. Text from dead keys and
input methods arrives as key 240 with a code point. The page keeps F5, F11, F12 and
Ctrl+Shift+I/J for the browser. Browsers never deliver Ctrl+W, Ctrl+T, Ctrl+N or the
Super key reliably, which is why the window manager's modifier is Alt.

Only one program should read the input device and write the framebuffer: the window
manager, or `term --fb` when there is none.

## 11. The desktop stack

```
init -> wm (owns /dev/fb0 and /dev/input/event0, listens on $XDG_RUNTIME_DIR/wm.sock)
          +- bar        (role UI_BAR)       workspaces, title, clock, mem / procs / syscalls per second
          +- launcher   (role UI_FLOATING)  on Alt+d
          +- term ...   (role UI_NORMAL)    each owns a pty and a shell
          +- doom, uidemo, any libui client
```

**init** (`bin/init.c`) first starts `/bin/routerd` (the router, see NETWORKING.md) and
does not wait for it, then tries `/bin/wm`, then `/bin/term --fb`, then `/bin/sh` on the
console, restarting each up to three times. `init PROGRAM ARGS` runs one program, without
the router (the test suites run that way, or as init themselves).

**libui** (`libui/ui.h`, `ui.c`, `uiproto.h`). The client API: `ui_open(title, app_id,
w, h, role)`, `ui_pixels`, `ui_width`, `ui_height`, `ui_present(x, y, w, h)`, `ui_fd`,
`ui_poll_event`, `ui_wait_event`, `ui_set_title`, `ui_wm_state`, `ui_wm_command`,
`ui_close`. Events: key down/up (Linux key code + modifier bits), text (code point),
mouse move/down/up, wheel, resize, focus, blur, close, wm-state, zoom (the user asked for
bigger, smaller or normal content: `wheel` is +1, -1 or 0; a client with no use for it
ignores it; the terminal changes its font size by 2 px per step, between 8 and 72 px).

Wire format: 8-byte header `u16 type, u16 flags, u32 len`, then the payload. Client to
manager: `HELLO TITLE PRESENT COMMAND GETSTATE`. Manager to client: `CONFIGURE EVENT
STATE REPLY`. `PRESENT` carries the client's buffer size, a rectangle and only that
rectangle's pixels. The manager never blocks on a client, drops clients that send
nonsense, and drops events for a client that stops reading. At most 24 clients.

**A theme change is delivered as a resize event with the unchanged size.** Every client
must call `ui_theme_load()` again on every `UI_EV_RESIZE` and redraw.

**wm** (`bin/wm/`): two tiling layouts per workspace (master and stack, or a split tree),
gaps, rounded anti-aliased borders (2 px accent on the focused window, 1 px grey on the
others), fullscreen, floating windows (`float` toggles, on Mod+y and Mod+Shift+space; Mod +
left-button drag moves a floating window, and that click never reaches the program; a window
that never takes the focus, such as the cheat sheet, is not moved), workspaces, damage-based
compositing at most once per 15 ms, zero work when idle. It keeps no full-screen buffers:
damaged rectangles are painted a band of rows at a time into a static 256 KiB strip and each
band is written to `/dev/fb0`. The wallpaper is made again for each row from two ready-made
rows (plain, and with the dot grid) and a small picture of the logo. Its memory is about 1.2
MiB plus a copy of every window's pixels. Commands (bindable keys and `ui_wm_command`):
`exec CMD`, `workspace N`, `move N`, `focus next|prev`, `swap next|prev|master`, `master
grow|shrink`, `fullscreen`, `float`, `layout master|split|toggle`, `open left|right|up|down
CMD`, `toggle APP` (hide or show every window whose app_id is APP, like i3's scratchpad;
windows that program opens later start the same way, and shown ones get a CONFIGURE so they
redraw and re-read their files), `kill`, `theme next|NAME`, `reload`, `exit`, `stats`,
`bench`, `trace on|off` (print, for each `PRESENT`, the time from its first byte to the
framebuffer write; used by the latency probe), `animation MS`, `zoom in|out|reset` (sends
the zoom event to the focused window; bound by default to Ctrl+= with or without Shift,
Ctrl+- and Ctrl+0, which therefore no longer reach programs. Bindings are by key position,
so on a non-US keyboard these are the keys in the US positions of = and -, and the numeric
keypad cannot be bound).

A workspace switch slides: for `animation` milliseconds (`[general]` in `wm.uconf`; 160 by
default, 0 for none) the old and the new workspace pan across the screen, eased out. The
slide keeps no pictures of either workspace. Every frame, `compose_anim()` in `compose.c`
draws the old workspace's windows shifted one way and the new one's shifted the other,
each clipped to its side of the seam, over the wallpaper panned by the same amount, so it
needs no extra memory at any screen size and windows keep updating while they move. The
wallpaper is not copied where a window is about to cover it. The bar stays in place,
unless one of the two workspaces hides it (a fullscreen window): then it travels with the
workspace that shows it. Sticky windows (the cheat sheet) stay in place, on top. Switching
back to the workspace the slide came from continues from where the picture is. Any other
switch during a slide cuts the first one short (the picture jumps to its end) and starts a
new one. During a slide the whole screen is written to `/dev/fb0` on every frame (15 ms
apart).

Configuration: `~/.config/wm/wm.uconf` (in the image: `rootfs/home/user/.config/wm/wm.uconf`).
`$mod` is the modifier of the built-in bindings (ALT). `[general]`: `gaps`, `workspaces`,
`master_ratio`, `animation`, `border { width thin radius colors { focus normal float } }`
(the colours win over the theme's). `[binds]`: `bind = MODS, key, action, args` (the action is a
command above), `unbind = MODS, key`, `defaults = false` drops the built-in bindings.
`[autostart]`: `exec`, `exec_always`. With no file: the built-in bindings and `exec bar`, `exec
term`. The shipped file autostarts `bar` and `term -e sh /etc/welcome` (`fetch`, then a shell).

**Dotfiles: the .uconf format** (`libuconf/`). Every dotfile in `~/.config` and every theme is
a `.uconf` file: TOML `[section]` headers, `name { ... }` blocks in JSON-style braces that nest
(inside braces `, key =` starts the next setting, so one line can hold several), `key = value`,
hyprlang `$variables` and `bind = MODS, key, action, args` lines; `# ` starts a comment and
`#rrggbb` is a value. A setting's full name joins section, blocks and key with dots
(`general.border.width`). Keys may repeat (`bind`, `exec`). Mistakes are reported as
`file:line: message` on stderr and skipped, and settings nothing read are reported as unknown.
Every program links `libuconf.a`; `bin/uconftest.c` checks the parser (in `make test`).

| File | Program | Read |
|---|---|---|
| `~/.config/wm/wm.uconf` | wm | at start and on `reload` |
| `~/.config/term/term.uconf` | term: `[font]` size regular bold, `[window]` padding, `[scrollback]` lines, `[cursor]` style, `[zoom]` step min max | at start, and on `reload` or a theme change, which resend every window its size (scrollback: start only) |
| `~/.config/fetch/fetch.uconf` (or `$FETCH_CONFIG`) | fetch: `[fetch]` logo font, `[info]` `line = NAME[, LABEL]` (which lines, order, labels), `palette` | every run |
| `~/.config/bar/bar.uconf` | bar: `[bar]` height, `[workspaces]` `[title]` `[clock]` show, `[clock]` format (strftime, UTC), `[stats]` show = mem, procs, sys; with a persistent store, `disk N%` (how full the browser's quota is, from `/proc/ucos-store`) follows the configured stats, yellow from 80%, red from 95%, and a notice takes the title's place for ten seconds when the level rises | at start, and on `reload` or a theme change (height: start only) |
| `~/.config/launcher/launcher.uconf` | launcher: `[launcher]` width rows | every time it opens |
| `~/.config/themes/NAME.uconf`, else `/usr/share/themes/NAME.uconf` | every graphical program, through `ui_theme_load()` | on every theme change |

**sh** (`bin/sh/`, about 4,500 lines) is a POSIX shell for a system without `fork`.
External programs are started with `spawn`. Builtins, functions, compound commands and
subshells (`( list )`, `$(list)`, every stage of a multi-stage pipeline) run in the shell's own
process: what a subshell changes is put back when it ends (variables, functions and
aliases through a journal, positional parameters, options, traps, `$!`, and the umask,
directory and descriptors, saved only when the subshell is about to change them).
`exit`, `break`, `continue` and `return` in a subshell end only the subshell. `umask` is
kept by the shell and passed to the kernel when the kernel has the call. `exec CMD` calls
`execve`; on a kernel without it (`ENOSYS`) and inside a subshell, `CMD`
runs as a child and the shell exits with its status (`exec_cmd()` in `bin/sh/exec.c`).
`trap` installs a handler that only marks the signal; the action runs between commands. Job
control is detected once with `rt_sigprocmask` (`jobs_init()` in `bin/sh/exec.c`): with
kernel support (the kernel has it since fork and signals were added), an interactive shell turns on `set -m`, sets VSUSP to Ctrl-Z for the
commands it runs, gives every pipeline its own process group, hands the terminal to the
foreground group and waits with `WUNTRACED`. Without it (an older kernel), `set -m` is
refused with a message and the rest behaves as before. The shell itself is not built
with the stack transform: it still starts programs with `spawn` and runs subshells in its
own process.

**Themes** (`libui/theme.h`). The active name is the first word of
`~/.config/ucos/theme`, a one-word file the window manager writes when the theme changes
(not a `.uconf` file). A theme NAME is `~/.config/themes/NAME.uconf` when that file can be
read, else `/usr/share/themes/NAME.uconf` (root's): a user's theme with a system theme's
name replaces it for that user, and a name with a slash is refused (`uconf_load_theme` in
`libuconf`). Mod+t and the theme picker list both folders, each name once, sorted
(`ui_theme_names` in `libui`). A theme file has `[colors]` (`bg fg accent dim
desktop panel`, `bar { bg fg }`, `border { focus normal float }`), `[terminal]` (the eight ANSI
names and `bright { ... }`), `[font]` (`regular bold size`), `[geometry]` (`gap border radius`).
Also `[theme] description`, `[colors] surface` and `[font] name` (what fetch shows). Twelve ship:
`deck` (Gruvbox + Fira Code, the default) and `brand` (dark green + JetBrains Mono), see
BRAND.md, and ten example themes from the ricing scene: `catppuccin-mocha`, `catppuccin-latte`
(light), `nord`, `tokyo-night`, `dracula`, `everforest`, `rose-pine`, `kanagawa`, `one-dark`,
`solarized-dark`, each with its scheme's published colours. fetch, vi, htop and sysbench read
the same file (`theme_reload` in their `term.h`; deck and brand stay built in for when no file
can be read), so a theme reaches every program.

**Layouts** (`bin/wm/tree.c`). Each workspace is in `master` (one big window on the left, the
others stacked on the right) or `split`: a binary tree of splits, like i3 or Hyprland's dwindle,
where a new window halves the focused one along its longer side, or on the side `open DIR`
asks for. `layout = master | split` in `wm.uconf` sets the start, `layout toggle` ($mod s)
switches the workspace in view. Every workspace keeps its tree whatever its layout, so
switching back restores the arrangement; a fullscreen window keeps its place. In split,
`master grow|shrink` resizes the focused window in its split and `swap` trades places. The
nodes come from a static pool of `2 * MAX_CLIENTS`, so the layout never allocates, and
`tree_sync()` (first thing in `relayout()`) brings the trees in line with the window list
by comparing pointers, never following one to a window that may have closed.
`open DIR CMD` starts CMD and remembers its pid for 5 s; the window that pid opens goes on
side DIR of the window focused at the time (in master: before it for left and up, after it
for right and down). Defaults: $mod CTRL h j k l or the arrows open a terminal left, below,
above, right.

**Window roles** (`libui/ui.h`): `UI_NORMAL`, `UI_FLOATING`, `UI_BAR`, `UI_FULLSCREEN`,
`UI_FLOATING_BOTTOM` (centred at the bottom), `UI_FLOATING_TOPRIGHT` (top-right corner), plus two
flags: `UI_STICKY` (shown on every workspace, and left in place during the workspace slide) and
`UI_NOFOCUS` (never takes the keyboard focus, not even on a click). Bottom and top-right windows
are placed again on every relayout, so they follow the bar and the screen size.

**keys** (`bin/keys/`, autostarted, $mod /): the keybinding cheat sheet. Two sticky, no-focus
windows with app_id `keys`: the sheet in the top-right corner lists every `bind` line of
`~/.config/wm/wm.uconf` as written there (`$mod SHIFT, q` and `kill`; the parser keeps each
value as written next to the expanded one, `uconf_entry.raw`), with later lines replacing earlier
ones for the same keys and `unbind` removing them, as in the window manager; the hint at the
bottom shows the key bound to `toggle keys`. `toggle keys` hides and shows both. They re-read
the file and the theme whenever the window manager asks them to redraw (a reload, a theme change,
being shown again) and reopen only when what they show needs another size (comparing with the
size they last asked for, since the window manager shrinks a window that does not fit). A click
hides both. Static tables (128 bindings); fonts are read again only when the theme's fonts change.

**themes** (`bin/themes/`, $mod SHIFT t): the theme picker, a strip of cards along the bottom
of the screen (window role `UI_FLOATING_BOTTOM`), each drawn in its theme's colours. Left and
Right preview on the whole desktop once the keys pause for 140 ms, Enter keeps, Escape goes
back. Its tables are static (64 themes) and it keeps its fonts while previewing, so it
allocates nothing as you move.

**bar** (`bin/bar/`), **launcher** (`bin/launcher/`): entries are
`/usr/share/applications/*.app` files (`name=`, `exec=`, `comment=`), then every other
file in `/bin`.

**term** (`bin/term/`): `vt.c` (escape parser and screen model, VT500 state machine,
5000 lines of scrollback), `render.c` (draws changed cells into a surface), `keys.c`
(key presses to xterm sequences), `be_ui.c` (window back end), `be_fb.c` (bare
framebuffer back end, `term --fb`), `main.c`. Options: `--fb`, `--fullscreen` (opens with
the full-screen role; Mod+f toggles it off), `-e cmd args`, `-T title`, `--font-size N`,
`--hold`, `--stats`. It sets `TERM=xterm-256color`, `COLORTERM=truecolor`, `THEME`. Test
hook: Ctrl+Alt+Shift+F12 prints the visible text to the console log, with the grid and cell
size.

Selection and clipboard in **term**: drag with the left button, double click for a word,
triple click for a line (Shift+drag when the program asked for the mouse). The selection is
kept in absolute lines (scrollback plus screen), so scrolling the view does not move it;
output that changes a selected line or scrolls the screen ends it. Ctrl+Shift+C sends it to
`clipd`; Ctrl+Shift+V, or a click with the middle button (Shift+click when the program asked for the mouse), types the newest entry into the pty (line feeds as carriage returns,
inside `ESC [200~ ... ESC [201~` when bracketed paste is on), 1 KiB every 4 ms.

**The clipboard** is its own program, not part of the window manager or the kernel.
`clipd` (`bin/clipd.c`) keeps up to 20 entries (1 MiB each, 4 MiB in all) and answers on
the socket `$XDG_RUNTIME_DIR/clip.sock` (`/run/clip.sock` without the variable), one request per connection (`PUT GET LIST SELECT REMOVE
CLEAR PRIMARY`, format in `libclip/clip.h`). `libclip` is the client; the first call that finds no
`clipd` starts one. `clip` (`bin/clip/`) is the shell side (`ls | clip`, `clip -o`,
`clip -l`, `clip -s N`, `clip -d N`, `clip -c`), and `clipboard` (`bin/clipboard/`) a
launcher-style window over the history (Enter makes an entry the newest, Delete removes
it). The computer's clipboard comes in through the page: Ctrl+V there is the browser's own
paste, `boot/page.mjs` hands the text to `/dev/hostclip`, and `clipd` adds it. The other
way, whatever becomes the newest entry by a copy or a pick, `clipd` writes to
`/dev/hostclip`; the host joins the pieces and calls `onClipboard(text)`, and the page passes
it to `navigator.clipboard.writeText` (secure page with the focus only).
Text selected in the terminal goes out too, for the computer's primary selection (what a
middle click pastes on Linux): when the button is let go, the terminal sends it to `clipd`
(`PRIMARY`, not an entry, not kept), `clipd` passes it to `/dev/hostclip` with
`ioctl(HCIOC_PRIMARY)`, the host calls `onSelection(text)`, and the page keeps it until the
next real input event, then selects it in a hidden element and, in the same step, removes
the selection and empties the element, so the text does not stay readable in the page.
Chromium on Linux copies a page selection made during an input event into the primary
selection, and keeps it after that clear; Firefox does not.

**libgfx** (`libgfx/`): `ttf.c` parses TrueType (`glyf` outlines, cmap formats 4 and 12,
composite glyphs) and rasterizes with exact area coverage; a glyph cache stretches
box-drawing, block and powerline glyphs to fill the cell. `gfx.c`: surfaces with
clipping, fills, anti-aliased rounded rectangles and circles, lines, blits, text.
Pixels are `unsigned int` with bytes R, G, B, A in memory (`GFX_HEX(0xRRGGBB)`).
No hinting, kerning, ligatures, CFF fonts or colour glyphs.

## 12. The C library (`libc/`, `lib/`)

Written for this system. Headers in `libc/include/`: `alloca assert ctype dirent errno
fcntl inttypes libgen limits locale math poll signal stdio stdlib string strings termios
time unistd` and `sys/{ioctl,select,stat,syscall,sysinfo,time,types,utsname,wait}.h`.
`stddef.h`, `stdint.h`, `stdarg.h`, `stdbool.h` come from clang.

- POSIX regular expressions (`libc/src/regex.c`, `regex.h`: `regcomp`, `regexec`,
  `regerror`, `regfree`, basic and extended syntax, leftmost-longest, the GNU escapes
  `\w \s \b \< \>` and `\| \+ \?` in basic syntax, `REG_STARTEND`). A pattern compiles to a
  small program. Without back-references a Pike VM runs it in time proportional to
  program size times text length; with back-references a backtracking search runs with a
  budget of 20 million steps, then returns `REG_ESPACE`. It yields to the kernel every
  262,144 steps. `fnmatch()` is in `libc/src/fnmatch.c`. grep still has its own matcher.
- `lib/` is shared with the kernel: `string.c`, `fmt.c` (`vsnprintf` with exact `%e`/`%g`).
  `memcpy`/`memmove`/`memset`: the kernel uses `mem.s` (single bulk-memory instructions);
  the libc uses `umem.s` (the same above 16 bytes, plain loads and stores up to 16, because
  V8 turns a variable-length `memory.copy` into a call out of the generated code; the
  kernel's copies are larger, and there the bigger functions measured slower).
- stdio with buffering, the `scanf` family, `getline`, `popen`/`system` (they spawn
  `/bin/sh -c`), a full `math.h` written here (within 1 to 3 ulp of glibc), `qsort`,
  `strtod`, `getopt`, termios wrappers, `select` on top of `ppoll`.
- `spawn()` and `spawnp()` in `unistd.h` are the process-creation API.
- `fork()` and `vfork()` work in programs built with the stack transform (section 5) and
  fail with `ENOSYS` elsewhere; `fork_call()`, the `exec*` family, `posix_spawn`,
  `sigaction`, `sigprocmask`, `alarm`, `pause` and `killpg` work everywhere.
- **Missing on purpose:** `setjmp`/`longjmp` (impossible in plain C on wasm), threads. **Missing:** `long double` arithmetic and `%Lf`, `getopt_long`,
  `erf`/`gamma`, wide characters, locales other than "C", time zones (all times are UTC).
- `make` (section 13) uses only what is here; it needed no new libc function.
- `libc/crt/crt0.c` is built twice (`crt0_2.o`, `crt0_3.o`) because `main` may take two
  or three parameters and wasm checks signatures.
- Each program is statically linked. A minimal program is about 1.6 KB; `sh` about 100 KB.

### libarc: compression, archives, checksums (`libarc/`)

A static library like `libgfx` and `libui`; a program opts in with a `USE_ARC` file in
its directory. The interface is `libarc/arc.h`; the package manager is written against
it, so its first block of declarations does not change (only additions below it).

- **Decoders** behind one pull stream (`arc_open`, `arc_read`): gzip (with concatenated
  members), zlib, raw deflate, xz (LZMA2, delta filter, concatenated streams, CRC32,
  CRC64 and SHA-256 checks), Zstandard (skippable frames, XXH64 checksum). `ARC_AUTO`
  recognises gzip, xz, zstd and otherwise passes bytes through. The caller supplies
  compressed bytes through a callback (`arc_src`), so any source works: a file, an `ar`
  member, a socket later.
- **Encoder**: deflate with gzip, zlib or raw framing (`arc_wopen`, `arc_write`), levels
  0 to 9. xz and zstd compression are not written.
- **Containers**: `ar` reading and writing (GNU and BSD long names), `tar` reading
  (ustar, GNU, pax) and writing (the GNU format).
- **Checksums**: CRC32, CRC64, Adler-32, XXH64, MD5, SHA-256, SHA-512.
- **Memory**: input is buffered 64 KiB at a time. Output goes into a window buffer that
  holds the format's history (32 KiB for deflate, the dictionary for xz, the window for
  zstd) plus room for new output; it grows only as data actually arrives, so a short
  stream that declares a large dictionary stays small. Use does not grow with the length
  of the data. A header asking for more than the memory limit (`arc_set_memlimit`,
  128 MiB by default) is refused before anything is allocated.
- **Hostile input**: every length is checked against its buffer; every integrity check
  the format carries is verified (gzip CRC32 and length, xz header, block, index and
  footer checks, zstd checksum and frame size, tar header checksums). The xz index is
  compared with the blocks through running sums and a hash, so its memory does not grow
  with the number of blocks.
- **Not supported**: bzip2, LZMA-alone (`.lzma`), xz BCJ filters, zstd dictionaries,
  sparse tar members, multi-volume tar. Each gives a clear error.

The tools built on it are `gzip` (also `gunzip zcat xz unxz xzcat zstd unzstd zstdcat`
through `bin/gzip/ALIASES`), `tar`, `ar`, `sha256sum` (also `sha512sum md5sum`).
The POSIX calls tar needs to restore files (`symlink`, `link`, `readlink`, `chmod`,
`fchmodat`, `chown`, `fchownat`, `utimensat`, `mknod`, `mkfifo`, ...) are in
`libc/src/fs_posix.c`, and the kernel carries them out (section 7). Device nodes are refused
(`EPERM`): only the kernel makes them. Each alias name in a `bin/NAME/ALIASES` file is a
small starter program (`tools/alias/stub.c`, about 2.8 KB) that starts `NAME` with the same
arguments and name, waits, and passes on its status: one extra process per call. The kernel
now has links, so the names could become links instead; that is not done.

## 13. The toolchain

- `clang --target=wasm32-unknown-unknown -O2 -ffreestanding -nostdlib -fvisibility=hidden`
  and `wasm-ld`. No Emscripten, no wasi-sdk, no sysroot. Inside UC.OS the same job is
  done by our own `cc` and `ld` (13.1).
- Kernel link: `--no-entry --export-table --growable-table -z stack-size=262144
  --stack-first`. Programs: `--entry=_start -z stack-size=1048576 --stack-first
  --fatal-warnings`.
- Exports are marked `__attribute__((export_name("x")))` (`EXPORT(x)` in the kernel);
  imports `__attribute__((import_module("host"), import_name("x")))` (`HOST(x)`).
- Inline assembly exists but it is WebAssembly, not x86. clang accepts wasm instructions
  in `__asm__` and in `.s` files (`lib/mem.s` is one). `__builtin_wasm_memory_grow`,
  `__builtin_wasm_memory_size`, and `<wasm_simd128.h>` work. x86 or ARM assembly cannot
  run in a browser at all.
- The browser's engine compiles wasm to machine code. You do not control registers or
  native instructions. What you control: how often you cross into JavaScript, memory
  layout, bulk-memory and SIMD instructions, and algorithmic cost.

### 13.1 The compiler inside UC.OS: `cc` and `ld` (`bin/cc/`, `bin/ld/`)

A C compiler and a linker written for this project, so that a C program can be written,
compiled and run inside UC.OS with no server. Both are ordinary UC.OS programs (built by
clang like everything else) and also build with the host `cc` for development.

```
cc file.c -o prog
  pp.c      preprocessor (hide-set macro expansion, include guards detected, #pragma once)
  parse.c   C11 front end: typed syntax tree, constant folding, initialisers
  gen.c     tree -> WebAssembly function bodies (each function generated twice: the
            first pass learns the frame size and the state numbers of forward gotos)
  wasm.c    relocatable object in the tool-conventions "linking" format
  main.c    gcc-style driver; one translation unit per process; runs ld to link
ld --crt0=/usr/lib/crt0_2.o,/usr/lib/crt0_3.o objs... -L/usr/lib -lc
  reads objects and ar archives (from cc or clang), resolves symbols, drops unreachable
  functions and data, applies relocations, writes the program host.mjs expects
```

- **Object format.** cc writes the same relocatable WebAssembly objects as clang
  (`linking` and `reloc.*` custom sections, padded LEB fields). wasm-ld links cc's
  objects; our ld links clang's objects and the clang-built `libc.a` unchanged, so code
  built by the two compilers mixes freely (tested: `bin/cc/tests/mix/`).
- **ABI.** The same as clang on wasm32 (tool-conventions BasicCABI): ILP32, 8-byte
  `long long` and `double`, signed `char`, 4-byte `wchar_t`, `size_t` is `unsigned long`.
  A struct holding one scalar is passed and returned as that scalar; other structs and
  unions go by pointer to a copy (caller-made) and come back through a hidden first
  pointer argument; empty structs are dropped. Variadic arguments are stored in an area
  of the caller's frame, each at its natural alignment (aggregates as a pointer to a
  copy), and a pointer to it is the hidden last argument; `va_list` is a `char *`.
  `long double` is binary128 in memory and passed as two `i64`, as with clang.
- **Frames.** Scalars whose address is never taken live in wasm locals. Arrays, structs
  and address-taken locals live in a frame on the linear-memory stack (`__stack_pointer`,
  growing down, 16-byte aligned). Leaf functions do not move the stack pointer.
- **Control flow.** `if`, loops and `switch` map to block/loop/br/br_table (dense switch
  values use br_table, sparse ones a chain of br_if). `goto` has no wasm equivalent: a
  function with goto labels, or with a switch whose case labels sit inside nested
  statements (Duff's device), is flattened. Only the statements that contain a jump
  target are cut into numbered states, dispatched by one loop around a br_table; the rest
  stays structured. A goto costs a local.set, a br and a br_table dispatch.
- **main.** `int main(void)` is emitted as `__original_main` plus a two-argument `main`
  that calls it, as clang does. ld picks `crt0_3.o` when `main` takes three arguments.
- **In the image** (Makefile rule `cc-sysroot.stamp`, only when `cc` is in `PROGS`): libc,
  libui and libgfx headers in `/usr/include` (`sys/syscall.h` is installed with its
  include of `abi.h` rewritten to `<ucos/abi.h>`), cc's freestanding headers (`stddef.h`,
  `stdint.h`, `stdarg.h`, `stdbool.h`, `limits.h`, `float.h`, `stdalign.h`, ...) in
  `/usr/lib/cc/include`, and `libc.a`, `libui.a`, `libgfx.a`, `crt0_2.o`, `crt0_3.o` in
  `/usr/lib`. `--sysroot=DIR` makes cc look under DIR instead of `/`.
- **Not supported:** `_Complex`, `__int128`, `_BitInt`; inline assembly other than an
  empty `asm("")` barrier (and `.s` files: there is no assembler); computed goto and
  `&&label`; nested functions; `__attribute__((constructor, destructor))` (warned and
  ignored) and `alias`; `long double` arithmetic and conversions (they call the
  compiler-rt helpers `__addtf3`, `__extenddftf2` and so on, which our libc does not
  have: the same link error as with clang); multidimensional variable length arrays,
  pointers to VLA types and `sizeof` of a VLA type that is not a variable; VLA and
  `alloca` memory is released when the function returns, not at the end of the block;
  `_Atomic` and `_Thread_local` are accepted and mean nothing (one thread); trigraphs;
  `#line` is accepted and ignored; calls to one unprototyped function with different
  argument types in one file; bit-fields that cross their container in a packed struct.
  Errors stop at the first one in most cases.

### 13.2 make (`bin/make/`)

`/bin/make` is our own make, written to run the makefiles people write for GNU Make 4.4.
It is plain C (`make.h`, `util.c` for strings, hash tables and globbing, and these):

| File | What |
|---|---|
| `read.c` | logical lines, comments, conditionals, `define`, `include`, assignments, rules |
| `var.c` | variables, scopes (global, target, pattern, inherited from the parent target), `$(...)` expansion |
| `func.c` | the built-in functions, `$(shell)` |
| `rule.c` | the file table, time stamps (cached `stat`), `vpath`, pattern and suffix rules, the implicit rule search |
| `run.c` | the update walk, recipes, `-j N`, the child environment |
| `main.c` | options, `MAKEFLAGS`, remaking makefiles, goals, messages |
| `builtin.c` | built-in variables and suffix rules (the C, C++, assembler, lex and yacc ones), `CC = cc` |
| `sys.c` | the only file that talks to the system: one half for UC.OS (`spawn`), one for POSIX (`fork`/`exec`), so the same logic is tested natively |

How it maps onto UC.OS:
- A recipe line with no shell syntax is started directly with `spawn` (as GNU Make does
  with `execvp`); anything else is `$(SHELL) -c line`, `/bin/sh` by default. The child gets
  an environment built from the exported variables, `MAKEFLAGS` and `MAKELEVEL`+1.
- `-C dir` is a `chdir` before reading; children inherit the directory. `$(shell)` uses a
  pipe from `pipe2` as the child's standard output.
- `-j N` keeps up to N children and waits with `wait4(-1)`. There is no jobserver: a
  sub-make given `-jN` runs its own N jobs. With one CPU thread, `-j` gives no speed-up.
- A makefile that was remade is re-read by starting make again with `spawn` and waiting
  for it (there is no `exec`).
- Time stamps: UC.OS keeps whole seconds, so a target written in the same second as its
  prerequisite counts as up to date (GNU Make's rule: rebuild only if strictly newer).
- Ctrl-C: the kernel kills make together with its recipe, so a half-written target is
  not deleted. The native build does delete it, as GNU Make does.

## 14. Limits, and what does not exist

| Limit | Value | Where |
|---|---|---|
| processes | 64 | `NPROC`, tied to the 64-bit wait queue mask |
| descriptors per process | 64 | `NFD` |
| descriptors per `ppoll` | 64 | |
| path / file name | 4096 / 255 bytes (255 for the program path of `spawn` and `execve`) | `VFS_PATH_MAX`, `VFS_NAME_MAX`, `PATH_MAX` |
| symbolic links followed in one walk | 40 | `ELOOP` beyond |
| file size, file offset | just under 2 GiB, 2^31 - 1 | `kmalloc`, `sys_lseek` |
| one `getrandom` call | 33,554,431 bytes (Linux's figure) | `sys_getrandom` |
| argv + environment | 64 KiB | `sys_spawn` |
| one `malloc` in a program | 0x7fffffff bytes | `MALLOC_MAX` in `libc/src/malloc.c` |
| remote files and imports in progress / one imported file | 32 / 256 MiB | `NREMOTE`, `IMPORT_MAX` in `kernel/remote.c` |
| ptys | 16 | `NPTY` |
| pipe buffer / socket buffer | 64 KiB / 512 KiB per direction (a socket's starts at 4 KiB) | `SOCK_BUF`, `SOCK_FIRST` in `kernel/sock.c` |
| sound streams (`/dev/dsp` opens) / buffer per stream | 8 / 512 bytes to 256 KiB (default 16 KiB) | `NSTREAM`, `BUF_MAX` in `audio.c` |
| TCP buffers | 64 KiB send, 65535 bytes receive per connection | `SBUF`, `RBUF` in `tcp.c` |
| UDP, raw, packet receive queue | 256 KiB per socket (`SO_RCVBUF`, up to 1 MiB) | `inet.c` |
| listen backlog | 64 | `tcp_listen` |
| `/dev/hostnet` requests open at once | 32 | `HN_MAX` in `hostnet.c` |
| window manager clients | 24 | |
| time slice | 8 ms | `SLICE_MS` |
| longest stretch without an event loop turn before a resumed process waits for one | 8 ms | `TURN_MS` in `boot/host.mjs` |
| libarc window or dictionary | 128 MiB by default | `ARC_MEMLIMIT_DEFAULT`, `arc_set_memlimit`, `xz -M`, `zstd -M` |
| tar extended header (pax, GNU long name) | 1 MiB; names up to 4095 bytes | `libarc/tar.c` |

Not built: the Worker half of the hybrid process model (true preemption, multi-core),
threads, shared memory, networking beyond the machine
itself (section 16), sound input (recording), passwords and logins, time zones, dynamic linking for UC.OS
programs. Unmodified Linux binaries run through an ordinary program,
`bin/lx/` (a riscv64 user-mode engine: interpreter, ELF loader, Linux system call layer
on top of this kernel); its design is in `docs/LINUX-BINARIES.md`. It needs nothing from
the kernel that other programs do not have, and lists what it would like in section 7.3
of that file.

## 15. Sound (`kernel/audio.c`, `boot/audio.mjs`, `boot/audio-worklet.js`, `bin/audiod.c`)

DECISIONS.md 20; what works and what is missing is SOUND.md.

**`/dev/dsp`**, in the shape of OSS. Each open descriptor is one stream (8 at most). One
format: 16-bit little-endian stereo at the host's rate. Calls: `write` (blocking, or
`EAGAIN` with `O_NONBLOCK`), `poll` (writable when a fragment is free), and the ioctls
`SPEED SETFMT GETFMTS CHANNELS STEREO SETFRAGMENT GETBLKSIZE GETOSPACE GETODELAY
SETPLAYVOL GETERROR RESET SYNC`, with Linux's numbers. `SPEED`, `SETFMT` and `CHANNELS`
answer with what the device does, as OSS drivers may. No reading (recording), no `mmap`.

The kernel does not mix. `write` copies the samples out of the process into a static
16 KiB buffer and calls `host.audio_write` for each piece; the host copies them at once.
Per stream the kernel keeps only `queued`, the bytes written and not yet played; the
stream's buffer size (`SETFRAGMENT`: fragments of 256 B to 64 KiB, 256 KiB in all) caps
it, so it is also the stream's delay. The host calls `audio_played(id, frames)` as sound
plays, which lowers `queued` and wakes writers and `poll`; `audio_underrun(id)` counts a
gap.

**The host.** In a browser, `boot/audio.mjs` posts each write to an AudioWorklet node
(`boot/audio-worklet.js`) with the buffer transferred. The worklet, on the audio thread,
sums every stream with its volume into the output (float), every 4 render quanta
(~11 ms) posts how many frames of each stream played, and reports a stream that ran dry
while it was being fed: more data arriving within 0.5 s of running out. The page creates
the AudioContext at boot and resumes it on the first click or key press (the browser's
rule). Under Node, or without Web Audio, a stand-in consumes each stream in real time on a
10 ms timer, only while something is queued, and can write the integer mix to a file
(`--audio-capture=FILE` in `tools/run.mjs` and `tools/shot.mjs`).

**audiod**, the sound server for everything but games, a user program started by `init`.
It listens on `$XDG_RUNTIME_DIR/audiod.sock` (`/run/audiod.sock` without the variable), as the desktop user. A client sends a 20-byte header (`"UCAU"`, rate, channels,
bits, volume 0 to 100, total bytes or 0) and samples: 8-bit unsigned or 16-bit, mono or
stereo, 4 to 192 kHz. Each client is converted with linear interpolation in integers
(16.16 positions, 15-bit fractions; a client at the device rate skips interpolation),
mixed with a 32-bit sum and clamped, in 20 ms chunks into audiod's own `/dev/dsp` stream
(16 x 4 KiB, ~340 ms). It reads a client only while that client's 64 KiB buffer has room,
so a fast client waits in `write`. When a client's `total` bytes are mixed it gets one
byte back and the connection is closed. With no clients, audiod closes `/dev/dsp`.

**oplplay** (`bin/oplplay/`), Doom's music (DECISIONS.md 21). `opl.c` is our OPL2
synthesizer: 9 two-operator channels, the chip's registers, computed like the chip in the
log domain (a 256-entry log-sine table and a 256-entry exponential table: output =
exp(logsin(phase) + attenuation)), a 9-bit envelope with the chip's rate scheme, four
waveforms, feedback, FM and additive connection, key scaling, tremolo and vibrato.
Rendered at 48 kHz directly (phase and envelope steps scaled from the chip's 49716 Hz);
a channel whose voices have finished is skipped. `main.c` reads the GENMIDI instruments
(a file or straight from a WAD), a MUS or MIDI song (format 0 or 1, tempo map; events
sorted stably), and drives the 9 voices as Doom's music driver did: percussion on MIDI
channel 10 from instruments 128 to 174 at fixed pitches, double-voice instruments with
their fine detune, the oldest voice stolen when all are busy, volume and expression and
pan per channel, pitch bend of 2 semitones. It sends 16-bit stereo to audiod, rendering
at most ~60 ms ahead of real time; with `-c` it takes `pause`, `resume`, `volume N` and
`stop` on stdin. Doom's music module (`bin/doom/i_ucossound.c`) writes the song and
GENMIDI to `/tmp/doom/` and runs it.

## 16. Networking (`kernel/net.h timer.c netif.c ip.c udp.c tcp.c inet.c`)

Our own TCP/IP stack in the kernel (DECISIONS.md 18). Packets go only through the
loopback interface for now (DECISIONS.md 19): every address in 127.0.0.0/8 is this
machine, and anything else is `-ENETUNREACH` unless the router (`bin/routerd.c`) runs.
The Ethernet layer, ARP, the DHCP client and a network card for the host are part of
decision 18 but are not built: with only loopback there is nothing for them to talk to.
They come with the first other transport. What the router reaches today, and what a full
connection still needs, is in NETWORKING.md.

**The router's kernel pieces.** `gw0` is a second looped interface, down and without an
address until `routerd` gives it 10.0.2.15/24 and makes it the default route (`ifctl`
`IFCTL_ADDR`, `IFCTL_MASK`, `IFCTL_DEFAULT`). `ip_input` takes a datagram for an outside
address only if it came back through the default-route interface: TCP goes to a
transparent listener (`IP_TRANSPARENT`; `IP_TRANSPARENT_PORT` limits it to one
destination port), anything else gets ICMP host unreachable. The kernel never forwards.
A normal listener never answers for an outside address. `/dev/hostnet`
(`kernel/hostnet.c`) gives each open descriptor one host request: resolve, HTTP, or TCP
(`HNIOC_OPEN`, `HNIOC_DONE`, `HNIOC_CAPS`); replies queue in the kernel (256 KiB, then
the host is asked to pause).

```
socket calls (inet.c)  ->  tcp.c / udp.c (UDP and raw)  ->  ip.c (IPv4, ICMP)  ->  netif.c (lo)
                                                                                    |
   ip_input  <-----------------------------  lo_deliver, on a later event-loop turn
```

**Timers** (`timer.c`). A sorted list of `struct ktimer`. The kernel asks the host for
one timeout at the earliest deadline (`host.timer`); the host calls `timer_fire()`,
which runs every timer that is due. Timer callbacks run outside any system call, with
no current process, so they may wake anyone. TCP's retransmission, persist, delayed ACK
and TIME_WAIT timers, and loopback delivery, are all timers.

**Loopback** (`netif.c`). Sending queues the datagram; a timer delivers it to
`ip_input` on a later turn of the event loop, never inside the sender's call. This
matters: delivering inline could wake a process that has not parked yet, and the host
would drop that wake-up. One delivery pass takes only what was queued before it, so two
sockets answering each other cannot hold the page. MTU 65535. `ifctl` can add loss (per
thousand packets) and delay (milliseconds), so TCP's recovery can be watched; both are
off by default. Packet sockets (`AF_PACKET`) get a copy of every datagram as it is sent.

**IPv4 and ICMP** (`ip.c`). 20-byte header, no options, "don't fragment" always set,
arriving fragments dropped, header checksum checked. ICMP answers echo requests, sends
port and protocol unreachable (never about another ICMP error), and passes port
unreachable to connected UDP sockets as `ECONNREFUSED`. Raw sockets (`SOCK_RAW`) see
every datagram of their protocol with its IP header; what they send gets one added.

**UDP** (`udp.c`). Checksums on, 65507-byte datagrams at most, delivery to the most
specific socket (connected, then bound address, then wildcard), `SO_REUSEADDR` to share
a port.

**TCP** (`tcp.c`). The RFC 9293 state machine, with Linux's state numbers. Retransmission
timer per RFC 6298 (initial 1 s, minimum 200 ms, maximum 60 s, Karn's rule); go-back
from the first unacknowledged byte on a timeout. Slow start (initial window per RFC
6928), congestion avoidance, fast retransmit on three duplicate ACKs, NewReno recovery.
Receiver and sender silly window avoidance, zero-window probes, delayed ACKs (40 ms, or
at once every second full segment), an out-of-order queue. MSS option from the route's
MTU. TIME_WAIT lasts 60 s; a closed socket waiting in FIN_WAIT2 gives up after 60 s.
Closing with unread data sends a reset (RFC 2525). A connection whose socket is closed
lives on in the kernel until it finishes. Not built: window scaling (so at most 64 KiB in
flight), timestamps, SACK, keepalive, urgent data, Nagle (every write goes out at once,
as with `TCP_NODELAY`).

**Sockets** (`inet.c`). Linux's calls and values: `socket bind listen accept connect
send recv sendto recvfrom getsockname getpeername setsockopt getsockopt shutdown`, plus
`read write ppoll close`. Options: `SO_REUSEADDR SO_ERROR SO_TYPE SO_RCVBUF SO_SNDBUF
SO_KEEPALIVE IP_TTL TCP_NODELAY` (keepalive and send buffer sizes are accepted and do
nothing). Non-blocking connect returns `EINPROGRESS` and completes with `POLLOUT`, with
the result in `SO_ERROR`. Ephemeral ports are 49152 to 65535. Port sharing follows Linux:
two TCP sockets may share a port if both set `SO_REUSEADDR` and neither listens.
`MSG_PEEK` and `MSG_DONTWAIT` work; `sendmsg`, `recvmsg`, `accept4` and `socketpair` do
not exist.

**C library.** `<sys/socket.h> <netinet/in.h> <netinet/tcp.h> <arpa/inet.h> <netdb.h>`.
`getaddrinfo` and `gethostbyname` read `/etc/hosts` (and always know `localhost`), then
send a DNS query for A records to the server in `/etc/resolv.conf` (127.0.0.53, where
`routerd` answers): two tries of 2.5 s. No server gives `EAI_AGAIN` at once. Services
must be numeric ports.

**Tools.** `routerd`, `ping`, `nc` (client, `-l` server, `-u` UDP, `-z` port scan, `-N`
half-close when input ends), `netstat`
(`-e` shows congestion window, RTT, RTO and retransmits; `-i` the interfaces), `ifconfig`
(also sets `loss` and `delay`), `tcpdump` (a packet socket; filters `tcp udp icmp port N
host A`). `bin/nettest.c` is the test suite. `ping` and `tcpdump` install no `SIGINT`
handler, so Ctrl-C ends them without their closing summary; give them `-c` to get it.

## 17. The package manager (`libpkg/`, `libarc/`, `bin/dpkg*`, `bin/apt*`)

Debian's package tools, written from the published formats (deb(5), deb-control(5),
deb-version(7), Debian Policy, the dpkg database files, the repository format on
wiki.debian.org). No Debian source code. Programs that contain Linux machine code cannot
run until the binary engine exists; packages can still be unpacked, queried and removed.

```
bin/dpkg, dpkg-deb, apt    one-line mains (USE_PKG); dpkg-query, apt-get, apt-cache are alias names
libpkg/cli_dpkg.c  cli_apt.c                               command lines, output formats
libpkg/dpkg.c      unpack, configure, remove, purge, triggers, conffiles
libpkg/script.c    maintainer scripts; run_command (spawn on UC.OS, posix_spawn on the host)
libpkg/db.c        /var/lib/dpkg: status, info/*.list, md5sums, conffiles, arch, dpkg.log
libpkg/deb.c       .deb reading (ar, control.tar, data.tar) through libarc
libpkg/control.c   RFC 822 paragraphs, streaming, no per-field allocation
libpkg/version.c   deb-version(7) comparison;   deps.c   relationship fields
libpkg/repo.c      sources.list, *.sources, Release, apt update;   fetch.c  pkg_fetch()
libpkg/index.c     compact in-memory index;     solve.c  CDCL solver and install order
libpkg/aptconf.c   apt.conf syntax;             conf.c   dpkg.cfg, --root, the architecture
libpkg/keyring.c   which keys a source trusts; apt-keyring (bin/apt-keyring)
libsig/            OpenPGP verification: pgp.c packets, keys, policy; clear.c armor and
                   cleartext; rsa.c bignum and RSA; ed25519.c. USE_PKG links it
libarc/            archives and compression (section 12, "libarc"); USE_PKG also links it
```

- **One program, several names.** `apt` runs as `apt-get` or `apt-cache` and `dpkg` as
  `dpkg-query` when `argv[0]` (its last component) says so. In the image those names are
  the starter programs of section 12 ("libarc"), which pass `argv[0]` on.
- **One root for everything.** Every path goes through `root_path()`. The root comes
  from `--root`/`--instdir`, else `DPKG_ROOT`, else `root` in `/etc/dpkg/dpkg.cfg`
  (the image sets `/debian`), else `/`. apt's `Dir` defaults to the same
  root, so its state lives under it too. A host build refuses to run without a root.
- **The architecture is one value**, `pkg_cfg.arch`: compile-time `PKG_NATIVE_ARCH`
  (`riscv64`, the guest architecture of `lx`), overridable by `native-architecture` in
  dpkg.cfg and, for apt, `APT::Architecture`. Foreign architectures are in `ADMINDIR/arch`.
- **States.** The status file is rewritten whole and atomically (write `status.new`,
  fsync, rename; the previous one is kept as `status-old`) at every state change, so an
  interrupted run leaves `half-installed` (with `reinstreq`), `unpacked` or
  `half-configured`, which `dpkg --configure -a`, a reinstall or `apt -f install`
  repairs. dpkg's `updates/` journal is not used.
- **Unpack** extracts every file as `NAME.dpkg-new` first and checks ownership against
  all `.list` files (refused unless `Replaces` or `--force-overwrite`); on any error the
  new files are deleted and the old version is untouched. Then everything is renamed
  into place, files the old version had and the new one does not are removed (deepest
  first; directories only when empty and not listed by another package), and the info
  files are replaced. Conffiles stay `.dpkg-new` until configure compares three MD5
  sums (on disk, recorded, new): keep the user's change (new copy as `.dpkg-dist`), or
  with `--force-confnew` install the new one (old as `.dpkg-old`).
- **Maintainer scripts** run with Policy's arguments and dpkg's environment. Root `/`:
  through the script's interpreter. Another root: through `script-runner` (meant for the
  binary engine), or with `--force-script-chrootless` through this system's shell and
  `DPKG_ROOT`. Otherwise the script cannot run: the step fails and the package stays in
  the matching state, or with `--force-unrunnable-scripts` it is logged to
  `info/PKG.unrun` and treated as done.
- **Triggers**: file triggers (`interest PATH`) and named triggers (`activate NAME`) as
  `triggers/File` and `triggers/NAME`, run as `postinst triggered` at the end of a run.
  Awaiting is not implemented: every trigger behaves as `-noawait`.
- **Unsupported system calls.** `chmod`, `chown`, `symlink`, `link`, `fsync` and
  `utimensat` are tried; where a kernel answers `ENOSYS` (or `EINVAL`), one warning per
  operation is printed and the work continues (`pkg_unsupported`). With the file system
  layer the kernel carries them all out. Hard links fall back to copies; symbolic links to
  a copy of the target when it is a regular file in the same package.
- **apt update** fetches `InRelease` (else `Release`), checks `Valid-Until`, then each
  `Packages` index the Release lists (`.xz`, `.gz`, `.zst`, then plain, or
  `Acquire::CompressionTypes::Order`; by-hash when the Release offers it), checks size and
  SHA-256 against Release, decompresses and checks the uncompressed sum too, and stores
  it under `Dir::State::lists` with apt's file names.
- **Signatures** (apt-secure(8)). `apt update` verifies `InRelease`, or `Release` with
  `Release.gpg`, against the source's keyring before it reads a byte of it, and parses
  only the text the signature covers. The keyring is `Signed-By` (files, fingerprints, or
  a key block in a deb822 field), else `trusted.gpg` and `*.gpg`/`*.asc` in
  `trusted.gpg.d/` under `Dir`. A file is trusted when at least one signature is good and
  none is bad; NO_PUBKEY, expired, revoked and unsupported signatures count neither way.
  Failure prints apt's lines (`W: GPG error: ...`, `E: The repository ... is not signed.`),
  stores nothing and exits 100. `[trusted=yes]` skips the check with a loud warning;
  `--allow-insecure-repositories` accepts an unsigned repository and marks its packages
  unauthenticated, which `install` refuses without `--allow-unauthenticated`. A
  repository that was signed before and is not now is refused unless
  `--allow-downgrade-to-insecure-repositories`.
- **libsig** checks version 4 signatures over SHA-256, SHA-384 or SHA-512 made with RSA
  (2048 to 8192 bits, PKCS#1 v1.5, checked by building the whole expected encoding and
  comparing) or Ed25519 (legacy EdDSA and the v4 Ed25519 algorithm; S < L, canonical
  keys, no small-order keys). Keys need a SHA-2 self-signature, signing flags, and for a
  subkey a valid binding with its back-signature. The cleartext parser is strict: the
  file must start with the BEGIN line, only `Hash:` headers, no NUL, no bare CR, nothing
  after the END line but blank lines. SHA-384 and SHA-1 (fingerprints only) come from
  `libarc/hash.c`; the kernel keeps its own SHA-256 in `kernel/remote.c`. Written from
  RFC 4880, RFC 9580, RFC 8017, RFC 8032 and FIPS 180-4.
- **Fetching** is `pkg_fetch(url, dest, progress)` in `fetch.c` and nowhere else:
  `file:`/`copy:` copy; `http:`/`https:` run `Acquire::http::Command` entries (default
  `curl -fsSL -o %o %u`, then `wget -q -O %o %u`) into `DEST.partial`.
- **The index** (`index.c`) streams every list and keeps per version only what the
  solver needs (relationship fields, sizes, priority, flags) in an arena, plus the byte
  offset of the stanza; `apt show` and downloads re-read the stanza. A full Debian `main`
  index for one architecture (68,829 stanzas, 55 MB) takes 28 MB of arena in UC.OS
  (32-bit pointers; 35 MB on a 64-bit host) and loads in about 0.5 to 1.1 s under Node.
  There is no on-disk binary cache like apt's `pkgcache.bin`.
- **The solver** (`solve.c`) turns versions into boolean variables and Depends,
  Pre-Depends, Conflicts, Breaks, one-version-per-name, requests and installed Essential
  packages into clauses, and runs conflict-driven clause learning. Decisions follow
  apt's preferences (first alternative, installed version, candidate, providers by
  priority; keep or upgrade installed packages; Recommends last), so a solution looks
  like apt's, and a problem with no solution is reported as such. `solve_order` gives
  removals first, then strongly connected components in dependency order: each
  component is unpacked whole and then configured, which is how dpkg tolerates Depends
  cycles. Pinning (`preferences`) is not implemented: repositories are 500, the status
  file 100.

## 18. Large files outside kernel memory (`kernel/arena.c`)

Kernel memory never shrinks, so a large file that is removed would leave its size behind
for good. A regular file whose size passes 256 KiB therefore keeps its contents in
**arenas**: separate WebAssembly memories that the host makes when the kernel asks. The
reference is the header comment of `kernel/arena.c`.

- **Shape.** An arena is cut into 256 KiB chunks and holds at most 64 MiB; at most 8 arenas
  live at once, so 512 MiB of large files in all. An arena's memory grows 2 MiB at a time.
  The kernel keeps the allocator: which chunks are free and which file owns each used one.
- **Access.** The kernel reaches an arena through a small wasm module (`AMOD` in
  `boot/host.mjs`: copy in, copy out, zero, grow) that imports the arena and the kernel's
  memory, so a copy is a wasm-to-wasm call, as with the per-process copy shim (section 6).
  A copy between an arena and a process goes straight from one to the other through a
  second instance of that shim, made the first time the pair is needed. A read or write
  wholly inside one existing chunk, by a process that already has its shim, takes a fast
  path (`arena_one` in `kernel/kernel.h`): one table read, one array read and the call,
  with no state kept.
- **Remote files.** A remote file (section 7) larger than the threshold moves into an arena
  once it has been fetched.
- **The file.** A file kept this way has `inode->owned == 2`; `inode->data` is then a table
  of chunk numbers, one per 256 KiB of the file, 0 for a hole. In every chunk the bytes past
  the file's size are zero. A sparse file holds only the chunks written, and `st_blocks`
  says so.
- **Giving memory back.** An arena with no used chunk is dropped: the kernel tells the host,
  the host clears every reference, and the engine can free the whole memory. One empty
  arena at most is kept 200 ms for the next large file (the spare), so a file that comes
  right after does not start on fresh pages. An arena that
  is at most a quarter used and wastes 4 MiB or more is first emptied into the others
  (compaction). This is how the memory of a removed large file goes back to the browser.
  Each arena's two tables (free chunks, owners) are allocated once at boot and kept, about
  3 KiB an arena at the default sizes, so making and dropping arenas leaves the kernel heap
  as it was.
- **Settings.** On by default. The boot parameter
  `ucos.arena=MIN,CHUNK,CAP,MAX,CMIN,GROW,SPARE` (KiB, except MAX, a count of arenas, and
  SPARE, in ms) changes the threshold, the chunk size, an arena's limit, the number of
  arenas, the waste that triggers compaction, the growth step and how long the spare is
  kept; `MIN` 0 turns arenas off and every file stays in kernel memory. Default
  `256,256,65536,8,4096,2048,200`. The Node tools pass it from the environment variable
  `UCOS_ARENA`.
- **Counters.** `/proc/meminfo` gains `KernelMemory`, `ArenaFiles`, `ArenaMemory`, `Arenas`,
  `ArenaMade`, `ArenaDropped`, `ArenaMoved`, `ArenaCompact` and `ArenaSpare` when arenas are
  on.

Limits:
- Starting a program that is kept in an arena, and saving or loading a large file through
  the store (persistence), pass through a kernel block the size of the file.
- When no arena has room, a write to a file already in an arena is short: it returns the
  bytes that went in, and those are marked for saving; a write that gets nothing in returns
  `ENOSPC`. A file not yet moved goes on growing in kernel memory (what should happen at the
  cap is open, DECISIONS.md).
- `fallocate` on a file in an arena sets its size without reserving chunks.
- Files that share an arena go back to the browser together, or through compaction, not one
  by one.
- `df` and `statfs` do not count arenas.
- A file comes back into kernel memory only when its size goes to 0.

## 19. The web browser (`libweb/`, `libjs/`, `bin/web/`)

`web` is a browser written for UC.OS. Nothing in it comes from WebKit, Chromium, Gecko
or any other engine: the HTML parser, the CSS engine, layout, paint, the image decoders
and the JavaScript engine are our own C. A program opts into the engine with empty
`USE_WEB` and `USE_JS` files in its directory; `USE_WEB` also links libui, libgfx and
libarc (zlib for PNG).

The pipeline, one file per stage in `libweb/` (`web.h` is the one header):

| Stage | File | What it does |
|---|---|---|
| bytes in | `net.c` | `file://` (a directory is listed), `data:`, `http://` and `https://` as HTTP/1.1 over a socket through `routerd` (redirects, chunked bodies, charset from Content-Type). `https://` goes to port 80: in a browser tab the host sends port-80 HTTP out as https (section 16), under Node it stays plain HTTP. No TLS. |
| HTML | `html.c`, `entities.c` | the WHATWG tokenizer and tree builder: insertion modes, the stack of open elements, active formatting elements with the adoption agency, foster parenting, SVG and MathML with their integration points, fragment parsing for `innerHTML`. Encodings: BOM, `<meta charset>`, UTF-8, windows-1252, ISO-8859-1, UTF-16. |
| DOM | `dom.c` | nodes, attributes with cached id and class atoms, serialization, the html5lib dump format. Names are atoms: small integers, so matching compares integers. |
| CSS | `css.c` | CSS Syntax Level 3 tokenizer and parser with its error recovery; selectors (Selectors Level 4: combinators, attributes with all operators, `:nth-*`, `:not/:is/:where/:has`, `:hover/:focus/:checked` ...) with specificity, matched right to left. |
| cascade | `style.c` | a built-in style sheet written from the HTML standard's rendering section, presentational attributes, author sheets, the style attribute, `!important`; rules indexed by the id, class or tag of their rightmost compound; `@media` and `@supports`; custom properties and `var()`; `calc()`, `min()`, `max()`, `clamp()` folded to "px + percent"; colours (148 names, hex, `rgb`, `hsl`, `light-dark`); shorthands. Page zoom multiplies absolute lengths. |
| layout | `layout.c` | boxes laid out top down at their final positions: block flow with margin collapsing, floats (lines narrow around them, new formatting contexts go beside them), inline layout with the half-leading model and `vertical-align`, inline-block, lists, tables (automatic widths, colspan, rowspan), flexbox, a grid subset, relative, absolute, fixed and sticky positioning. All boxes of one layout live in one arena, freed at once. |
| paint | `paint.c` | backgrounds (rounded, gradients), borders (all styles), shadows, text with decorations, list markers, form controls, images (bilinear scaling), clipping, opacity as an alpha factor, z-index order; only what crosses the visible rectangle. |
| fonts | `font.c` | Liberation Serif, Sans and Mono (metric-compatible with Times New Roman, Arial and Courier New), four faces each, remote files read on first use (`/usr/share/fonts/liberation`, from `fonts/liberation/` in the tree); widths from font units, so proportional text does not drift. |
| images | `image.c` | PNG (all colour types and depths, palettes, transparency, Adam7) and JPEG (baseline and progressive, any sampling up to 2x2, restart markers), cached per document by URL. |
| scripts | `script.c` | the DOM for JavaScript, on libjs (below). |

Measured under Node with `web --bench` (2026-12-01), a generated 236 KB page with 10,152
nodes and 9,665 boxes at 1024x768, best of 8 runs (first run in brackets): parse 2.7 ms
(16), cascade 4.5 ms (29), layout 6.2 ms (93, which includes reading the fonts), paint of
one screen 1.6 ms (8.4). Layout was 69 ms before its arena: the C library's `malloc`
keeps one address-ordered free list, so thousands of small frees per layout cost half
the time (node `--cpu-prof`).

**Hostile pages.** A page must not be able to crash the browser or freeze UC.OS:

- Scripts: a task over 5 seconds, or a page over 384 MiB (the JavaScript heap plus
  1 KiB per DOM node), is stopped with an exception no `catch` holds (`libweb/script.c`,
  `docs/JS.md` section 3). The check is reached inside long built-in loops and after
  forced layouts too, not only in script loops.
- Depth: every tree walk that a script can reach is iterative (`dom_next()` in
  `web.h`): free, serialize, `textContent`, `cloneNode`, `querySelectorAll`,
  `getElementsBy*`, the cascade. Elements deeper than `WEB_MAX_DEPTH` (512) get no
  style, so layout and paint, which recurse per box, never go deeper.
- Time: no operation is quadratic in the depth or the sibling count. Each node keeps
  an `ST_CONNECTED` bit (`isConnected` without walking to the root); the parser keeps
  a count of open elements per tag and an "open" bit per node (scope checks return at
  once when no element of the tag is open); `:nth-*` reuses the last sibling position
  (`dom_epoch` says when the tree changed); `js_unroot` finds a root through a hash.
- Freed nodes: a script can free nodes (a removed subtree nothing refers to). The
  window compares `doc->gen` after every entry into script and drops the old layout,
  the hovered link and the open drop-down list before it uses them. Finalizers only
  note a node whose wrapper died; `after_gc` (run by libjs at the end of a collection,
  `js_set_gc_hook`) finds each detached root once and frees what no wrapper reaches.
- Freeing in bulk: the C library's `free` walks one address-ordered list from the
  bottom, so freeing 100,000 nodes one by one in tree order took 65 s in UC.OS. A
  document, a subtree and the wrapper records of one collection are gathered
  (`web_free_begin`, `web_free`, `web_free_end` in `dom.c`), sorted by address with a
  radix sort, and freed from the top: each block merges with the neighbour freed just
  before it. The same page now takes 0.38 s.

`tools/tests/web/hostile.c` has 31 such pages (endless loops that catch the stop,
memory bombs, 100,000-deep trees from script and from the parser, huge single
allocations, loops of forced layouts, sparse arrays of length 4e9). All end within the
limits, natively with AddressSanitizer and leak checking, and the page still runs a
script afterwards.

**Memory.** Computed styles are shared between elements (`style_intern()`): equal
styles are one copy in the document's table. Nothing may write into a style once it is
computed; layout copies one before changing it (`own_style()`). Unused styles are freed
by `style_sweep()`, which the window calls when no layout exists. Measured natively
(2026-12-01) on a generated page of 6,097 elements: cascade 4,504 KiB before, 164 KiB
after (13 different styles); layout 6,024 KiB before, 3,719 KiB after (line fragment
arrays start at 2 entries instead of 16). The price is in the cascade: each style is
compared with the previous sibling's, or hashed (the plain data before `content` in
`wstyle`, 4 bytes at a time) and looked up. `web --bench` in UC.OS under Node on a page
of 600 cards (12,608 nodes), best of 8: cascade 5.6 ms before, 6.6 ms after; layout 3.3
before, 2.8 after; paint 1.2 before, 0.9 after; the whole page 13.2 to 13.5 ms both
ways.

`bin/web/main.c` is the window: an address bar, a status line, history, scrolling,
links, hover (`:hover` restyles only when some rule uses it), forms (text fields,
check boxes, radio buttons, selects; GET submission), Tab navigation, zoom
(`UI_EV_ZOOM`). It also has text modes for tests: `--dump-dom`, `--dump-css`,
`--dump-layout`, `--bench`.

What is not there: TLS of its own, cookies, POST, iframes, SVG drawing, GIF, WebP,
video, CSS transforms, animations and transitions, multi-column layout, web fonts, the
full table of 2,231 named character references (all of HTML 4's are in), template
contents as separate fragments, `<select>` drop-down menus.
