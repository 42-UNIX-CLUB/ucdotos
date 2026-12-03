// node gt.mjs [test|create|pingpong|mem|lock] [n]
import fs from 'node:fs';
import { gtRun } from './gt-core.mjs';
const what = process.argv[2] || 'test', N = +(process.argv[3] || 1000);
const bytes = fs.readFileSync(new URL('gt.wasm', import.meta.url));
if (what === 'mem') {
  global.gc && gc(); const r0 = process.memoryUsage().rss;
  gtRun(bytes, what, N, console.log, { parked() { setTimeout(() => { global.gc && gc(); const r1 = process.memoryUsage().rss; console.log(`rss delta ${((r1 - r0) / 1048576).toFixed(1)} MiB for ${N} parked threads = ${((r1 - r0) / N / 1024).toFixed(1)} KiB each`); process.exit(0); }, 500); } });
} else await gtRun(bytes, what, N, console.log);
