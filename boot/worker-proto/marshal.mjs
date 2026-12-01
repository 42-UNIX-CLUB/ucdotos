// SPDX-License-Identifier: GPL-2.0-or-later
// Worker-process prototype, approach B (no shared memory): which bytes of the program's
// memory a system call READS. The worker sends exactly these bytes with the call. Bytes the
// kernel WRITES are not in this table: the proxy shim records every copy_to_user, so only
// those ranges travel back. Research code; see docs/WORKER-PROCESSES.md.
//
// Each entry returns a list of [address, length] ranges for the call's arguments a[0..5].
// A string is sent up to and including its NUL (at most PATH_MAX bytes).

const PATH_MAX = 256, TIMESPEC = 16, TERMIOS = 36, WINSIZE = 8, POLLFD = 8, SIGACTION = 24, SIGSET = 8, ITIMERVAL = 32;

export const SYS = {
  ioctl: 29, mkdirat: 34, unlinkat: 35, renameat: 38, utimensat: 88, chdir: 49,
  openat: 56, write: 64, pwrite64: 68, ppoll: 73, newfstatat: 79, nanosleep: 101,
  bind: 200, connect: 203, spawn: 500,
  // calls the kernel layers brought in (file system, signals, exec)
  mknodat: 33, symlinkat: 36, linkat: 37, statfs: 43, truncate: 45, faccessat: 48, chroot: 51,
  fchmodat: 53, fchownat: 54, readlinkat: 78, rt_sigsuspend: 133, rt_sigaction: 134,
  rt_sigprocmask: 135, execve: 221, renameat2: 276, statx: 291, faccessat2: 439, fchmodat2: 452,
  fcntl: 25, readv: 65, writev: 66, preadv: 69, pwritev: 70, setitimer: 103, setgroups: 159,
};

// helpers, given the program's memory as a Uint8Array and a DataView
const str = (u8, p, cap = PATH_MAX) => {
  if (!p) return [];
  const end = Math.min(u8.length, p + cap);
  let q = p;
  while (q < end && u8[q]) q++;
  return [[p, Math.min(q + 1, end) - p]];
};
const buf = (p, n) => (p && n > 0 ? [[p, n]] : []);
// argv / envp: a NULL-terminated array of pointers, then each string (spawn caps the blob at 64 KiB)
// struct iovec[n]: the array itself, and for a write the buffers it names
const iovec = (dv, p, n, bufs) => {
  if (!p || n <= 0 || n > 1024) return [];
  const out = [[p, n * 8]];
  if (bufs) for (let i = 0; i < n && p + i * 8 + 8 <= dv.byteLength; i++) out.push(...buf(dv.getUint32(p + i * 8, true), dv.getUint32(p + i * 8 + 4, true)));
  return out;
};
const strvec = (u8, dv, p) => {
  if (!p) return [];
  const out = [];
  let i = 0;
  for (;; i++) {
    const s = dv.getUint32(p + i * 4, true);
    if (!s) break;
    out.push(...str(u8, s, 65536));
  }
  out.push([p, (i + 1) * 4]);
  return out;
};

