// SPDX-License-Identifier: GPL-2.0-or-later
// Micro benchmarks for libjs. Run: js /usr/share/tests/js-bench/bench.js [rounds]
// Each benchmark runs several rounds; the first (cold) and the best round are printed.
var rounds = (typeof scriptArgs !== "undefined" && scriptArgs.length) ? Number(scriptArgs[0]) : 5;

function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

var benches = {
  "fib(25)": function () { return fib(25); },
  "loop 10M additions": function () {
    var s = 0;
    for (var i = 0; i < 10000000; i++) s += i;
    return s;
  },
  "string building 100k": function () {
    var s = "";
    for (var i = 0; i < 100000; i++) s += "ab" + (i % 10);
    return s.length;
  },
  "sort 100k numbers": function () {
    var a = [];
    var x = 12345;
    for (var i = 0; i < 100000; i++) { x = (x * 1103515245 + 12345) % 2147483648; a.push(x); }
    a.sort(function (p, q) { return p - q; });
    return a[0] <= a[1] ? a.length : -1;
  },
  "property access 10M": function () {
    var o = { x: 1, y: 2, z: 3 };
    var s = 0;
    for (var i = 0; i < 10000000; i++) s += o.x + o.y + o.z;
    return s;
  },
  "method calls 1M": function () {
    function P(x) { this.x = x; }
    P.prototype.get = function () { return this.x; };
    var p = new P(3), s = 0;
    for (var i = 0; i < 1000000; i++) s += p.get();
    return s;
  },
  "array index 10M": function () {
    var a = [];
    for (var i = 0; i < 1000; i++) a.push(i);
    var s = 0;
    for (var k = 0; k < 10000; k++) for (var j = 0; j < 1000; j++) s += a[j];
    return s;
  },
  "objects 1M": function () {
    var last;
    for (var i = 0; i < 1000000; i++) last = { a: i, b: i + 1 };
    return last.b;
  },
  "closures 1M": function () {
    var s = 0;
    for (var i = 0; i < 1000000; i++) { var f = function () { return i; }; s += f(); }
    return s;
  },
};

var names = Object.keys(benches);
for (var n = 0; n < names.length; n++) {
  var name = names[n], fn = benches[name], first = 0, best = Infinity, result;
  for (var r = 0; r < rounds; r++) {
    var t0 = performance.now();
    result = fn();
    var dt = performance.now() - t0;
    if (r === 0) first = dt;
    if (dt < best) best = dt;
  }
  console.log(name + ": best " + best.toFixed(1) + " ms, first " + first.toFixed(1) + " ms (result " + result + ")");
}
