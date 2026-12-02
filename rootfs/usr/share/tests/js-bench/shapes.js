// SPDX-License-Identifier: GPL-2.0-or-later
function empty() { for (var i = 0; i < 10000000; i++) {} }
function add() { var s = 0; for (var i = 0; i < 10000000; i++) s += i; return s; }
function nops() { var s = 0, i = 0; while (i < 10000000) { i++; } }
function cmpconst() { var n = 10000000, i = 0; while (i < n) i++; }
var fns = { empty, add, nops, cmpconst };
for (var k in fns) {
  var best = Infinity;
  for (var r = 0; r < 3; r++) { var t0 = performance.now(); fns[k](); var d = performance.now() - t0; if (d < best) best = d; }
  console.log(k, best.toFixed(1));
}
