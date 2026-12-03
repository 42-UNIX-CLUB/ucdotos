// In-process A/B of threads.md 5.2: today's trampoline and kernel entry, (a) a mutable pid
// global, (b) one more load in the kernel, (a+b). The real trampoline bytes from boot/host.mjs,
// a stand-in for the first lines of syscall_pid. Configurations alternate within each round.
// node trbench2.mjs [calls per batch] [rounds]
import fs from 'node:fs';
const src = fs.readFileSync(new URL('../../boot/host.mjs', import.meta.url), 'utf8');
const body = src.slice(src.indexOf('const TRAMPOLINE'), src.indexOf(']);', src.indexOf('const TRAMPOLINE')));
const TR = new Uint8Array([...body.matchAll(/0x([0-9a-f]{2})/gi)].map((m) => parseInt(m[1], 16)));
const at = TR.findIndex((_, i) => TR[i] === 0x70 && TR[i + 1] === 0x69 && TR[i + 2] === 0x64 && TR[i + 3] === 0x03 && TR[i + 4] === 0x7f);
if (at < 0 || TR[at + 5] !== 0) throw new Error('pid import not found');
const TRM = TR.slice(); TRM[at + 5] = 1;
const k = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(new URL('trk2.wasm', import.meta.url))), {}).exports;
k.init();
const prog = new WebAssembly.Module(fs.readFileSync(new URL('trp.wasm', import.meta.url)));
const now = performance.now.bind(performance);
const n = +(process.argv[2] || 10000000), rounds = +(process.argv[3] || 10);
const cfg = {};
for (const [name, m, entry] of [['base', TR, 'sys_base'], ['a', TRM, 'sys_base'], ['b', TR, 'sys_b'], ['a+b', TRM, 'sys_b']]) {
  const pid = m === TRM ? new WebAssembly.Global({ value: 'i32', mutable: true }, 7) : 7;
  const t = new WebAssembly.Instance(new WebAssembly.Module(m), { k: { sys: k[entry] }, p: { pid } });
  cfg[name] = { p: new WebAssembly.Instance(prog, { host: { syscall: t.exports.c, now } }).exports, r: [] };
}
for (let i = 0; i < rounds; i++) for (const c of Object.values(cfg)) c.r.push(c.p.bench(n));
for (const [name, c] of Object.entries(cfg)) {
  const w = c.r.slice(1).sort((x, y) => x - y);
  console.log(`${name.padEnd(4)} ns per call: best ${w[0].toFixed(2)} median ${w[w.length >> 1].toFixed(2)} cold ${c.r[0].toFixed(2)}`);
}
