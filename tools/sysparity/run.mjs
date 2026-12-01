// SPDX-License-Identifier: GPL-2.0-or-later
// sysparity: compare UC.OS system calls with Linux, then time the calls that match.
//
//   node tools/sysparity/run.mjs test   [--tree=PATH] [--only=CALL,...] [--native] [--verbose]
//   node tools/sysparity/run.mjs bench  [--tree=PATH] [--only=CALL,...] [--ms=300]
//   node tools/sysparity/run.mjs regen  rewrite tools/sysparity/reference.txt on this Linux machine
//
// The cases are bin/sysparity/*.c (rules in bin/sysparity/sp.h). The same source runs
// natively (the reference: the Linux kernel of the machine that ran `regen`) and inside
// UC.OS built from --tree (default: this tree), and the outputs are compared case by case.
// A call passes when every one of its cases gives the same facts as Linux.
//
// `bench` first runs `test`, then times only the calls that passed, inside UC.OS and
// natively on this machine, and prints both side by side.
//
// --tree=PATH tests another working tree (for example another agent's worktree) without
// editing its files: the runner builds that tree into PATH/build-sysparity (git-ignored),
// compiles bin/sysparity from THIS tree against that tree's C library, and puts it into
// that build's image. Nothing is deleted. Results go to PATH/build-sysparity/sysparity/.
//
// --src=DIR and --ref=FILE: cases and reference from elsewhere (a private copy while
// writing cases); the native build then goes next to DIR, in DIR/../native.
// Options: --build=NAME (default build-sysparity), --native (run the native build now
// instead of reading reference.txt), --timeout=SECONDS for one UC.OS run (default 300),
// --as-root (run the cases as root inside UC.OS; the default is the desktop user, uid 1000,
// like the unprivileged native run), --verbose (every differing fact), --json.
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '../..');
const args = process.argv.slice(2);
const flag = (n) => args.includes('--' + n);
const opt = (n, d) => { const a = args.find((x) => x.startsWith(`--${n}=`)); return a ? a.slice(n.length + 3) : d; };
const mode = args.find((a) => !a.startsWith('--')) || 'test';
const tree = path.resolve(opt('tree', root));
const bname = opt('build', 'build-sysparity');
const bdir = path.join(tree, bname);
const only = opt('only', '');
const timeout = Number(opt('timeout', 300)) * 1000;
const srcDir = path.resolve(opt('src', path.join(root, 'bin/sysparity')));
const refFile = path.resolve(opt('ref', path.join(here, 'reference.txt')));
const sources = () => fs.readdirSync(srcDir).filter((f) => /^[a-z].*\.c$/.test(f)).map((f) => path.join(srcDir, f));
const stamp = new Date().toISOString().replace(/[:.]/g, '-');
const log = (s) => process.stderr.write(s + '\n');
function sh(cmd, argv, o = {}) {
  const r = spawnSync(cmd, argv, { encoding: 'utf8', maxBuffer: 1 << 28, ...o });
  if (r.error && r.error.code !== 'ETIMEDOUT') throw r.error; /* a timeout is a hang: runResumable records it and goes on */
  return r;
}
function must(r, what) {
  if (r.status !== 0) { log(`sysparity: ${what} failed (status ${r.status})\n${(r.stdout || '').slice(-3000)}${(r.stderr || '').slice(-3000)}`); process.exit(1); }
  return r;
}

// ---------- native build and runs ----------
const ndir = opt('src') ? path.join(path.dirname(srcDir), 'native') : path.join(root, 'build-native');
const nbin = path.join(ndir, 'sysparity');
function buildNative() {
  fs.mkdirSync(path.join(ndir, 'tmp'), { recursive: true });
  must(sh('cc', ['-O2', '-Wall', '-Wextra', '-Wno-unused-parameter', '-o', nbin, ...sources()], { env: { ...process.env, TMPDIR: path.join(ndir, 'tmp') } }), 'native build');
}
function runNative(argv) {
  const work = path.join(ndir, 'sysparity-work', stamp + '-' + argv[0]);
  fs.mkdirSync(work, { recursive: true });
  return runResumable((extra) => sh(nbin, [...argv, ...extra], { cwd: work, env: { ...process.env, SP_DIR: work }, timeout }), argv[0] === 'test');
}

