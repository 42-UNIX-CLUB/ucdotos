// SPDX-License-Identifier: GPL-2.0-or-later
// Functions, closures, this, arguments.
function add(a, b) { return a + b; }
eq("call", add(2, 3), 5);
eq("missing arg", add(2), NaN);
eq("extra args", add(1, 2, 3), 3);
eq("length", add.length, 2);
eq("name", add.name, "add");
var anon = function () {};
eq("inferred name", anon.name, "anon");
var arrow = () => 1;
eq("arrow name", arrow.name, "arrow");
eq("method name", ({ m() {} }).m.name, "m");
function counter() { var c = 0; return function () { return ++c; }; }
var c1 = counter(), c2 = counter();
c1(); c1();
eq("closure", c1(), 3);
eq("closure separate", c2(), 1);
function defaults(a, b = a * 2, c = b + 1) { return [a, b, c]; }
eq("defaults", defaults(1), [1, 2, 3]);
eq("defaults override", defaults(1, 5), [1, 5, 6]);
eq("default undefined", defaults(1, undefined, 0), [1, 2, 0]);
eq("defaults length", defaults.length, 1);
function rest(a, ...r) { return r; }
eq("rest", rest(1, 2, 3), [2, 3]);
eq("rest empty", rest(1), []);
eq("rest length", rest.length, 1);
function args() { return arguments.length + ":" + Array.prototype.slice.call(arguments).join(); }
eq("arguments", args(1, 2, 3), "3:1,2,3");
eq("arguments index", (function () { return arguments[1]; })(5, 6), 6);
eq("arguments in arrow", (function () { return (() => arguments[0])(); })(9), 9);
eq("arguments iterable", (function () { return [...arguments]; })(1, 2), [1, 2]);
eq("spread call", Math.max(...[1, 5, 3]), 5);
eq("spread mixed", add(...[1], 2), 3);
eq("spread string", Math.max(..."123"), 3);
var obj = { v: 10, get() { return this.v; }, arrowThis() { return (() => this.v)(); } };
eq("method this", obj.get(), 10);
eq("arrow this", obj.arrowThis(), 10);
var unbound = obj.get;
eq("lost this sloppy", unbound.call({ v: 3 }), 3);
eq("call", add.call(null, 1, 2), 3);
eq("apply", add.apply(null, [3, 4]), 7);
var bound = add.bind(null, 10);
eq("bind", bound(5), 15);
eq("bind length", bound.length, 1);
eq("bind name", bound.name, "bound add");
function Ctor(x) { this.x = x; }
var BoundCtor = Ctor.bind(null, 7);
eq("new bound", new BoundCtor().x, 7);
eq("bound instanceof", new BoundCtor() instanceof Ctor, true);
function fact(n) { return n <= 1 ? 1 : n * fact(n - 1); }
eq("recursion", fact(10), 3628800);
var fe = function self(n) { return n ? self(n - 1) + 1 : 0; };
eq("named function expression", fe(5), 5);
eq("hoisting", hoisted(), "h");
function hoisted() { return "h"; }
eq("iife", (function () { return 1; })(), 1);
eq("arrow iife", (() => 2)(), 2);
eq("arrow object", (() => ({ a: 1 }))().a, 1);
eq("arrow params", ((a, b) => a * b)(3, 4), 12);
eq("arrow destructure", (({ a }, [b]) => a + b)({ a: 1 }, [2]), 3);
eq("arrow default", ((a = 5) => a)(), 5);
eq("arrow rest", ((...a) => a.length)(1, 2, 3), 3);
eq("toString", add.toString(), "function add(a, b) { return a + b; }");
eq("arrow toString", arrow.toString(), "() => 1");
eq("native toString", Math.max.toString(), "function max() { [native code] }");
function deep(n) { return n === 0 ? 0 : 1 + deep(n - 1); }
eq("deep recursion 5000", deep(5000), 5000);
throws("stack overflow", function inf() { return inf() + 1; }, RangeError);
eq("new.target", (function () { return new.target; })(), undefined);
function NT() { this.t = new.target === NT; }
eq("new.target in new", new NT().t, true);
function RetObj() { this.a = 1; return { b: 2 }; }
eq("constructor returns object", new RetObj().b, 2);
function RetPrim() { this.a = 1; return 5; }
eq("constructor returns primitive", new RetPrim().a, 1);
eq("prototype", typeof add.prototype, "object");
eq("prototype constructor", add.prototype.constructor, add);
eq("arrow no prototype", arrow.prototype, undefined);
throws("arrow not constructor", () => new arrow(), TypeError);
throws("call non-function", () => { var x = 1; x(); }, TypeError);
var nf = null;
try { nf.call(); } catch (e) { eq("error message", e.message, "Cannot read properties of null (reading 'call')"); }
try { var u = {}; u.notThere(); } catch (e) { eq("not a function message", e.message, "u.notThere is not a function"); }
var fnCtor = new Function("a", "b", "return a * b");
eq("Function ctor", fnCtor(3, 4), 12);
eq("closures in loop var", (function () { var fs = []; for (var i = 0; i < 3; i++) fs.push(() => i); return fs.map((f) => f()); })(), [3, 3, 3]);
eq("closures in loop let", (function () { var fs = []; for (let i = 0; i < 3; i++) fs.push(() => i); return fs.map((f) => f()); })(), [0, 1, 2]);
eq("closure over param", (function (p) { return () => p; })(8)(), 8);
eq("nested closures", (function () { var a = 1; return function () { var b = 2; return function () { return a + b; }; }; })()()(), 3);
eq("closure mutation", (function () { var x = 1; var set = (v) => { x = v; }; set(5); return x; })(), 5);
var calls = 0;
var memo = (function () { var cache = {}; return function (n) { if (n in cache) return cache[n]; calls++; return (cache[n] = n * n); }; })();
memo(4); memo(4);
eq("memo", calls, 1);
eq("callee via arguments length", (function (a, b, c) { return arguments.length; })(), 0);
eq("sloppy this global", (function () { return this; })() === globalThis, true);
eq("strict this undefined", (function () { "use strict"; return this; })(), undefined);
eq("getter on function", Object.getOwnPropertyDescriptor(add, "name").writable, false);
