// Browser Worker for wt.c: one thread on the shared memory.
const REGION = 16 << 20, SLOT = 128 << 10;
let E;
onmessage = (ev) => {
  const m = ev.data;
  if (m.op === 'init') {
    const t0 = performance.now();
    E = new WebAssembly.Instance(m.module, { env: { memory: m.memory }, host: { now: performance.now.bind(performance) } }).exports;
    const base = REGION + m.slot * SLOT;
    E.__stack_pointer.value = base + (64 << 10);
    E.__wasm_init_tls(base + (64 << 10));
    postMessage({ ready: true, inst: performance.now() - t0, jspi: typeof WebAssembly.Suspending === 'function' });
  } else if (m.op === 'run') postMessage({ r: E[m.fn](...m.args) });
  else if (m.op === 'ping') postMessage({});
  else if (m.op === 'park') E.park();
};