// ---------- UC.OS build and runs ----------
// The flags of the tree's Makefile for a program (CFLAGS, UCFLAGS, ULDFLAGS).
const UCC = ['--target=wasm32-unknown-unknown', '-O2', '-ffreestanding', '-nostdlib', '-fvisibility=hidden', '-Wall', '-Wextra', '-Wno-unused-parameter'];
const ULD = ['-Wl,--entry=_start', '-Wl,-z,stack-size=1048576', '-Wl,--stack-first', '-Wl,--fatal-warnings', '-Wl,--export=__stack_pointer'];
function buildOS() {
  log(`sysparity: building ${tree} into ${bname}`);
  must(sh('make', ['-C', tree, `B=${bname}`, 'PROGS=init true', '-j8'], { env: { ...process.env, MAKEFLAGS: '' } }), `make in ${tree}`);
  const out = path.join(bdir, 'root/bin/sysparity');
  const libc = path.join(bdir, 'libc.a');
  const inc = ['-I', path.join(tree, 'libc/include')];
  let r = sh('clang', [...UCC, ...inc, ...ULD, '-o', out, path.join(bdir, 'obj/crt0_2.o'), ...sources(), libc]);
  if (r.status !== 0) r = sh('clang', [...UCC, ...inc, ...ULD, '-o', out, path.join(bdir, 'obj/crt0_3.o'), ...sources(), libc]);
  must(r, 'compiling bin/sysparity for UC.OS against ' + tree);
  fs.chmodSync(out, 0o755);
  // rebuild the image the way the tree's Makefile does, now with /bin/sysparity in it
  const tar = path.join(bdir, 'initrd.tar');
  must(sh('tar', ['--format=ustar', '--owner=root:0', '--group=root:0', '--exclude=./home/user', '-C', path.join(bdir, 'root'), '-cf', tar, '.']), 'tar');
  must(sh('tar', ['--format=ustar', '--owner=user:1000', '--group=user:1000', '-C', path.join(bdir, 'root'), '-rf', tar, './home/user']), 'tar');
}
function runOS(argv) {
  const init = flag('as-root') ? `/bin/sysparity ${argv.join(' ')}` : `/bin/init /bin/sysparity ${argv.join(' ')}`;
  return runResumable((extra) => {
    const line = (flag('as-root') ? '' : '') + init + (extra.length ? ' ' + extra.join(' ') : '');
    const [first, ...rest] = line.split(' ');
    return sh('node', [path.join(tree, 'tools/run.mjs'), `--build=${bname}`, `--init=${first}`, `--args=${rest.join(' ')}`], { cwd: tree, timeout });
  }, argv[0] === 'test');
}

// Run until "D"; when a case never finishes (crash or hang), record it and go on after it.
function runResumable(run, isTest) {
  const lines = [], broken = {};
  let after = null;
  for (let tries = 0; tries < 200; tries++) {
    const r = run(after ? ['--after', after] : []);
    const out = (r.stdout || '').split('\n');
    let last = null, done = false;
    for (const l of out) {
      if (l.startsWith('S ')) last = l.slice(2).trim();
      else if (l.startsWith('C ')) { lines.push(l); last = null; }
      else if (l.startsWith('B\t') || l.startsWith('N ')) lines.push(l);
      else if (l.trim() === 'D') done = true;
    }
    if (done || !isTest) return { lines, broken, raw: r };
    if (!last) { broken['(start)'] = `no case ran: status ${r.status} ${r.signal || ''} ${(r.stderr || '').slice(-400)}`; return { lines, broken, raw: r }; }
    broken[last] = r.error?.code === 'ETIMEDOUT' || r.signal === 'SIGTERM' ? 'hang' : 'crash';
    after = last;
  }
  return { lines, broken };
}

