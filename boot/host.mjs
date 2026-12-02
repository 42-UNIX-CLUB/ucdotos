// SPDX-License-Identifier: GPL-2.0-or-later
// The "machine" the kernel runs on. This file, the page, boot/audio.mjs (where sound
// samples leave) and boot/hostnet.mjs (the router's way out) are the only JavaScript in
// the system. This file does what firmware and a CPU would do: load the kernel, start
// programs (a program is its own WebAssembly instance with its own memory), and
// suspend/resume their stacks. It is never on the path of a system call: programs call
// the kernel's wasm export directly.
import { audio } from './audio.mjs';
import { hostnet } from './hostnet.mjs';

const EXIT = Symbol('exit');
const P_RUN = 1;

// Per-process copy shim, hand-assembled. It imports two memories (kernel "k",
// process "p") and exports:  i(kdst, usrc, len)  copy process -> kernel
//                            o(udst, ksrc, len)  copy kernel -> process
//                            s() -> pages        size of the process memory
// This is what lets the kernel reach a program's buffers without JavaScript.
// i and o check the process-side range themselves (address not 0, address + len within the
// process memory) and return 0, or -14 (-EFAULT) without copying. So a copy costs the
// kernel one call into the shim, not two (size, then copy).
const SHIM = new Uint8Array([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
  0x01, 0x0c, 0x02, 0x60, 0x03, 0x7f, 0x7f, 0x7f, 0x01, 0x7f, 0x60, 0x00, 0x01, 0x7f, // types
  0x02, 0x13, 0x02, 0x01, 0x6b, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00, 0x00,             // import k.mem
  0x01, 0x70, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00, 0x00,                               // import p.mem
  0x03, 0x04, 0x03, 0x00, 0x00, 0x01,                                                 // functions
  0x07, 0x0d, 0x03, 0x01, 0x69, 0x00, 0x00, 0x01, 0x6f, 0x00, 0x01, 0x01, 0x73, 0x00, 0x02, // exports
  0x0a, 0x5e, 0x03,
  0x2b, 0x00,                                                                         // i(kdst, usrc, len):
  0x20, 0x01, 0x45, 0x04, 0x40, 0x41, 0x72, 0x0f, 0x0b,                               //   if (usrc == 0) return -14
  0x20, 0x01, 0xad, 0x20, 0x02, 0xad, 0x7c,                                           //   (i64)usrc + (i64)len
  0x3f, 0x01, 0xad, 0x42, 0x10, 0x86,                                                 //   (i64)memory.size(p) << 16
  0x56, 0x04, 0x40, 0x41, 0x72, 0x0f, 0x0b,                                           //   if (end > size) return -14
  0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfc, 0x0a, 0x00, 0x01,                         //   memory.copy k <- p
  0x41, 0x00, 0x0b,                                                                   //   return 0
  0x2b, 0x00,                                                                         // o(udst, ksrc, len):
  0x20, 0x00, 0x45, 0x04, 0x40, 0x41, 0x72, 0x0f, 0x0b,                               //   if (udst == 0) return -14
  0x20, 0x00, 0xad, 0x20, 0x02, 0xad, 0x7c,                                           //   (i64)udst + (i64)len
  0x3f, 0x01, 0xad, 0x42, 0x10, 0x86,                                                 //   (i64)memory.size(p) << 16
  0x56, 0x04, 0x40, 0x41, 0x72, 0x0f, 0x0b,                                           //   if (end > size) return -14
  0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfc, 0x0a, 0x01, 0x00,                         //   memory.copy p <- k
  0x41, 0x00, 0x0b,                                                                   //   return 0
  0x04, 0x00, 0x3f, 0x01, 0x0b,                                                       // s: memory.size p
]);

