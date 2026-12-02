// SPDX-License-Identifier: GPL-2.0-or-later
// The settings backup calls of the kernel (settings_read, settings_write: what the page's
// backup box uses) on a settings file whose bytes live in an arena: a file that was large
// once and was cut short stays an arena file. The read must give the file's bytes, not the
// kernel's chunk table, and the write must give the old chunks back.
//   node tools/tests/arena-settings.mjs [--build=build]      (UCOS_ARENA=0: the same with arenas off)
import fs from 'node:fs';
import { boot } from '../../boot/host.mjs';

const root = new URL('../..', import.meta.url).pathname;
const opt = (n, d) => { const a = process.argv.find((x) => x.startsWith(`--${n}=`)); return a ? a.slice(n.length + 3) : d; };
const build = root + opt('build', 'build');
let checks = 0, failed = 0, out = '', acted = false;
const check = (name, ok, extra = '') => { checks++; if (!ok) failed++; console.log(`  ${ok ? 'ok  ' : 'FAIL'}  ${name}${extra ? '  ' + extra : ''}`); };
const SLOT = 4, FIRST = 'arena settings check\n', SECOND = 'replaced by the host\n'; // slot 4: term/term.uconf (boot/settings.mjs)
let sys;
function act() {
  const k = sys.k, mem = () => sys.memory.buffer;
  const r = k.settings_read(SLOT);
  const [size, ptr] = new Uint32Array(mem(), k.settings_read_info(), 3);
  const got = r ? '' : new TextDecoder().decode(new Uint8Array(mem(), ptr, size));
  check('settings_read gives the bytes of a file kept in an arena', r === 0 && got === FIRST, `result ${r}, ${JSON.stringify(got.slice(0, 40))}`);
  const data = new TextEncoder().encode(SECOND);
  new Uint8Array(mem(), k.settings_write_buffer(SLOT), data.length).set(data);
  const sizes = [0, 0, 0, 0, 0, 0]; sizes[SLOT] = data.length;
  const w = k.settings_write(1 << SLOT, ...sizes);
  check('settings_write replaces it', w === 0, `result ${w}`);
}
sys = await boot({
  kernel: fs.readFileSync(build + '/kernel.wasm'), initrd: fs.readFileSync(build + '/initrd.tar'),
  cmdline: 'init=/bin/arenatest -- settings', screen: { width: 640, height: 400 },
  log: (s) => { out += s; if (!acted && out.includes('arena-settings: ready')) { acted = true; setTimeout(act, 50); } },
  onIdle: () => {
    for (const l of out.split('\n')) if (/^  (ok|FAIL)|arena-settings:/.test(l)) console.log('    ' + l.trim());
    check('the program saw the new bytes and the chunks given back', /arenatest settings: \d+ checks, 0 failed/.test(out));
    console.log(`arena-settings: ${checks} checks, ${failed} failed`);
    process.exit(failed ? 1 : 0);
  },
});
