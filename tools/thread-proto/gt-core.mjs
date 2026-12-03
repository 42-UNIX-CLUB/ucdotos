// Green threads as JSPI stacks on one instance: the host half of gt.c, shared by
// gt.mjs (Node) and proto-page.mjs (browser).
export async function gtRun(bytes, what, N, print, hooks = {}) {
const EXIT = Symbol('exit');
const mod = new WebAssembly.Module(bytes);
let E, cur = 0, nextTid = 1;
const threads = new Map(), futex = new Map();
const mem32 = () => new Int32Array(E.memory.buffer);
const save = (t) => { t.sp = E.__stack_pointer.value; t.tls = E.__tls_base.value; };
const load = (t) => { cur = t.tid; E.__stack_pointer.value = t.sp; E.__tls_base.value = t.tls; };
const imports = { host: {
  now: performance.now.bind(performance),
  print: (a, b) => { print(a, b); if (a === 3 && hooks.parked) hooks.parked(); },
  syscall_spawn(fn, arg, sp, tls) {
    const t = { tid: nextTid++, sp, tls, pending: null };
    threads.set(t.tid, t);
    queueMicrotask(() => { load(t); WebAssembly.promising(E.__thread_start)(fn, arg).catch((e) => { if (e !== EXIT) console.log('trap', e); }); });
    return t.tid;
  },
  futex_wait(addr, val) {
    if (mem32()[addr >> 2] !== val) return -11;
    const t = threads.get(cur);
    let q = futex.get(addr); if (!q) futex.set(addr, q = []);
    t.pending = new Promise((r) => { t.wake = r; });
    q.push(t);
    return 0;
  },
  futex_wake(addr, n) {
    const q = futex.get(addr); let k = 0;
    while (q && q.length && k < n) { q.shift().wake(); k++; }
    return k;
  },
  block: new WebAssembly.Suspending(async () => {
    const t = threads.get(cur);
    save(t);
    if (t.pending) { await t.pending; t.pending = null; }
    load(t);
  }),
  thread_exit() { threads.delete(cur); throw EXIT; },
} };
E = new WebAssembly.Instance(mod, imports).exports;
const main = { tid: nextTid++, sp: E.__stack_pointer.value, tls: E.__tls_base.value };
threads.set(main.tid, main); cur = main.tid;
const which = { test: 0, create: 1, pingpong: 2, mem: 3, lock: 4 }[what];
  const p = WebAssembly.promising(E.main_entry)(which, N).catch((e) => { if (e !== EXIT) throw e; });
  if (what !== 'mem') await p;
}