export const TABLE = {
  [SYS.write]: (a) => buf(a[1], a[2]),
  [SYS.pwrite64]: (a) => buf(a[1], a[2]),
  [SYS.openat]: (a, u8) => str(u8, a[1]),
  [SYS.newfstatat]: (a, u8) => str(u8, a[1]),
  [SYS.mkdirat]: (a, u8) => str(u8, a[1]),
  [SYS.unlinkat]: (a, u8) => str(u8, a[1]),
  [SYS.utimensat]: (a, u8) => [...str(u8, a[1]), ...buf(a[2], 2 * TIMESPEC)],
  [SYS.chdir]: (a, u8) => str(u8, a[0]),
  [SYS.renameat]: (a, u8) => [...str(u8, a[1]), ...str(u8, a[3])],
  [SYS.renameat2]: (a, u8) => [...str(u8, a[1]), ...str(u8, a[3])],
  [SYS.linkat]: (a, u8) => [...str(u8, a[1]), ...str(u8, a[3])],
  [SYS.symlinkat]: (a, u8) => [...str(u8, a[0]), ...str(u8, a[2])],
  [SYS.mknodat]: (a, u8) => str(u8, a[1]),
  [SYS.readlinkat]: (a, u8) => str(u8, a[1]),
  [SYS.faccessat]: (a, u8) => str(u8, a[1]),
  [SYS.faccessat2]: (a, u8) => str(u8, a[1]),
  [SYS.fchmodat]: (a, u8) => str(u8, a[1]),
  [SYS.fchmodat2]: (a, u8) => str(u8, a[1]),
  [SYS.fchownat]: (a, u8) => str(u8, a[1]),
  [SYS.statx]: (a, u8) => str(u8, a[1]),
  [SYS.statfs]: (a, u8) => str(u8, a[0]),
  [SYS.truncate]: (a, u8) => str(u8, a[0]),
  [SYS.chroot]: (a, u8) => str(u8, a[0]),
  [SYS.execve]: (a, u8, dv) => [...str(u8, a[0]), ...strvec(u8, dv, a[1]), ...strvec(u8, dv, a[2])],
  [SYS.rt_sigaction]: (a) => buf(a[1], SIGACTION),
  [SYS.rt_sigprocmask]: (a) => buf(a[1], SIGSET),
  [SYS.rt_sigsuspend]: (a) => buf(a[0], SIGSET),
  [SYS.setitimer]: (a) => buf(a[1], ITIMERVAL),
  [SYS.setgroups]: (a) => buf(a[1], a[0] * 4),
  [SYS.readv]: (a, u8, dv) => iovec(dv, a[1], a[2], false),
  [SYS.preadv]: (a, u8, dv) => iovec(dv, a[1], a[2], false),
  [SYS.writev]: (a, u8, dv) => iovec(dv, a[1], a[2], true),
  [SYS.pwritev]: (a, u8, dv) => iovec(dv, a[1], a[2], true),
  [SYS.fcntl]: (a) => {
    switch (a[1]) {
      case 5: case 6: case 7: return buf(a[2], 16);                               // F_GETLK, F_SETLK, F_SETLKW: struct flock
      case 12: case 13: case 14: case 36: case 37: case 38: return buf(a[2], 32); // the 64-bit and OFD ones: struct flock64
      default: return [];
    }
  },
  [SYS.nanosleep]: (a) => buf(a[0], TIMESPEC),
  [SYS.ppoll]: (a) => [...buf(a[0], a[1] * POLLFD), ...buf(a[2], TIMESPEC)],
  [SYS.bind]: (a) => buf(a[1], a[2]),
  [SYS.connect]: (a) => buf(a[1], a[2]),
  [SYS.spawn]: (a, u8, dv) => [...str(u8, a[0]), ...strvec(u8, dv, a[1]), ...strvec(u8, dv, a[2]), ...buf(a[3], 12)],
  [SYS.ioctl]: (a) => {
    switch (a[1] >>> 0) {
      case 0x5402: case 0x5403: case 0x5404: return buf(a[2], TERMIOS); // TCSETS, TCSETSW, TCSETSF
      case 0x5414: return buf(a[2], WINSIZE);                           // TIOCSWINSZ
      case 0x5410: return buf(a[2], 4);                                 // TIOCSPGRP
      default: return [];
    }
  },
};

// Ranges to send for one call, clipped to the memory (the kernel returns -EFAULT for the rest).
export function inputs(nr, a, u8, dv) {
  const f = TABLE[nr];
  if (!f) return [];
  const out = [];
  for (const [p, n] of f(a, u8, dv)) {
    const p0 = p >>> 0;
    if (p0 >= u8.length) continue;
    out.push([p0, Math.min(n, u8.length - p0)]);
  }
  return out;
}
