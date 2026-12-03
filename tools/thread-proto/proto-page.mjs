// Browser half of the thread prototypes. ?t=gt (green threads), wt (Workers), env (headers).
import { gtRun } from './gt-core.mjs';
const q = new URLSearchParams(location.search);
const out = (s) => fetch('/result', { method: 'POST', body: s });
const pss = async () => +(await (await fetch('/pss')).text());
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const lines = [];
const print = (a, b) => lines.push(a + ' ' + b);
async function main() {
  const t = q.get('t');
  await out(`ua ${navigator.userAgent.match(/(Chrome|Firefox)\/[\d.]+/)?.[0]} crossOriginIsolated=${self.crossOriginIsolated} SAB=${typeof SharedArrayBuffer} JSPI=${typeof WebAssembly.Suspending}`);
  if (t === 'gt') {
    const bytes = await (await fetch('gt.wasm')).arrayBuffer();
    for (const w of ['test', 'create', 'pingpong', 'lock']) { lines.length = 0; await gtRun(bytes, w, w === 'lock' ? 40000000 : w === 'create' ? 20000 : 100000, print); await out(w + ': ' + lines.join(' | ')); }
    const n = +(q.get('n') || 2000);
    await sleep(500); const p0 = await pss();
    await new Promise((r) => gtRun(bytes, 'mem', n, () => {}, { parked: r }));
    await sleep(1000); const p1 = await pss();
    await out(`mem: PSS delta ${((p1 - p0) / 1024).toFixed(1)} MiB for ${n} parked green threads = ${((p1 - p0) / n).toFixed(1)} KiB each`);
  } else if (t === 'wt') {
    const module = await WebAssembly.compileStreaming(fetch('wt.wasm'));
    const memory = new WebAssembly.Memory({ initial: 2048, maximum: 4096, shared: true });
    let slots = 0;
    const once = (w) => new Promise((r) => { w.onmessage = (e) => r(e.data); });
    const start = async () => { const t0 = performance.now(); const w = new Worker('wt-worker.mjs', { type: 'module' }); w.postMessage({ op: 'init', module, memory, slot: slots++ }); const m = await once(w); return { w, ms: performance.now() - t0, inst: m.inst, jspi: m.jspi }; };
    const run = (w, fn, ...args) => { w.postMessage({ op: 'run', fn, args }); return once(w); };
    const main = new WebAssembly.Instance(module, { env: { memory }, host: { now: performance.now.bind(performance) } }).exports;
    main.__stack_pointer.value = (16 << 20) + 300 * (128 << 10) + (64 << 10); main.__wasm_init_tls((16 << 20) + 300 * (128 << 10) + (64 << 10)); // TLS above the stack top
    const st = []; let jspi;
    for (let i = 0; i < 12; i++) { const s = await start(); st.push(s.ms.toFixed(2) + '(' + s.inst.toFixed(2) + ')'); jspi = s.jspi; s.w.terminate(); }
    await out('Worker start to ready, ms (instantiate part): ' + st.join(' ') + ` ; JSPI inside Worker: ${jspi}`);
    const a = (await start()).w, b = (await start()).w;
    const t1 = await run(a, 'tls_check', 11), t2 = await run(b, 'tls_check', 22), t3 = await run(a, 'tls_check', 0);
    await out(`tls: ${t1.r} ${t2.r} ${t3.r} (expect 3 3 11)`);
    const lat = []; for (let k = 0; k < 8; k++) { const t0 = performance.now(); for (let i = 0; i < 1000; i++) { a.postMessage({ op: 'ping' }); await once(a); } lat.push(performance.now() - t0); }
    await out(`idle Worker message round trip us (batches of 1000): cold ${lat[0].toFixed(2)} best ${Math.min(...lat).toFixed(2)} all ${lat.map((x) => x.toFixed(2)).join(' ')}`);
    const pp = []; for (let i = 0; i < 6; i++) { main.reset(); const [ra] = await Promise.all([run(a, 'pingpong', 0, 100000), run(b, 'pingpong', 1, 100000)]); pp.push((ra.r * 1000).toFixed(3)); }
    await out('pingpong round trip us: ' + pp.join(' '));
    // hybrid: this (main) thread cannot block, so it waits with Atomics.waitAsync
    const i32 = new Int32Array(memory.buffer), pa = main.ping_addr() >> 2;
    const hm = [];
    for (let k = 0; k < 6; k++) {
      main.reset(); const n = 20000;
      const done = run(b, 'pingpong', 1, n);
      const t0 = performance.now();
      for (let i = 0; i < n; i++) {
        Atomics.store(i32, pa, 1); Atomics.notify(i32, pa, 1);
        while (Atomics.load(i32, pa) !== 0) { const w = Atomics.waitAsync(i32, pa, 1); if (w.async) await w.value; }
      }
      hm.push(((performance.now() - t0) / n * 1000).toFixed(2)); await done;
    }
    await out('main thread (waitAsync) to Worker round trip us: ' + hm.join(' '));
    const ct = []; for (let i = 0; i < 6; i++) { main.reset(); const [ra, rb] = await Promise.all([run(a, 'contend', 1000000), run(b, 'contend', 1000000)]); ct.push((ra.r * 1e6).toFixed(1) + '/' + (rb.r * 1e6).toFixed(1) + (main.counter() === 2000000 ? '' : ' BAD')); }
    await out('contended lock+inc+unlock ns per op per thread: ' + ct.join(' '));
    const un = []; for (let i = 0; i < 4; i++) { main.reset(); un.push(((await run(a, 'uncontended', 10000000)).r * 1e6).toFixed(2)); }
    await out('uncontended lock+inc+unlock ns: ' + un.join(' '));
    a.terminate(); b.terminate();
    const n = +(q.get('n') || 20);
    await sleep(2500); const p0 = await pss();
    const ws = []; for (let i = 0; i < n; i++) { const { w } = await start(); w.postMessage({ op: 'park' }); ws.push(w); }
    await sleep(1500); const p1 = await pss();
    await out(`mem: PSS delta ${((p1 - p0) / 1024).toFixed(1)} MiB for ${n} parked Worker threads = ${((p1 - p0) / 1024 / n).toFixed(2)} MiB each`);
  } else if (t === 'sj') {
    const names = { 10: 'loop', 11: 'setjmp', 12: 'longjmp0', 13: 'longjmp20' };
    const E = new WebAssembly.Instance(await WebAssembly.compileStreaming(fetch('sjlj.wasm')), { host: { now: performance.now.bind(performance), print: (a, b) => lines.push((names[a] || a) + '=' + (+b).toFixed(2)), block: new WebAssembly.Suspending(async () => { await sleep(1); }) } }).exports;
    await WebAssembly.promising(E.run)();
    await out('sjlj (ns): ' + lines.join(' '));
  } else if (t === 'h') {
    // Q1 hand-offs through a stand-in kernel on this (page) thread. h.c, h-worker.mjs.
    const module = await WebAssembly.compileStreaming(fetch('h.wasm'));
    const memory = new WebAssembly.Memory({ initial: 2048, maximum: 4096, shared: true });
    const i32 = new Int32Array(memory.buffer);
    const queues = new Map();
    const enqueue = (addr, w) => { let q = queues.get(addr); if (!q) queues.set(addr, q = []); q.push(w); };
    const kwake = (addr, n) => { const q = queues.get(addr); let k = 0; while (q && q.length && k < n) { q.shift()(); k++; } return k; };
    let pageWake = null, pending = null;
    const E = new WebAssembly.Instance(module, { env: { memory }, host: {
      now: performance.now.bind(performance),
      futex_wait(a, v) { if (Atomics.load(i32, a >> 2) !== v) return -11; const pr = new Promise((r) => { pageWake = r; }); enqueue(a, () => { const r = pageWake; pageWake = null; r(); }); pending = pr; return 0; },
      futex_wake: kwake,
      block: new WebAssembly.Suspending(async () => { if (pending) { const pr = pending; pending = null; await pr; } }),
      sys() { throw new Error('sys on the page thread'); },
    } }).exports;
    E.__stack_pointer.value = (16 << 20) + 300 * (128 << 10) + (64 << 10); E.__wasm_init_tls((16 << 20) + 300 * (128 << 10) + (64 << 10));
    let slots = 0;
    const once = (w) => new Promise((r) => { w.onmessage = (e) => r(e.data); });
    async function worker(spin) {
      const ctl = new Int32Array(new SharedArrayBuffer(64));
      const w = new Worker('h-worker.mjs', { type: 'module' });
      w.postMessage({ op: 'init', module, memory, slot: slots++, ctl: ctl.buffer, spin }); await once(w);
      const reply = (r) => { ctl[4] = r; Atomics.store(ctl, 0, 2); Atomics.notify(ctl, 0); };
      (async () => { // serve this Worker's system calls
        for (;;) {
          const s = Atomics.load(ctl, 0);
          if (s !== 1) { const x = Atomics.waitAsync(ctl, 0, s); if (x.async) await x.value; continue; }
          const nr = ctl[1], a = ctl[2], v = ctl[3];
          if (nr === 1) { reply(kwake(a, v)); continue; }
          if (Atomics.load(i32, a >> 2) !== v) { reply(-11); continue; }
          await new Promise((res) => enqueue(a, () => { reply(0); res(); }));
        }
      })();
      return w;
    }
    const run = (w, fn, ...args) => { w.postMessage({ op: 'run', fn, args }); return once(w); };
    for (const spin of [0, 200000]) {
      const w1 = await worker(spin), w2 = await worker(spin);
      const hh = [], ww = [];
      for (let k = 0; k < 6; k++) {
        E.reset(); const n = 20000;
        const other = run(w1, 'worker_side', 1, n);
        const r = await WebAssembly.promising(E.page_side)(n); await other;
        hh.push((r * 1000).toFixed(2));
      }
      for (let k = 0; k < 6; k++) {
        E.reset(); const n = 20000;
        const [ra] = await Promise.all([run(w1, 'worker_side', 0, n), run(w2, 'worker_side', 1, n)]);
        ww.push((ra.r * 1000).toFixed(2));
      }
      await out(`Worker spin ${spin}: H, page thread (JSPI) and a Worker, every wait and wake through the kernel, round trip us: ${hh.join(' ')}`);
      await out(`Worker spin ${spin}: W with Q1, two Workers, every wait and wake through the kernel, round trip us: ${ww.join(' ')}`);
      w1.terminate(); w2.terminate();
    }
  } else if (t === 'env') {
    const r = {};
    for (const p of ['cors', 'corp', 'plain']) {
      try { const x = await fetch(`http://localhost:8703/${p}`, { credentials: 'omit' }); r['fetch cors-mode /' + p] = x.status + ' ' + (await x.text()); } catch (e) { r['fetch cors-mode /' + p] = 'failed: ' + e.message; }
      try { const x = await fetch(`http://localhost:8703/${p}`, { mode: 'no-cors', credentials: 'omit' }); r['fetch no-cors /' + p] = 'type ' + x.type; } catch (e) { r['fetch no-cors /' + p] = 'failed: ' + e.message; }
      await out('step ' + p + ' done');
    }
    try { new WebAssembly.Memory({ initial: 1, maximum: 2, shared: true }); const m = new WebAssembly.Memory({ initial: 1, maximum: 2, shared: true }); new Worker('wt-worker.mjs', { type: 'module' }).postMessage({ op: 'x', m }); r.sharedMemoryToWorker = 'ok'; } catch (e) { r.sharedMemoryToWorker = 'failed: ' + e.message; }
    r.waitAsync = typeof Atomics.waitAsync;
    try { const U = new WebAssembly.Instance(await WebAssembly.compileStreaming(fetch('uw.wasm')), {}).exports; r.waitOnUnsharedMemory = 'returned ' + U.wait_unshared(); } catch (e) { r.waitOnUnsharedMemory = 'traps: ' + e.message; }
    try { // a shared-memory build on this page, used from this thread only
      const memory = new WebAssembly.Memory({ initial: 2048, maximum: 4096, shared: true });
      const E = new WebAssembly.Instance(await WebAssembly.compileStreaming(fetch('wt.wasm')), { env: { memory }, host: { now: performance.now.bind(performance) } }).exports;
      E.__stack_pointer.value = 20 << 20; E.__wasm_init_tls((20 << 20) + 1024);
      r.sharedBuildOnThisThread = 'runs, uncontended lock ns ' + (E.uncontended(1000000) * 1e6).toFixed(2) + ', buffer is ' + memory.buffer.constructor.name;
      await out('so far: ' + JSON.stringify(r));
      if (q.get('skippark')) r.atomicWaitOnPageThread = 'skipped'; else try { E.park(); r.atomicWaitOnPageThread = 'returned?'; } catch (e) { r.atomicWaitOnPageThread = 'traps: ' + e.message; }
    } catch (e) { r.sharedBuildOnThisThread = 'failed: ' + e.message; }
    await out(JSON.stringify(r, null, 1));
  }
}
main().catch((e) => out('ERROR ' + (e && e.stack || e))).finally(() => fetch('/done'));
