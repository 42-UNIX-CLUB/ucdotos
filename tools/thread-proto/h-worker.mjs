// Worker side of h.c: one thread; its system calls go to the page thread through a 64-byte
// control block (state, nr, addr, val, result), as in WORKER-PROCESSES.md approach A.
const REGION = 16 << 20, SLOT = 128 << 10;
let E, ctl, spin = 0;
function sys(nr, a, v) {
  ctl[1] = nr; ctl[2] = a; ctl[3] = v;
  Atomics.store(ctl, 0, 1); Atomics.notify(ctl, 0);
  for (let i = 0; i < spin && Atomics.load(ctl, 0) !== 2; i++);
  while (Atomics.load(ctl, 0) !== 2) Atomics.wait(ctl, 0, 1);
  const r = ctl[4]; Atomics.store(ctl, 0, 0);
  return r;
}
onmessage = (ev) => {
  const m = ev.data;
  if (m.op === 'init') {
    ctl = new Int32Array(m.ctl); spin = m.spin || 0;
    const no = () => { throw new Error('page-thread import called in a Worker'); };
    E = new WebAssembly.Instance(m.module, { env: { memory: m.memory }, host: { now: performance.now.bind(performance), sys, futex_wait: no, futex_wake: no, block: no } }).exports;
    const base = REGION + m.slot * SLOT;
    E.__stack_pointer.value = base + (64 << 10); E.__wasm_init_tls(base + (64 << 10));
    postMessage({});
  } else if (m.op === 'run') postMessage({ r: E[m.fn](...m.args) });
};
