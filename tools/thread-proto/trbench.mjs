// The trampoline of boot/host.mjs with a constant pid global (today) against a mutable one that
// a host could set to the running task's id. node trbench.mjs [n]
import fs from 'node:fs';
const src = fs.readFileSync(new URL('../../boot/host.mjs', import.meta.url), 'utf8');
const body = src.slice(src.indexOf('const TRAMPOLINE'), src.indexOf(']);', src.indexOf('const TRAMPOLINE')));
const bytes = [...body.matchAll(/0x([0-9a-f]{2})/gi)].map((m) => parseInt(m[1], 16));
const TR = new Uint8Array(bytes);
const at = TR.findIndex((_, i) => TR[i] === 0x70 && TR[i + 1] === 0x69 && TR[i + 2] === 0x64 && TR[i + 3] === 0x03 && TR[i + 4] === 0x7f);
if (at < 0 || TR[at + 5] !== 0) throw new Error('pid import not found');
const TRM = TR.slice(); TRM[at + 5] = 1; // mutable
const k = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(new URL('trk.wasm', import.meta.url))), {}).exports;
const prog = new WebAssembly.Module(fs.readFileSync(new URL('trp.wasm', import.meta.url)));
const now = performance.now.bind(performance);
const n = +(process.argv[2] || 20000000);
for (const [name, m, pid] of [['const', TR, 7], ['mutable', TRM, new WebAssembly.Global({ value: 'i32', mutable: true }, 7)]]) {
  const t = new WebAssembly.Instance(new WebAssembly.Module(m), { k: { sys: k.syscall_pid }, p: { pid } });
  const p = new WebAssembly.Instance(prog, { host: { syscall: t.exports.c, now } }).exports;
  const r = []; for (let i = 0; i < 12; i++) r.push(p.bench(n));
  console.log(name, 'ns per call: cold', r[0].toFixed(2), 'best', Math.min(...r).toFixed(2), 'all', r.map((x) => x.toFixed(2)).join(' '));
}