// Per-process syscall trampoline, hand-assembled. It imports the kernel's entry
// point k.sys(pid, nr, a..f) and a constant global p.pid, and exports
//   c(nr, a, b, c, d, e, f) = k.sys(pid, nr, a, b, c, d, e, f)
// A program's system call is: program -> trampoline -> kernel, all WebAssembly.
// The pid is fixed by the host when the process is created, so a program cannot
// pretend to be another process, and the kernel always knows who is calling.
const TRAMPOLINE = new Uint8Array([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
  0x01, 0x18, 0x02,
  0x60, 0x07, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x01, 0x7f,                   // type 0: 7 x i32 -> i32
  0x60, 0x08, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x7f, 0x01, 0x7f,             // type 1: 8 x i32 -> i32
  0x02, 0x12, 0x02,
  0x01, 0x6b, 0x03, 0x73, 0x79, 0x73, 0x00, 0x01,                                     // import k.sys: func type 1
  0x01, 0x70, 0x03, 0x70, 0x69, 0x64, 0x03, 0x7f, 0x00,                               // import p.pid: const i32 global
  0x03, 0x02, 0x01, 0x00,                                                             // one function, type 0
  0x07, 0x05, 0x01, 0x01, 0x63, 0x00, 0x01,                                           // export "c" = function 1
  0x0a, 0x16, 0x01, 0x14, 0x00,
  0x23, 0x00, 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0x20, 0x03, 0x20, 0x04, 0x20, 0x05, 0x20, 0x06, // global.get pid; local.get 0..6
  0x10, 0x00, 0x0b,                                                                   // call k.sys; end
]);

// Memory copier for fork's clone, hand-assembled. It imports the parent's memory "s" (0) and
// the child's "d" (1) and exports c(bytes): for each 4 KiB page, if the parent's page holds a
// non-zero byte, memory.copy it. The child's fresh memory is already zero, and a page that is
// never written is never faulted in by the OS: on a small program (whose 1 MiB stack region is
// mostly zero) this makes the copy about three times cheaper; on a full memory it costs the same
// as a plain copy (PERFORMANCE.md section 12).
const ZCOPY_BODY = [
  0x02, 0x02, 0x7f, 0x01, 0x7e,                                     // locals p, q: i32; (unused) i64
  0x03, 0x40,                                                       // loop pages
  0x02, 0x40,                                                       //  block skip
  0x02, 0x40,                                                       //   block nonzero
  0x20, 0x01, 0x21, 0x02,                                           //    q = p
  0x03, 0x40,                                                       //    loop words
  0x20, 0x02, 0x29, 0x03, 0x00, 0x20, 0x02, 0x29, 0x03, 0x08, 0x84, //     i64 at q | q+8
  0x20, 0x02, 0x29, 0x03, 0x10, 0x84, 0x20, 0x02, 0x29, 0x03, 0x18, 0x84, // | q+16 | q+24
  0x50, 0x45, 0x0d, 0x01,                                           //     non-zero: br nonzero
  0x20, 0x02, 0x41, 0x20, 0x6a, 0x22, 0x02,                         //     q += 32
  0x20, 0x01, 0x41, 0x80, 0x20, 0x6a, 0x49, 0x0d, 0x00,             //     q < p + 4096: again
  0x0b, 0x0c, 0x01,                                                 //    all zero: br skip
  0x0b,
  0x20, 0x01, 0x20, 0x01, 0x41, 0x80, 0x20, 0xfc, 0x0a, 0x01, 0x00, //   memory.copy d[p] <- s[p], 4096
  0x0b,
  0x20, 0x01, 0x41, 0x80, 0x20, 0x6a, 0x22, 0x01,                   //  p += 4096
  0x20, 0x00, 0x49, 0x0d, 0x00,                                     //  p < bytes: again
  0x0b, 0x0b,
];
const ZCOPY = new Uint8Array([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
  0x01, 0x05, 0x01, 0x60, 0x01, 0x7f, 0x00,                                           // type (i32) -> ()
  0x02, 0x13, 0x02, 0x01, 0x73, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00, 0x00,             // import s.mem
  0x01, 0x64, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00, 0x00,                               // import d.mem
  0x03, 0x02, 0x01, 0x00, 0x07, 0x05, 0x01, 0x01, 0x63, 0x00, 0x00,                   // func c, exported
  0x0a, ZCOPY_BODY.length + 2, 0x01, ZCOPY_BODY.length, ...ZCOPY_BODY,
]);

