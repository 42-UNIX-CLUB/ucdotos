// SPDX-License-Identifier: GPL-2.0-or-later
// Iterators and generators.
function* count(n) { for (let i = 0; i < n; i++) yield i; }
eq("generator spread", [...count(4)], [0, 1, 2, 3]);
var g = count(2);
eq("next 1", g.next(), { value: 0, done: false });
eq("next 2", g.next(), { value: 1, done: false });
eq("next done", g.next(), { value: undefined, done: true });
eq("next after done", g.next(), { value: undefined, done: true });
function* echo() { var x = yield 1; var y = yield x * 2; return x + y; }
var e = echo();
e.next();
eq("send value", e.next(5).value, 10);
eq("return value", e.next(7), { value: 12, done: true });
function* withReturn() { try { yield 1; yield 2; } finally { cleaned = true; } }
var cleaned = false;
var wr = withReturn();
wr.next();
eq("return()", wr.return(9), { value: 9, done: true });
eq("finally on return", cleaned, true);
function* withThrow() { try { yield 1; } catch (e) { yield "caught " + e; } }
var wt = withThrow();
wt.next();
eq("throw() caught", wt.throw("x").value, "caught x");
throws("throw() uncaught", () => { var t = count(3); t.next(); t.throw(new Error("u")); }, Error);
eq("throw before start", (function () { var t = count(3); try { t.throw(1); } catch (e) { return [e, t.next().done]; } })(), [1, true]);
function* delegate() { yield 0; var r = yield* inner(); yield r; }
function* inner() { yield 1; yield 2; return "ret"; }
eq("yield*", [...delegate()], [0, 1, 2, "ret"]);
eq("yield* array", [...(function* () { yield* [1, 2]; yield* "ab"; })()], [1, 2, "a", "b"]);
function* infinite() { var i = 0; while (true) yield i++; }
var taken = [];
for (const v of infinite()) { if (v > 3) break; taken.push(v); }
eq("break out of infinite", taken, [0, 1, 2, 3]);
var closed = false;
function* closable() { try { yield 1; yield 2; } finally { closed = true; } }
for (const v of closable()) break;
eq("for-of break closes", closed, true);
var iterable = { from: 1, to: 3, [Symbol.iterator]() { var c = this.from, t = this.to; return { next: () => c <= t ? { value: c++, done: false } : { value: undefined, done: true } }; } };
eq("custom iterable", [...iterable], [1, 2, 3]);
eq("Array.from iterable", Array.from(iterable), [1, 2, 3]);
var it = [1, 2][Symbol.iterator]();
eq("array iterator", it.next().value, 1);
eq("iterator is iterable", it[Symbol.iterator]() === it, true);
eq("map iterator", [...new Map([[1, "a"]]).keys()], [1]);
eq("string iterator next", "ab"[Symbol.iterator]().next().value, "a");
eq("generator is iterator", typeof count(1)[Symbol.iterator], "function");
eq("generator toString tag", Object.prototype.toString.call(count(1)), "[object Generator]");
function* genThis() { yield this.v; }
eq("generator this", genThis.call({ v: 3 }).next().value, 3);
function* genArgs() { yield arguments.length; }
eq("generator arguments", genArgs(1, 2, 3).next().value, 3);
var obj = { *[Symbol.iterator]() { yield* [7, 8]; } };
eq("generator method iterable", [...obj], [7, 8]);
function* fib() { var a = 0, b = 1; for (;;) { yield a; [a, b] = [b, a + b]; } }
var fs = [];
for (const v of fib()) { if (fs.length >= 10) break; fs.push(v); }
eq("fibonacci generator", fs, [0, 1, 1, 2, 3, 5, 8, 13, 21, 34]);
function* nestedTry() { try { try { yield 1; } finally { yield 2; } } finally { yield 3; } }
eq("nested finally yields", [...nestedTry()], [1, 2, 3]);
var running = function* () { yield running2.next(); };
var running2 = running();
throws("generator already running", () => running2.next(), TypeError);
var ent = [];
for (const [i, v] of ["x", "y"].entries()) ent.push(i + v);
eq("entries destructure", ent, ["0x", "1y"]);
function* argsGen(a, b = 2) { yield a + b; }
eq("generator defaults", argsGen(1).next().value, 3);
eq("generator return in loop", (function () { function* g() { for (var i = 0; ; i++) { if (i == 2) return "r"; yield i; } } return [...g()]; })(), [0, 1]);
var lazyCount = 0;
function* lazy() { lazyCount++; yield 1; }
var lz = lazy();
eq("generator body lazy", lazyCount, 0);
lz.next();
eq("generator body runs on next", lazyCount, 1);