// ---------- comparison ----------
function parseCases(lines) {
  const m = new Map();
  for (const l of lines) {
    if (!l.startsWith('C ')) continue;
    const [, call, name, ...facts] = l.trim().split(/ +/);
    const f = {};
    for (const x of facts) { const i = x.indexOf('='); if (i > 0) f[x.slice(0, i)] = x.slice(i + 1); }
    m.set(`${call}/${name}`, { call, name, facts: f });
  }
  return m;
}
function compare(ref, os, broken) {
  const calls = new Map();
  for (const [id, c] of ref) {
    if (only && !only.split(',').includes(c.call)) continue;
    if (!calls.has(c.call)) calls.set(c.call, { call: c.call, cases: [] });
    const o = os.get(id);
    const rec = { id, diffs: [] };
    if (!o) rec.state = broken[id] || 'not run';
    else {
      for (const k of new Set([...Object.keys(c.facts), ...Object.keys(o.facts)]))
        if (c.facts[k] !== o.facts[k]) rec.diffs.push({ key: k, linux: c.facts[k] ?? '(none)', ucos: o.facts[k] ?? '(none)' });
      // missing: the case's first fact (its main call) is ENOSYS in UC.OS and not in Linux
      const k0 = Object.keys(c.facts)[0];
      rec.state = !rec.diffs.length ? 'pass' : k0 && o.facts[k0] === 'ENOSYS' && c.facts[k0] !== 'ENOSYS' ? 'missing' : 'fail';
    }
    calls.get(c.call).cases.push(rec);
  }
  for (const c of calls.values()) {
    const st = c.cases.map((x) => x.state);
    c.passed = st.filter((s) => s === 'pass').length;
    c.verdict = st.every((s) => s === 'pass') ? 'pass' : st.every((s) => s === 'missing') ? 'missing'
      : st.includes('crash') ? 'crash' : st.includes('hang') ? 'hang' : 'fail';
  }
  return [...calls.values()];
}

function readReference() {
  if (flag('native')) { buildNative(); return { header: 'native now', lines: runNative(['test']).lines }; }
  if (!fs.existsSync(refFile)) { log('sysparity: no reference.txt yet: run `node tools/sysparity/run.mjs regen` on a Linux machine'); process.exit(1); }
  const text = fs.readFileSync(refFile, 'utf8').split('\n');
  return { header: text[0], lines: text };
}

function printTable(res, header) {
  const w = Math.max(10, ...res.map((c) => c.call.length)) + 2;
  const count = (v) => res.filter((c) => c.verdict === v).length;
  console.log(`sysparity: ${tree}\nreference: ${header}\n`);
  console.log('call'.padEnd(w) + 'verdict'.padEnd(10) + 'cases'.padEnd(8) + 'first difference (linux -> ucos)');
  for (const c of res) {
    const bad = c.cases.find((x) => x.state !== 'pass');
    let note = '';
    if (bad) note = bad.diffs.length ? `${bad.id}: ${bad.diffs[0].key} ${bad.diffs[0].linux} -> ${bad.diffs[0].ucos}` + (bad.diffs.length > 1 ? ` (+${bad.diffs.length - 1})` : '') : `${bad.id}: ${bad.state}`;
    console.log(c.call.padEnd(w) + c.verdict.padEnd(10) + `${c.passed}/${c.cases.length}`.padEnd(8) + note);
    if (flag('verbose')) for (const x of c.cases) for (const d of x.diffs) console.log(' '.repeat(w) + `  ${x.id}: ${d.key} ${d.linux} -> ${d.ucos}`);
  }
  console.log(`\n${res.length} calls: ${count('pass')} pass, ${count('fail')} fail, ${count('missing')} missing, ${count('crash')} crash, ${count('hang')} hang`);
}

function doTest() {
  const ref = readReference();
  buildOS();
  const os = runOS(['test', ...(only ? ['--only', only] : [])]);
  const res = compare(parseCases(ref.lines), parseCases(os.lines), os.broken);
  const outDir = path.join(bdir, 'sysparity');
  fs.mkdirSync(outDir, { recursive: true });
  const file = path.join(outDir, `test-${stamp}.json`);
  fs.writeFileSync(file, JSON.stringify({ tree, reference: ref.header, when: stamp, broken: os.broken, calls: res }, null, 1));
  fs.writeFileSync(path.join(outDir, `test-${stamp}.ucos.txt`), os.lines.join('\n') + '\n');
  if (flag('json')) console.log(JSON.stringify(res, null, 1)); else printTable(res, ref.header);
  log(`sysparity: results in ${file}`);
  return res;
}

