// Stress test of pw.c under Node: a stand-in kernel (this thread) sends signals one at a time
// to thread A, which waits on a futex word that never changes, while thread B keeps waking
// that word. Each signal must be acknowledged; one that is not within 100 ms is counted lost
// (then woken again so the run can go on). node pw.mjs [signals] [delay] [nob: no thread B]
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';
import fs from 'node:fs';
const REGION = 16 << 20, SLOT = 128 << 10;
if (!isMainThread) {
  const { module, memory, slot, fn, args } = workerData;
  const E = new WebAssembly.Instance(module, { env: { memory } }).exports;
  E.__stack_pointer.value = REGION + slot * SLOT + (64 << 10); E.__wasm_init_tls(REGION + slot * SLOT + (64 << 10));
  parentPort.postMessage('ready');
  E[fn](...args);
  parentPort.postMessage('done');
} else {
  const module = new WebAssembly.Module(fs.readFileSync(new URL('pw.wasm', import.meta.url)));
  const N = +(process.argv[2] || 20000), D = +(process.argv[3] || 0), WITH_B = process.argv[4] !== 'nob';
  for (const naive of [0, 1]) {
    const memory = new WebAssembly.Memory({ initial: 2048, maximum: 4096, shared: true });
    const i32 = new Int32Array(memory.buffer);
    const E = new WebAssembly.Instance(module, { env: { memory } }).exports;
    E.__stack_pointer.value = REGION + 100 * SLOT + (64 << 10); E.__wasm_init_tls(REGION + 100 * SLOT + (64 << 10));
    E.reset();
    const park = E.addr_park(0) >> 2, pending = E.addr_pending(0) >> 2, waitaddr = E.addr_waitaddr(0) >> 2, handled = E.addr_handled() >> 2, stop = E.addr_stop() >> 2;
    const start = (slot, fn, args) => new Promise((r) => { const w = new Worker(new URL(import.meta.url), { workerData: { module, memory, slot, fn, args } }); w.once('message', () => r(w)); });
    const a = await start(0, 'run_a', [0, naive, D]);
    const b = WITH_B ? await start(1, 'run_b', [naive, 50]) : null;
    const kick = () => {
      if (naive) Atomics.notify(i32, Atomics.load(i32, waitaddr) >> 2, 1);
      else { Atomics.compareExchange(i32, park, 0, 2); Atomics.notify(i32, park, 1); }
    };
    let lost = 0, worst = 0;
    const t0 = performance.now();
    for (let i = 0; i < N; i++) {
      Atomics.store(i32, pending, 1);
      kick();
      const ts = performance.now();
      let late = false;
      while (Atomics.load(i32, handled) !== i + 1) {
        Atomics.wait(i32, handled, i, 5);
        if (!late && performance.now() - ts > 100) { late = true; lost++; }
        if (late) kick();                       // wake it again so the run goes on
        if (performance.now() - ts > 5000) { console.log('stuck for 5 s, aborting'); process.exit(1); }
      }
      worst = Math.max(worst, performance.now() - ts);
    }
    const ms = performance.now() - t0;
    Atomics.store(i32, stop, 1); Atomics.store(i32, pending, 1); kick(); Atomics.notify(i32, E.addr_spurious() >> 2);
    const spur = Atomics.load(i32, E.addr_spurious() >> 2);
    console.log(`${naive ? 'naive Q2' : 'park words'}: delay ${D}, ${N} signals, lost ${lost}, slowest ack ${worst.toFixed(2)} ms, ${(ms / N * 1000).toFixed(1)} us per signal, ${spur} spurious wake-ups from thread B${WITH_B ? '' : ' (no thread B)'}`);
    a.terminate(); if (b) b.terminate();
  }
}
