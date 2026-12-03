// Prototype: make the global __tls_base mutable in a linked module (wasm-ld leaves it
// immutable when the memory is not shared). Usage: node tlsmut.mjs in.wasm out.wasm
import fs from 'node:fs';
const b = fs.readFileSync(process.argv[2]);
let p = 8;
const leb = () => { let r = 0, s = 0, x; do { x = b[p++]; r |= (x & 127) << s; s += 7; } while (x & 128); return r >>> 0; };
let gsec = -1, gidx = -1;
// find the index of the export __tls_base and the global section
const secs = [];
while (p < b.length) { const id = b[p++]; const size = leb(); secs.push({ id, start: p, size }); p += size; }
let nimpglobals = 0;
for (const s of secs) {
  if (s.id === 2) { p = s.start; const n = leb(); for (let i = 0; i < n; i++) { let l = leb(); p += l; l = leb(); p += l; const kind = b[p++]; if (kind === 0) leb(); else if (kind === 1) { p++; const f = b[p++]; leb(); if (f & 1) leb(); } else if (kind === 2) { const f = b[p++]; leb(); if (f & 1) leb(); } else if (kind === 3) { p += 2; nimpglobals++; } else if (kind === 4) { p++; leb(); } } }
  if (s.id === 7) { p = s.start; const n = leb(); for (let i = 0; i < n; i++) { const l = leb(); const name = b.toString('latin1', p, p + l); p += l; const kind = b[p++]; const idx = leb(); if (name === '__tls_base' && kind === 3) gidx = idx; } }
  if (s.id === 6) gsec = s;
}
if (gidx < 0 || !gsec) { console.error('no exported __tls_base'); process.exit(1); }
p = gsec.start; const n = leb();
for (let i = 0; i < n; i++) {
  const typ = b[p++]; const mutAt = p++;
  if (i + nimpglobals === gidx) { b[mutAt] = 1; break; }
  // skip the init expression up to its end opcode (0x0b); constants only here
  while (b[p] !== 0x0b) { const op = b[p++]; if (op === 0x41 || op === 0x23) leb(); else if (op === 0x42) { while (b[p++] & 128); } else throw new Error('init op ' + op); }
  p++;
}
fs.writeFileSync(process.argv[3], b);