// Large files live outside the kernel's memory, in arenas (kernel/arena.c). One of these
// per arena: it imports the kernel's memory "k" (0)
// and the arena's memory "a" (1) and exports
//   r(kdst, asrc, len)  copy arena -> kernel      w(adst, ksrc, len)  copy kernel -> arena
//   z(adst, len)        zero a range of the arena g(pages) -> old size or -1: grow the arena
// No range checks: only the kernel calls it, with offsets from its own chunk allocator.
// Copies between an arena and a process use SHIM itself, with the arena in the place of "k".
const AMOD_FN = [
  [0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfc, 0x0a, 0x00, 0x01],     // r: memory.copy k <- a
  [0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfc, 0x0a, 0x01, 0x00],     // w: memory.copy a <- k
  [0x20, 0x00, 0x41, 0x00, 0x20, 0x01, 0xfc, 0x0b, 0x01],           // z: memory.fill a
  [0x20, 0x00, 0x40, 0x01],                                         // g: memory.grow a
].map((b) => [b.length + 2, 0x00, ...b, 0x0b]);
const AMOD = new Uint8Array([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
  0x01, 0x11, 0x03, 0x60, 0x03, 0x7f, 0x7f, 0x7f, 0x00, 0x60, 0x02, 0x7f, 0x7f, 0x00, 0x60, 0x01, 0x7f, 0x01, 0x7f, // types
  0x02, 0x13, 0x02, 0x01, 0x6b, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00, 0x00,             // import k.mem
  0x01, 0x61, 0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00, 0x00,                               // import a.mem
  0x03, 0x05, 0x04, 0x00, 0x00, 0x01, 0x02,                                           // functions
  0x07, 0x11, 0x04, 0x01, 0x72, 0x00, 0x00, 0x01, 0x77, 0x00, 0x01, 0x01, 0x7a, 0x00, 0x02, 0x01, 0x67, 0x00, 0x03, // exports r w z g
  0x0a, AMOD_FN.reduce((n, f) => n + f.length, 1), 0x04, ...AMOD_FN.flat(),
]);

export function checkSupport() {
  const missing = [];
  if (typeof WebAssembly !== 'object') missing.push('WebAssembly');
  else {
    if (typeof WebAssembly.Suspending !== 'function') missing.push('WebAssembly JSPI (Chrome 137+, Firefox 153+, Safari 27+)');
    if (!WebAssembly.validate(SHIM)) missing.push('WebAssembly multi-memory');
  }
  return missing;
}

