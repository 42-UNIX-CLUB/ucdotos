import fs from 'node:fs';
const names = { 10: 'plain loop ns', 11: 'setjmp ns', 12: 'longjmp depth 0 ns', 13: 'longjmp depth 20 ns' };
const m = new WebAssembly.Module(fs.readFileSync(new URL('sjlj.wasm', import.meta.url)));
const e = new WebAssembly.Instance(m, { host: { now: performance.now.bind(performance), print: (a, b) => console.log(names[a] || a, typeof b === 'number' ? +b.toFixed(2) : b), block: new WebAssembly.Suspending(async () => { await new Promise((r) => setTimeout(r, 1)); }) } }).exports;
await WebAssembly.promising(e.run)();
