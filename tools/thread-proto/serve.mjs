// Prototype runner for the browser half: static server (port 8701 with the cross-origin
// isolation headers, 8702 without, 8703 a second origin), headless Chromium, results
// printed here. node serve.mjs TEST [query] [--nocoi] [--coep=credentialless]
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { spawn } from 'node:child_process';
const dir = path.dirname(new URL(import.meta.url).pathname);
const test = process.argv[2] || 'gt', query = process.argv[3] || '';
const coep = (process.argv.find((a) => a.startsWith('--coep=')) || '--coep=require-corp').slice(7);
const nocoi = process.argv.includes('--nocoi');
const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'ucos-tproto-'));
const types = { '.html': 'text/html', '.mjs': 'text/javascript', '.js': 'text/javascript', '.wasm': 'application/wasm' };
function pss() { // total PSS, in KiB, of every process descending from the browser we started
  const parent = new Map();
  for (const p of fs.readdirSync('/proc')) {
    if (!/^\d+$/.test(p)) continue;
    try { parent.set(+p, +fs.readFileSync(`/proc/${p}/stat`, 'latin1').replace(/^.*\) /, '').split(' ')[1]); } catch { }
  }
  const mine = (p) => { for (let q = p, n = 0; q > 1 && n < 64; q = parent.get(q), n++) if (q === chrome.pid) return true; return false; };
  let kb = 0;
  for (const p of parent.keys()) {
    if (!mine(p)) continue;
    try { const m = fs.readFileSync(`/proc/${p}/smaps_rollup`, 'latin1').match(/^Pss:\s+(\d+)/m); if (m) kb += +m[1]; } catch { }
  }
  return kb;
}
function handler(coi) {
  return (req, res) => {
    const u = new URL(req.url, 'http://x');
    if (coi) { res.setHeader('Cross-Origin-Opener-Policy', 'same-origin'); res.setHeader('Cross-Origin-Embedder-Policy', coep); }
    if (u.pathname === '/result') { let b = ''; req.on('data', (d) => b += d); req.on('end', () => { console.log(b); res.end('ok'); }); return; }
    if (u.pathname === '/done') { res.end('ok'); finish(0); return; }
    if (u.pathname === '/pss') { res.end(String(pss())); return; }
    const f = path.join(dir, path.normalize(u.pathname));
    if (!f.startsWith(dir) || !fs.existsSync(f)) { res.statusCode = 404; res.end(); return; }
    res.setHeader('Content-Type', types[path.extname(f)] || 'application/octet-stream');
    res.end(fs.readFileSync(f));
  };
}
const other = (req, res) => { // a second origin, like a site the router fetches
  const u = new URL(req.url, 'http://x');
  if (u.pathname === '/cors') res.setHeader('Access-Control-Allow-Origin', '*');
  if (u.pathname === '/corp') res.setHeader('Cross-Origin-Resource-Policy', 'cross-origin');
  res.setHeader('Content-Type', 'text/plain'); res.end('hello from 8703 ' + u.pathname);
};
const servers = [http.createServer(handler(true)).listen(8701), http.createServer(handler(false)).listen(8702), http.createServer(other).listen(8703)];
const port = nocoi ? 8702 : 8701;
const url = `http://localhost:${port}/proto.html?t=${test}&${query}`;
const chrome = process.argv.includes('--firefox')
  ? spawn('firefox', ['--headless', '--no-remote', '--profile', profile, url], { stdio: ['ignore', 'ignore', 'pipe'] })
  : spawn(process.env.CHROMIUM || 'chromium', ['--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
    `--user-data-dir=${profile}`, '--js-flags=--expose-gc', url], { stdio: ['ignore', 'ignore', 'pipe'] });
let err = ''; chrome.stderr.on('data', (d) => { err += d; });
const timer = setTimeout(() => { console.log('timeout; chromium stderr tail:\n' + err.slice(-2000)); finish(1); }, 240000);
function finish(code) { clearTimeout(timer); chrome.kill(); servers.forEach((s) => s.close()); setTimeout(() => process.exit(code), 300); }