// extend: research hook, off by default. extend(hostImports, ctx) returns the imports the
// kernel gets instead (boot/worker-proto/ext.mjs uses it to run some processes in Workers).
// remote(url): how remote files are fetched (kernel/remote.c); a Promise of a fetch Response.
// The page passes fetch relative to its own folder; the Node tools read the build directory.
// onClipboard(text): the clipboard (clipd) has text for the computer's clipboard.
// onSelection(text): text selected in UC.OS, for the computer's primary selection.
export async function boot({ kernel, initrd, cmdline = '', screen = null, log = () => {}, onIdle = () => {}, onFrame = () => {}, onPointerLock = () => {}, onClipboard = () => {}, onSelection = () => {}, debug = false, extend = null, store = null, storeFlags = 0, sound = {}, net = {}, remote = (url) => fetch(url) }) {
  const dec = new TextDecoder();
  // Arenas: memories for the contents of large files, made and dropped when the kernel asks.
  // The Node tools can set the kernel's parameter from the environment: UCOS_ARENA=0 turns
  // arenas off, UCOS_ARENA=MIN,CHUNK,CAP,MAX,CMIN,GROW,SPARE sets them (kernel/arena.c).
  const arenaEnv = globalThis.process && globalThis.process.env && globalThis.process.env.UCOS_ARENA;
  if (arenaEnv && /^[0-9,]+$/.test(arenaEnv)) cmdline = `ucos.arena=${arenaEnv}${cmdline ? ' ' + cmdline : ''}`;
  const arenas = [];              // index -> { mem, slot, pairs: Map of process -> table slot }
  const arenaSlots = [], pairSlots = [];
  function arenaNew(idx, maxPages) {
    try {
      const m = new WebAssembly.Memory({ initial: 0, maximum: maxPages });
      const x = new WebAssembly.Instance(arenaModule, { k: { mem: k.memory }, a: { mem: m } }).exports;
      const slot = arenaSlots.length ? arenaSlots.pop() : table.grow(4);
      table.set(slot, x.r); table.set(slot + 1, x.w); table.set(slot + 2, x.z); table.set(slot + 3, x.g);
      arenas[idx] = { mem: m, slot, pairs: new Map() };
      return slot;
    } catch (e) {
      if (debug) log(`[host] arena ${idx}: ${e && e.message}\n`);
      return -12;
    }
  }
  // Every reference goes: the table entries, the shims that import the memory, the object itself.
  function arenaDrop(idx) {
    const A = arenas[idx];
    if (!A) return;
    for (let j = 0; j < 4; j++) table.set(A.slot + j, null);
    arenaSlots.push(A.slot);
    for (const s of A.pairs.values()) { table.set(s, null); table.set(s + 1, null); pairSlots.push(s); }
    arenas[idx] = null;
  }
  // A direct shim for one process and one arena, made the first time that process touches it.
  function arenaPair(idx, pid) {
    const A = arenas[idx], P = procs.get(pid);
    if (!A || !P || !P.inst) return -3;
    try {
      const x = new WebAssembly.Instance(shimModule, { k: { mem: A.mem }, p: { mem: P.inst.exports.memory } }).exports;
      const slot = pairSlots.length ? pairSlots.pop() : table.grow(2);
      table.set(slot, x.i); table.set(slot + 1, x.o);
      A.pairs.set(P, slot);
      return slot;
    } catch { return -12; }
  }
  // A process instance is gone (exit, exec, migrate): its direct shims hold its memory and the arenas'.
  function arenaUnpair(P) {
    for (const A of arenas) {
      if (!A) continue;
      const s = A.pairs.get(P);
      if (s === undefined) continue;
      table.set(s, null); table.set(s + 1, null); pairSlots.push(s);
      A.pairs.delete(P);
    }
  }
  let clipParts = null, clipLast = null, selLast = null; // pieces of the text on its way out, the last whole one, the last selection
  // What the device reports, for sysinfo. Browsers that do not say get a 4 GiB default.
  const deviceMemory = ((globalThis.navigator && globalThis.navigator.deviceMemory) || 4) * 2 ** 30;
  // yieldTask(f): run f after one turn of the event loop, without the 4 ms clamp that
  // browsers put on repeated setTimeout(0). Used when the kernel preempts a process.
  const yieldQueue = [];
  const yieldChannel = new MessageChannel();
  // A process that keeps yielding must not starve sleeping ones: some event loops serve a
  // steady stream of messages ahead of timers. So every yield first wakes sleepers that are due.
  const sleepers = new Set();
  // turnAt: when the event loop last had a turn that we know of. Two programs that only wake
  // each other (a writer filling a terminal and the terminal emptying it) resume through
  // promises alone, and no single run is long enough for the kernel's time slice: without a
  // forced turn the page would never draw, read a key or fire a timer again. So a program
  // that resumes more than TURN_MS after the last turn waits for one first (makeBlock).
  const TURN_MS = 8;
  let turnAt = performance.now();
  const turn = () => { turnAt = performance.now(); }; // called where a new turn begins: a timer, input, a yield
  yieldChannel.port1.onmessage = () => {
    turn();
    if (sleepers.size) { const now = performance.now(); for (const S of sleepers) if (S.deadline <= now) S.fire(); }
    const f = yieldQueue.shift();
    if (f) f();
    if (!yieldQueue.length && port.unref) port.unref(); // Node: do not keep the process alive when idle
  };
  const port = yieldChannel.port1;
  if (port.unref) port.unref();
  const yieldTask = (f) => { if (port.ref) port.ref(); yieldQueue.push(f); yieldChannel.port2.postMessage(0); };
  // The forced turn must be a whole one. Node serves up to a thousand messages in a row
  // before it looks at its timers again, so there it takes setImmediate (the test tools wait on timers).
  const fullTurn = typeof setImmediate === 'function' ? (f) => setImmediate(() => { turn(); f(); }) : yieldTask;
  const shimModule = await WebAssembly.compile(SHIM);
  const trampModule = await WebAssembly.compile(TRAMPOLINE);
  const zcopyModule = await WebAssembly.compile(ZCOPY);
  const arenaModule = await WebAssembly.compile(AMOD);
  const procs = new Map();        // pid -> { pid, dead, wake, timer, slot }
  const modules = new Map();      // cache of compiled programs
  const freeSlots = [];
  // A slot given back is emptied first: a shim left in the table keeps the dead process's
  // memory reachable, and the engine cannot collect it until another process takes the slot.
  function freeSlot(P) {
    if (P.slot === undefined) return;
    table.set(P.slot, null); table.set(P.slot + 1, null); table.set(P.slot + 2, null);
    freeSlots.push(P.slot);
    P.slot = undefined;
  }
  let k, table;
  const mem = () => new Uint8Array(k.memory.buffer);
  const rnd = new Uint32Array(1);
  let ktimer = 0, kgen = 0;

  function stop(P) {              // let a parked stack unwind
    P.dead = true;
    if (P.wake) { const w = P.wake; P.wake = null; w(); }
  }
  const host = {
    log(p, n) { log(dec.decode(mem().slice(p, p + n), { stream: true })); },
    // Passed bound, not wrapped in an arrow function: Chromium then calls it from wasm about
    // 2.5 times faster (120 ns instead of 330 ns), which is most of the cost of clock_gettime.
    now: performance.now.bind(performance),
    epoch: () => Date.now(),
    random() { crypto.getRandomValues(rnd); return rnd[0]; },
    memory: () => deviceMemory,
    arena_new: arenaNew, arena_drop: arenaDrop, arena_pair: arenaPair,
    fb_dirty() { onFrame(); },
    // /dev/dsp: samples go to the browser's audio thread, or a stand-in (boot/audio.mjs)
    ...audio(() => k, { log, ...sound }),
    // persistence (boot/store.mjs); without a store the kernel never calls these
    ...(store ? store.imports : { store_kick() {}, store_fetch() {}, store_wipe() {} }),
    // Remote files: the kernel asks once per file, on its first open (see the block below).
    fetch(id, p, n, dst, size, gz) {
      const url = new TextDecoder().decode(mem().slice(p, p + n));
      queueMicrotask(() => fetchRemote(id, url, dst, size, gz)); // never call back into the kernel from inside an import
    },
    // The window manager captured (1) or released (0) the mouse for a fullscreen game: the
    // page locks or unlocks the browser's pointer (boot/page.mjs).
    pointer_lock(on) { onPointerLock(!!on); },
    // /dev/hostnet: what the page can do on the router's behalf (boot/hostnet.mjs)
    ...hostnet(() => k, net),
    // The kernel's timers (TCP retransmission, loopback delivery): call timer_fire in ms
    // milliseconds, 0 = on the next turn of the event loop, <0 = cancel. One at a time.
    timer(ms) {
      clearTimeout(ktimer);
      const g = ++kgen;
      if (ms < 0) return;
      const fire = () => { if (g === kgen) k.timer_fire(); };
      if (ms === 0) yieldTask(fire); else ktimer = setTimeout(() => { turn(); fire(); }, ms);
    },
    clip_out(p, n, flags) {
      if (flags & 1) clipParts = [];
      if (!clipParts) return;
      if (flags & 4) { clipParts = null; return; }
      if (n) clipParts.push(mem().slice(p, p + n));
      if (!(flags & 2)) return;
      const all = new Uint8Array(clipParts.reduce((s, a) => s + a.length, 0));
      let o = 0;
      for (const a of clipParts) { all.set(a, o); o += a.length; }
      clipParts = null;
      const text = new TextDecoder().decode(all);
      if (flags & 8) { selLast = text; onSelection(text); } else { clipLast = text; onClipboard(text); }
    },
    wake(pid) {
      const P = procs.get(pid);
      if (P && P.wake) { const w = P.wake; P.wake = null; w(); }
    },
    reap(pid) {
      const P = procs.get(pid);
      if (!P) return;
      procs.delete(pid);
      stop(P);
      arenaUnpair(P);
      freeSlot(P);
      if (procs.size === 0) queueMicrotask(() => { if (procs.size === 0) onIdle(); });
    },
    spawn(pid, ptr, len, cacheable) {
      const P = { pid, dead: false, wake: null, timer: 0, slot: undefined };
      procs.set(pid, P);
      load(P, ptr, len, cacheable);
    },
    // execve: the same pid gets a new program. The old instance is inside this very system
    // call; the kernel returns -ERESTARTSYS to it, and its block() finds it dead and throws
    // EXIT, which ends its stack without running any more of its code. Its memory goes with it.
    exec(pid, ptr, len, cacheable) {
      const old = procs.get(pid);
      const P = { pid, dead: false, wake: null, timer: 0, slot: undefined };
      if (old) { P.slot = old.slot; old.slot = undefined; stop(old); arenaUnpair(old); }
      procs.set(pid, P);
      load(P, ptr, len, cacheable);
    },
    // fork's primitive: a new instance of the parent's module, with a copy of its memory and
    // of its exported mutable globals, made right now (the parent is inside this call, so its
    // memory does not change). The child then starts at its export __fork_child.
    // Returns 0, or -errno: -ENOEXEC if the program has no __fork_child, -ENOMEM if it failed.
    clone(ppid, cpid) {
      const PP = procs.get(ppid);
      if (!PP || !PP.inst || typeof PP.inst.exports.__fork_child !== 'function') return -8;
      const P = { pid: cpid, dead: false, wake: null, timer: 0, slot: undefined };
      try {
        instantiate(P, PP.mod, new WebAssembly.Instance(trampModule, { k: { sys: k.syscall_pid }, p: { pid: cpid } }));
        const src = PP.inst.exports.memory, dst = P.inst.exports.memory;
        const grow = (src.buffer.byteLength - dst.buffer.byteLength) / 65536;
        if (grow > 0) dst.grow(grow);
        const bytes = src.buffer.byteLength;
        if (bytes <= 0xfffff000) new WebAssembly.Instance(zcopyModule, { s: { mem: src }, d: { mem: dst } }).exports.c(bytes);
        else new Uint8Array(dst.buffer).set(new Uint8Array(src.buffer)); // a full 4 GiB memory: c() takes a 32-bit size
        for (const name of mutableGlobals(PP)) P.inst.exports[name].value = PP.inst.exports[name].value;
        attach(P);
      } catch (e) {
        if (debug) log(`[host] clone of pid ${ppid} failed: ${e && e.message}\n`);
        freeSlot(P);
        return -12;
      }
      procs.set(cpid, P);
      queueMicrotask(() => run(P, '__fork_child'));
      return 0;
    },
  };
  // migrate: the same pid continues in a new instance with a fresh memory of the same size,
  // holding only the ranges the process listed (u32 start, length pairs at ptr in its memory).
  // Outside them it holds what a new instance holds: the module's data segments, else zero.
  // The old instance is inside this call; like exec, it is thrown away when it asks to wait.
  // Returns 0, or -errno and nothing changed: -ENOEXEC without __migrate_resume, -EFAULT for a
  // range outside memory, -ENOMEM if the new instance cannot be made.
  host.migrate = (pid, ptr, n) => {
    const PP = procs.get(pid);
    if (!PP || !PP.inst || typeof PP.inst.exports.__migrate_resume !== 'function') return -8;
    const src = PP.inst.exports.memory, bytes = src.buffer.byteLength;
    const r = new Uint32Array(src.buffer, ptr, n * 2).slice();
    for (let i = 0; i < n; i++) if (r[2 * i] + r[2 * i + 1] > bytes) return -14;
    const P = { pid, dead: false, wake: null, timer: 0, slot: undefined };
    try {
      instantiate(P, PP.mod, new WebAssembly.Instance(trampModule, { k: { sys: k.syscall_pid }, p: { pid } }));
      const dst = P.inst.exports.memory;
      const grow = (bytes - dst.buffer.byteLength) / 65536;
      if (grow > 0) dst.grow(grow);
      const s8 = new Uint8Array(src.buffer), d8 = new Uint8Array(dst.buffer);
      for (let i = 0; i < n; i++) if (r[2 * i + 1]) d8.set(s8.subarray(r[2 * i], r[2 * i] + r[2 * i + 1]), r[2 * i]);
      for (const name of mutableGlobals(PP)) P.inst.exports[name].value = PP.inst.exports[name].value;
      P.slot = PP.slot;
      attach(P);
    } catch (e) {
      if (debug) log(`[host] migrate of pid ${pid} failed: ${e && e.message}\n`);
      return -12;
    }
    PP.slot = undefined;
    stop(PP);
    arenaUnpair(PP);
    procs.set(pid, P);
    queueMicrotask(() => run(P, '__migrate_resume'));
    return 0;
  };
  function load(P, ptr, len, cacheable) {
    const key = ptr + ':' + len;
    let compiled = cacheable ? modules.get(key) : undefined;
    if (!compiled) {
      compiled = WebAssembly.compile(mem().slice(ptr, ptr + len));
      if (cacheable) modules.set(key, compiled);
    }
    compiled.then((mod) => start(P, mod), (e) => { if (debug) log(`[host] pid ${P.pid}: ${e.message}\n`); if (!P.dead) k.proc_crashed(P.pid, 4); });
  }
  // The names of the exported globals that can be written (the stack pointer, at least, when
  // the program is linked with --export=__stack_pointer), found once per module.
  const globalNames = new WeakMap();
  function mutableGlobals(P) {
    let names = globalNames.get(P.mod);
    if (!names) {
      names = [];
      for (const [name, v] of Object.entries(P.inst.exports)) {
        if (!(v instanceof WebAssembly.Global)) continue;
        try { v.value = v.value; names.push(name); } catch { /* immutable */ }
      }
      globalNames.set(P.mod, names);
    }
    return names;
  }

  function makeBlock(P) {
    const pid = P.pid;
    const alive = () => !P.dead && k.proc_state(pid) === P_RUN;
    // block(): park this program's stack until the kernel wakes it or a timeout passes.
    return new WebAssembly.Suspending(async () => {
      if (!alive()) throw EXIT;
      k.proc_account(pid, performance.now() - P.t0);
      const ms = k.block_timeout(pid);
      if (ms !== -2) await new Promise((resolve) => { // -2: do not wait (a signal handler is to run)
        P.wake = resolve;
        const fire = () => { if (P.wake === resolve) { P.wake = null; resolve(); } };
        if (ms === 0) yieldTask(fire);
        else if (ms > 0) { P.deadline = performance.now() + ms; P.fire = fire; sleepers.add(P); P.timer = setTimeout(() => { turn(); fire(); }, ms); }
      });
      sleepers.delete(P);
      clearTimeout(P.timer);
      let now = performance.now();
      if (now - turnAt > TURN_MS) { await new Promise(fullTurn); now = performance.now(); } // see turnAt
      if (!alive()) throw EXIT;
      k.set_current(pid);
      P.t0 = now;
      k.proc_resumed(pid, P.t0);
    });
  }
  // The program instance (synchronous: clone needs it within the parent's system call).
  function instantiate(P, mod, tramp) {
    P.mod = mod;
    P.inst = new WebAssembly.Instance(mod, { host: { syscall: tramp.exports.c, block: makeBlock(P) } });
  }
  // The copy shim, in the kernel's table (an exec reuses the slots of the program it replaces).
  function attach(P) {
    const shim = new WebAssembly.Instance(shimModule, { k: { mem: k.memory }, p: { mem: P.inst.exports.memory } });
    const slot = P.slot !== undefined ? P.slot : freeSlots.length ? freeSlots.pop() : table.grow(3);
    P.slot = slot;
    table.set(slot, shim.exports.i);
    table.set(slot + 1, shim.exports.o);
    table.set(slot + 2, shim.exports.s);
    k.proc_attach(P.pid, slot, slot + 1, slot + 2);
  }
  async function start(P, mod) {
    if (P.dead) return;
    const pid = P.pid;
    try {
      const tramp = await WebAssembly.instantiate(trampModule, { k: { sys: k.syscall_pid }, p: { pid } });
      if (P.dead) return;
      instantiate(P, mod, tramp);
      attach(P);
    } catch (e) {
      if (debug) log(`[host] pid ${pid} failed to load: ${e.message}\n`);
      if (!P.dead) k.proc_crashed(pid, 4);
      return;
    }
    await run(P, '_start');
  }
  // Run the program from an entry point (_start, or __fork_child in a cloned process).
  async function run(P, entry) {
    if (P.dead) return;
    const pid = P.pid;
    k.set_current(pid);
    P.t0 = performance.now();
    k.proc_resumed(pid, P.t0);
    try {
      await WebAssembly.promising(P.inst.exports[entry])();
      // An entry point must not return; one that does has nowhere to go.
      if (!P.dead && k.proc_state(pid) === P_RUN) k.proc_crashed(pid, 11);
    } catch (e) {
      if (e !== EXIT) {           // a wasm trap: bad memory access, unreachable, stack overflow
        if (debug) log(`[host] pid ${pid} trapped: ${e && e.message}\n`);
        if (!P.dead) k.proc_crashed(pid, 11);
      }
    }
  }

  // ---- remote files and imports (kernel/remote.c) ----
  // Bytes go straight from the response (or the dropped file) into a kernel buffer, one chunk
  // at a time; the kernel hashes them as they arrive. No copy of the whole file is kept here.
  // pump() resolves 1 when the stream ended, 0 when it failed, -1 when the kernel refused the
  // bytes (it has then ended the transfer itself: do not call remote_end, the id may be reused).
  async function pump(id, stream, dst, size) {
    const reader = stream.getReader();
    let got = 0;
    try {
      for (;;) {
        const { done, value } = await reader.read();
        if (done) return 1;
        if (got + value.length > size) { reader.cancel().catch(() => {}); return 0; }
        mem().set(value, dst + got); // a fresh view each time: kernel memory may have grown meanwhile
        if (k.remote_data(id, value.length) < 0) { reader.cancel().catch(() => {}); return -1; }
        got += value.length;
      }
    } catch { return 0; }
  }
  // A .gz copy unpacked with the browser's own decoder. A server that already sent it with
  // Content-Encoding: gzip hands over the plain bytes, so look at the first two bytes.
  async function gunzip(body) {
    const reader = body.getReader();
    let first = await reader.read(); // before the stream exists: it starts pulling at once
    const plain = new ReadableStream({
      async pull(c) { const r = first || await reader.read(); first = null; if (r.done) c.close(); else c.enqueue(r.value); },
      cancel(why) { return reader.cancel(why); },
    });
    return !first.done && first.value[0] === 0x1f && first.value[1] === 0x8b ? plain.pipeThrough(new DecompressionStream('gzip')) : plain;
  }
  async function fetchRemote(id, url, dst, size, gz) {
    let ok = 0;
    try {
      let r = gz ? await remote(url + '.gz').catch(() => null) : null;
      let body;
      if (r && r.ok) body = await gunzip(r.body);
      else {
        r = await remote(url);
        if (!r.ok) throw new Error(`HTTP ${r.status}`);
        body = r.body;
      }
      ok = await pump(id, body, dst, size);
    } catch (e) { log(`[host] ${url}: ${e && e.message || e}\n`); }
    if (ok >= 0) k.remote_end(id, ok);
  }
  // A file from outside (dropped onto the page): becomes the regular file at path.
  // Resolves 0, or a negative errno (-5 EIO if the bytes did not arrive or the name is taken).
  async function importFile(path, blob) {
    const name = new TextEncoder().encode(path);
    if (name.length >= 256) return -36;
    mem().set(name, k.remote_scratch());
    const id = k.import_begin(name.length, blob.size);
    if (id < 0) return id;
    const ok = await pump(id, blob.stream(), k.remote_buf(id), blob.size);
    return ok < 0 || k.remote_end(id, ok) < 0 ? -5 : 0;
  }
  // ---- end of remote files ----

  const imports = extend ? extend(host, { get k() { return k; }, procs, log, debug }) : host;
  const { instance } = await WebAssembly.instantiate(kernel, { host: imports });
  k = instance.exports;
  table = k.__indirect_function_table;
  const put = (bytes) => { const p = k.boot_alloc(bytes.length); mem().set(bytes, p); return p; };
  const initrdPtr = put(initrd);
  const cmdPtr = put(new TextEncoder().encode(cmdline + '\0'));
  if (screen) k.fb_resize(screen.width, screen.height);
  if (store) store.preboot(k, put, storeFlags); // the stored layer goes over the image inside kmain, before init starts
  const rc = k.kmain(initrdPtr, initrd.length, cmdPtr);
  if (store) store.started();
  return {
    k, rc, procs,
    memory: k.memory,
    // Screen: the kernel owns the pixels; the host only shows them.
    frame() { return { addr: k.fb_addr(), width: k.fb_width(), height: k.fb_height() }; },
    // The rectangle written since the last call, { x, y, w, h } (w = 0: nothing), and a new one starts.
    damage() {
      const d = new Uint32Array(k.memory.buffer, k.fb_damage(), 4);
      return d[0] > d[2] ? { x: 0, y: 0, w: 0, h: 0 } : { x: d[0], y: d[1], w: d[2] - d[0] + 1, h: d[3] - d[1] + 1 };
    },
    resize(width, height) { k.fb_resize(width, height); },
    // Input: Linux evdev triples (type, code, value); a batch ends with (0, 0, 0).
    input(type, code, value) { turn(); k.input_event(type, code, value); },
    consoleInput(str) { turn(); for (const b of new TextEncoder().encode(str)) k.console_input(b); },
    consoleEOF() { k.console_input(-1); },
    importFile,
    // The last text the clipboard sent out for the computer's clipboard (tests read it).
    get clipboardOut() { return clipLast; },
    // The last text sent out for the computer's primary selection (tests read it).
    get selectionOut() { return selLast; },
    // Text pasted into the page: becomes /dev/hostclip's next record (clipd adds it to the
    // clipboard). At most 1 MiB of UTF-8. Returns false if it was not taken.
    hostPaste(str) {
      const bytes = new TextEncoder().encode(str);
      const p = k.hostclip_buf(bytes.length);
      if (!p) return false;
      mem().set(bytes, p);
      k.hostclip_ready(bytes.length);
      return true;
    },
  };
}
