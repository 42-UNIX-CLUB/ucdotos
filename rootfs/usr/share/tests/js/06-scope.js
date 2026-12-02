// SPDX-License-Identifier: GPL-2.0-or-later
// var, let, const, block scope, TDZ.
var gv = 1;
eq("global var on globalThis", globalThis.gv, 1);
let gl = 2;
eq("global let not on globalThis", globalThis.gl, undefined);
eq("global let visible", gl, 2);
{
  let blockLet = 3;
  var blockVar = 4;
  eq("block let inside", blockLet, 3);
}
eq("block var outside", blockVar, 4);
eq("block let outside", typeof blockLet, "undefined");
let shadow = "outer";
{
  let shadow = "inner";
  eq("shadow inner", shadow, "inner");
}
eq("shadow outer", shadow, "outer");
throws("TDZ", () => { tdz; let tdz = 1; }, ReferenceError);
throws("TDZ in init", () => { let x = x + 1; }, ReferenceError);
throws("TDZ closure", () => { const f = () => later; f(); let later = 1; }, ReferenceError);
throws("TDZ typeof", () => { typeof tz2; let tz2; }, ReferenceError);
throws("const assign", () => { const c = 1; c = 2; }, TypeError);
throws("const compound", () => { const c = 1; c += 1; }, TypeError);
throws("const increment", () => { const c = 1; c++; }, TypeError);
const obj = { a: 1 };
obj.a = 2;
eq("const object mutable", obj.a, 2);
eq("var hoisting", (function () { var r = typeof h; var h = 1; return r; })(), "undefined");
eq("var redeclare", (function () { var a = 1; var a; return a; })(), 1);
eq("function in block", (function () { { function inner() { return 5; } return inner(); } })(), 5);
eq("let in loop body fresh", (function () { var fs = []; for (var i = 0; i < 3; i++) { let j = i; fs.push(() => j); } return fs.map((f) => f()).join(); })(), "0,1,2");
eq("for-of let fresh", (function () { var fs = []; for (let x of [1, 2, 3]) fs.push(() => x); return fs.map((f) => f()).join(); })(), "1,2,3");
eq("for-in let fresh", (function () { var fs = []; for (let k in { a: 1, b: 1 }) fs.push(() => k); return fs.map((f) => f()).join(); })(), "a,b");
eq("catch scope", (function () { var e = "outer"; try { throw "inner"; } catch (e) { } return e; })(), "outer");
eq("catch binding", (function () { try { throw 1; } catch (e) { return e; } })(), 1);
eq("catch no binding", (function () { try { throw 1; } catch { return "ok"; } })(), "ok");
eq("closure sees later assignment", (function () { var f = () => v; var v = 7; return f(); })(), 7);
eq("switch scope", (function () { switch (1) { case 1: let a = 5; return a; } })(), 5);
eq("nested functions share", (function () { let n = 0; function inc() { n++; } inc(); inc(); return n; })(), 2);
eq("arrow in loop with closure", (function () { let total = 0; for (let i = 0; i < 4; i++) { const add = () => { total += i; }; add(); } return total; })(), 6);
eq("let update visible to closure", (function () { let x = 1; const g = () => x; x = 2; return g(); })(), 2);
undeclaredAssign = 42;
eq("sloppy implicit global", globalThis.undeclaredAssign, 42);
throws("strict implicit global", () => { "use strict"; (function () { "use strict"; strictUndeclared = 1; })(); }, ReferenceError);
throws("undefined variable", () => notDefinedVariable, ReferenceError);
try { notDefinedVariable2; } catch (e) { eq("not defined message", e.message, "notDefinedVariable2 is not defined"); }
var gfx = function () { return typeof gfx; };
eq("var function self", gfx(), "function");
eq("eval global", eval("1 + 2"), 3);
eval("var fromEval = 5;");
eq("eval defines global", fromEval, 5);
eq("class binding", (function () { class K {} return typeof K; })(), "function");
throws("class TDZ", () => { new K2(); class K2 {} }, ReferenceError);
eq("let at top of function", (function () { let a = 1; { let a = 2; } return a; })(), 1);
eq("deeply nested capture", (function () { let a = 1; return (function () { return (function () { return (function () { return a; })(); })(); })(); })(), 1);