function parseBench(lines) {
  const m = new Map();
  for (const l of lines) {
    if (!l.startsWith('B\t')) continue;
    const [, call, label, status, best, first, avg, batch, batches] = l.split('\t');
    m.set(`${call}\t${label}`, { call, label, status, best: +best, first: +first, avg: +avg, batch: +batch, batches: +batches });
  }
  return m;
}
function doBench() {
  const res = doTest();
  const pass = res.filter((c) => c.verdict === 'pass').map((c) => c.call);
  if (!pass.length) { console.log('\nsysparity bench: no call passed, nothing to time'); return; }
  const ms = opt('ms', '300');
  const argv = ['bench', '--only', pass.join(','), '--ms', ms];
  log(`sysparity: timing ${pass.length} calls inside UC.OS`);
  const os = parseBench(runOS(argv).lines);
  log('sysparity: timing them natively');
  buildNative();
  const nat = parseBench(runNative(argv).lines);
  const rows = [...os.values()];
  const failedCalls = res.filter((c) => c.verdict !== 'pass').map((c) => c.call);
  const w = Math.max(20, ...rows.map((r) => r.label.length)) + 2;
  const f = (v) => !(v > 0) ? 'n/a' : v < 10 ? v.toFixed(2) : v < 100 ? v.toFixed(1) : v.toFixed(0);
  console.log('\nsysparity bench (ns per call; best batch, cold first batch; process CPU clock)\n');
  console.log('call'.padEnd(w) + 'ucos'.padStart(10) + 'first'.padStart(10) + 'linux'.padStart(10) + 'ucos/linux'.padStart(12));
  for (const r of rows) {
    const n = nat.get(`${r.call}\t${r.label}`);
    if (r.status !== 'ok') { console.log(r.label.padEnd(w) + r.status.padStart(10)); continue; }
    const ratio = n && n.status === 'ok' && n.best > 0 ? (r.best / n.best).toFixed(2) + 'x' : '';
    console.log(r.label.padEnd(w) + f(r.best).padStart(10) + f(r.first).padStart(10) + (n && n.status === 'ok' ? f(n.best) : '-').padStart(10) + ratio.padStart(12));
  }
  console.log(`\nnot timed (did not pass the tester): ${failedCalls.join(', ') || 'none'}`);
  console.log('linux: this machine, natively, same source; ucos under Node. Load average: ' + fs.readFileSync('/proc/loadavg', 'utf8').split(' ').slice(0, 3).join(' '));
  const file = path.join(bdir, 'sysparity', `bench-${stamp}.json`);
  fs.writeFileSync(file, JSON.stringify({ tree, when: stamp, ms: +ms, ucos: rows, linux: [...nat.values()], loadavg: fs.readFileSync('/proc/loadavg', 'utf8').trim() }, null, 1));
  log(`sysparity: bench results in ${file}`);
}

function doRegen() {
  buildNative();
  const r = runNative(['test']);
  const u = sh('uname', ['-srm']).stdout.trim();
  if (Object.keys(r.broken).length) { log('sysparity: the native run did not finish: ' + JSON.stringify(r.broken)); process.exit(1); }
  fs.writeFileSync(refFile, `# linux ${u}, uid ${process.getuid()}, ${stamp}\n` + r.lines.filter((l) => l.startsWith('C ')).join('\n') + '\n');
  log(`sysparity: wrote ${refFile} (${r.lines.filter((l) => l.startsWith('C ')).length} cases)`);
}

if (mode === 'regen') doRegen();
else if (mode === 'test') doTest();
else if (mode === 'bench') doBench();
else { log('usage: node tools/sysparity/run.mjs test|bench|regen [options]'); process.exit(2); }
