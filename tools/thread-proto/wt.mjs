// Prototype host for wt.c under Node: threads as worker_threads on one shared memory.
// node wt.mjs [all|mem N]
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';
import fs from 'node:fs';
const imports = (m) => ({ env: { memory: m }, host: { now: performance.now.bind(performance) } });
const REGION = 16 << 20, SLOT = 128 << 10; // per thread: 64 KiB stack + TLS, above 16 MiB

if (!isMainThread) {
  const { module, memory, slot } = workerData;
  const t0 = performance.now();
  const E = new WebAssembly.Instance(module, imports(memory)).exports;
  const base = REGION + slot * SLOT;
  E.__stack_pointer.value = base + (64 << 10);
  E.__wasm_init_tls(base + (64 << 10));
  parentPort.on('message', (m) => {
    if (m.op === 'run') parentPort.postMessage({ r: E[m.fn](...m.args), t: performance.now() });
    else if (m.op === 'ping') parentPort.postMessage({ t: performance.now() });
    else if (m.op === 'park') E.park();
  });
  parentPort.postMessage({ ready: true, inst: performance.now() - t0, t: performance.now() });
} else {
  const module = new WebAssembly.Module(fs.readFileSync(new URL('wt.wasm', import.meta.url)));
  const memory = new WebAssembly.Memory({ initial: 1024, maximum: 4096, shared: true }); // 64 MiB of 256
  let slots = 0;
  const once = (w) => new Promise((r) => w.once('message', r));
  async function start() {
    const t0 = performance.now();
    const w = new Worker(new URL(import.meta.url), { workerData: { module, memory, slot: slots++ } });
    const m = await once(w);
    return { w, ms: performance.now() - t0, inst: m.inst };
  }
  const run = (w, fn, ...args) => { w.postMessage({ op: 'run', fn, args }); return once(w); };
  const main = new WebAssembly.Instance(module, imports(memory)).exports;
  main.__stack_pointer.value = REGION + 300 * SLOT + (64 << 10); main.__wasm_init_tls(REGION + 300 * SLOT + (64 << 10)); // TLS above the stack top, as in the Workers
  if (process.argv[2] === 'mem') {
    const n = +process.argv[3] || 50;
    const ws = []; for (let i = 0; i < 3; i++) (await start()).w.terminate(); // warm up
    gc(); const r0 = process.memoryUsage().rss;
    for (let i = 0; i < n; i++) { const { w } = await start(); w.postMessage({ op: 'park' }); ws.push(w); }
    await new Promise((r) => setTimeout(r, 300)); gc();
    const r1 = process.memoryUsage().rss;
    console.log(`rss delta ${((r1 - r0) / 1048576).toFixed(1)} MiB for ${n} parked Worker threads = ${((r1 - r0) / n / 1048576).toFixed(2)} MiB each`);
    process.exit(0);
  }
  // start cost
  const starts = [];
  for (let i = 0; i < 12; i++) { const s = await start(); starts.push(s.ms.toFixed(2) + '(' + s.inst.toFixed(2) + ')'); s.w.terminate(); }
  console.log('Worker start to ready, ms (instantiate part):', starts.join(' '));
  const a = (await start()).w, b = (await start()).w;
  // TLS separation
  const t1 = await run(a, 'tls_check', 11), t2 = await run(b, 'tls_check', 22), t3 = await run(a, 'tls_check', 0);
  console.log('tls: a first', t1.r, 'b first', t2.r, 'a again', t3.r, '(expect 3 3 11)');
  // pooled start: message to an idle Worker and back
  const lat = [];
  for (let b8 = 0; b8 < 8; b8++) { const t0 = performance.now(); for (let i = 0; i < 1000; i++) { a.postMessage({ op: 'ping' }); await once(a); } lat.push((performance.now() - t0)); }
  console.log('idle Worker message round trip, us (batches of 1000): cold', lat[0].toFixed(2), 'best', Math.min(...lat).toFixed(2), 'all', lat.map((x) => x.toFixed(2)).join(' '));
  for (let b8 = 0; b8 < 6; b8++) {
    main.reset();
    const n = 100000;
    const [ra, rb] = await Promise.all([run(a, 'pingpong', 0, n), run(b, 'pingpong', 1, n)]);
    console.log('pingpong round trip us', (ra.r * 1000).toFixed(3), (rb.r * 1000).toFixed(3));
  }
  for (let b8 = 0; b8 < 6; b8++) {
    main.reset();
    const n = 1000000;
    const [ra, rb] = await Promise.all([run(a, 'contend', n), run(b, 'contend', n)]);
    console.log('contended lock+inc+unlock ns per op per thread', (ra.r * 1e6).toFixed(1), (rb.r * 1e6).toFixed(1), 'counter', main.counter(), '(expect', 2 * n + ')');
  }
  for (let b8 = 0; b8 < 4; b8++) { main.reset(); const r = await run(a, 'uncontended', 10000000); console.log('uncontended lock+inc+unlock ns', (r.r * 1e6).toFixed(2)); }
  process.exit(0);
}
