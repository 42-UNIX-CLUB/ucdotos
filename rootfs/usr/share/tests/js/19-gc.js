// SPDX-License-Identifier: GPL-2.0-or-later
// Allocation pressure: the collector must keep live values and free the rest.
var keep = [];
for (var i = 0; i < 200000; i++) {
  var o = { i: i, s: "v" + i, a: [i, i + 1] };
  if (i % 1000 === 0) keep.push(o);
}
eq("kept objects", keep.length, 200);
eq("kept intact", keep[150].s + keep[150].a[1], "v150000150001");
var strs = [];
for (var i = 0; i < 50000; i++) strs.push(("x" + i).repeat(2));
eq("strings kept", strs[49999], "x49999x49999");
function makeTree(d) { return d === 0 ? null : { l: makeTree(d - 1), r: makeTree(d - 1) }; }
function count(t) { return t ? 1 + count(t.l) + count(t.r) : 0; }
var tree = makeTree(14);
for (var k = 0; k < 5; k++) makeTree(12);
eq("tree survives", count(tree), 16383);
var m = new Map();
for (var i = 0; i < 30000; i++) m.set("key" + i, { v: i });
for (var i = 0; i < 100000; i++) ({ junk: i });
eq("map values survive", m.get("key29999").v, 29999);
var closures = [];
for (var i = 0; i < 1000; i++) closures.push(((x) => () => x)(i));
for (var i = 0; i < 100000; i++) [i, i];
eq("closures survive", closures[999](), 999);
var linked = null;
for (var i = 0; i < 100000; i++) linked = { next: linked, v: i };
var len = 0;
for (var p = linked; p; p = p.next) len++;
eq("long linked list", len, 100000);
var sorted = [];
for (var i = 0; i < 20000; i++) sorted.push({ k: (i * 7919) % 20000 });
sorted.sort((a, b) => { var t = { tmp: a.k }; return t.tmp - b.k; });
eq("sort with allocation in comparator", sorted[0].k + sorted[19999].k, 19999);
var mapped = [];
for (var i = 0; i < 5000; i++) mapped.push(i);
var res = mapped.map((x) => ({ x: x, s: String(x) })).filter((o) => o.x % 2).map((o) => o.s);
eq("map filter chain with allocation", res.length + res[0], "25001");
var json = JSON.stringify(Array.from({ length: 3000 }, (_, i) => ({ i })));
eq("json under pressure", JSON.parse(json)[2999].i, 2999);
var ropes = "";
for (var i = 0; i < 20000; i++) { ropes += "ab"; if (i % 5000 === 0) ropes.length; }
eq("rope under pressure", ropes.length, 40000);
asyncTest("promises under pressure", async () => {
  var total = 0;
  for (var i = 0; i < 2000; i++) total += await Promise.resolve({ v: 1 }).then((o) => o.v);
  eq("async total", total, 2000);
});
function* genAlloc() { for (var i = 0; i < 20000; i++) yield { i }; }
var gsum = 0;
for (const o of genAlloc()) gsum += o.i;
eq("generator objects", gsum, 199990000);
