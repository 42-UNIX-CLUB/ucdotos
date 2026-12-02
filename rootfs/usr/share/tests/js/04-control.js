// SPDX-License-Identifier: GPL-2.0-or-later
// Control flow.
var s = 0;
for (var i = 0; i < 10; i++) { if (i === 5) continue; if (i === 8) break; s += i; }
eq("for continue break", s, 0 + 1 + 2 + 3 + 4 + 6 + 7);
var w = 0, k = 0;
while (k < 5) { k++; w += k; }
eq("while", w, 15);
var d = 0;
do { d++; } while (d < 3);
eq("do while", d, 3);
var dz = 0;
do { dz++; } while (false);
eq("do once", dz, 1);
var keys = [];
for (var key in { a: 1, b: 2, c: 3 }) keys.push(key);
eq("for in", keys, ["a", "b", "c"]);
var akeys = [];
for (var ak in [7, 8]) akeys.push(ak);
eq("for in array", akeys, ["0", "1"]);
function P() { this.own = 1; }
P.prototype.inh = 2;
var pk = [];
for (var q in new P()) pk.push(q);
eq("for in proto", pk, ["own", "inh"]);
var ik = [];
for (var q2 in { 2: 1, b: 1, 1: 1, a: 1 }) ik.push(q2);
eq("for in order", ik, ["1", "2", "b", "a"]);
var none = 0;
for (var nk in null) none++;
eq("for in null", none, 0);
var vals = [];
for (const v of [1, 2, 3]) vals.push(v * 2);
eq("for of", vals, [2, 4, 6]);
var str = [];
for (const c of "ab") str.push(c);
eq("for of string", str, ["a", "b"]);
function sw(x) {
  switch (x) {
    case 1: return "one";
    case 2:
    case 3: return "two or three";
    default: return "other";
  }
}
eq("switch 1", sw(1), "one");
eq("switch fallthrough", sw(3), "two or three");
eq("switch default", sw(9), "other");
function sw2(x) {
  var r = "";
  switch (x) { case "a": r += "a"; case "b": r += "b"; break; case "c": r += "c"; }
  return r;
}
eq("switch fall", sw2("a"), "ab");
eq("switch strict", (function () { switch (1) { case "1": return "s"; default: return "d"; } })(), "d");
eq("switch default middle", (function (x) { var r = []; switch (x) { case 1: r.push(1); default: r.push("d"); case 2: r.push(2); } return r.join(); })(5), "d,2");
var lab = [];
outer: for (var a = 0; a < 3; a++) {
  for (var b = 0; b < 3; b++) {
    if (b === 1) continue outer;
    if (a === 2) break outer;
    lab.push(a + "" + b);
  }
}
eq("labels", lab, ["00", "10"]);
var blk = 0;
block: { blk = 1; break block; blk = 2; }
eq("labeled block", blk, 1);
var cnt = 0;
for (;;) { if (++cnt > 4) break; }
eq("infinite for", cnt, 5);
eq("if else", (function (v) { if (v) return 1; else return 2; })(0), 2);
var asi = 1
var asi2 = 2
eq("asi", asi + asi2, 3);
function retAsi() {
  return
  42;
}
eq("asi return", retAsi(), undefined);
var nested = 0;
for (let i = 0; i < 3; i++) for (let j = 0; j < 3; j++) nested++;
eq("nested let loops", nested, 9);
var big = 0;
for (var z = 0; z < 100000; z++) big += z;
eq("long loop", big, 4999950000);
var comma = 0;
for (var p1 = 0, p2 = 10; p1 < p2; p1++, p2--) comma++;
eq("comma in for", comma, 5);
