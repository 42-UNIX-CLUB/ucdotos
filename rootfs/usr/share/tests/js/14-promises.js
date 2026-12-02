// SPDX-License-Identifier: GPL-2.0-or-later
// Promises, microtask order, async/await.
var log = [];
Promise.resolve().then(() => log.push("micro1"));
queueMicrotask(() => log.push("micro2"));
log.push("sync");
asyncTest("microtask order", async () => {
  await null;
  await null;
  eq("order", log, ["sync", "micro1", "micro2"]);
});
asyncTest("then chain", () => Promise.resolve(1).then((v) => v + 1).then((v) => eq("chain value", v, 2)));
asyncTest("catch", () => Promise.reject(new Error("e")).catch((e) => eq("catch message", e.message, "e")));
asyncTest("finally", () => {
  var ran = false;
  return Promise.resolve(5).finally(() => { ran = true; }).then((v) => { eq("finally passes value", v, 5); eq("finally ran", ran, true); });
});
asyncTest("finally rejection", () => Promise.reject(1).finally(() => {}).catch((e) => eq("finally keeps reason", e, 1)));
asyncTest("executor", () => new Promise((res) => res("ok")).then((v) => eq("executor resolve", v, "ok")));
asyncTest("executor throw", () => new Promise(() => { throw "t"; }).catch((e) => eq("executor throw rejects", e, "t")));
asyncTest("resolve once", () => new Promise((res, rej) => { res(1); res(2); rej(3); }).then((v) => eq("first settle wins", v, 1)));
asyncTest("thenable", () => Promise.resolve({ then(r) { r(42); } }).then((v) => eq("thenable adopted", v, 42)));
asyncTest("resolve with promise", () => new Promise((r) => r(Promise.resolve(7))).then((v) => eq("nested promise", v, 7)));
asyncTest("all", () => Promise.all([1, Promise.resolve(2), new Promise((r) => r(3))]).then((v) => eq("all", v, [1, 2, 3])));
asyncTest("all empty", () => Promise.all([]).then((v) => eq("all empty", v, [])));
asyncTest("all reject", () => Promise.all([1, Promise.reject("no")]).catch((e) => eq("all rejects", e, "no")));
asyncTest("allSettled", () => Promise.allSettled([Promise.resolve(1), Promise.reject(2)]).then((v) => eq("allSettled", v, [{ status: "fulfilled", value: 1 }, { status: "rejected", reason: 2 }])));
asyncTest("race", () => Promise.race([new Promise(() => {}), Promise.resolve("fast")]).then((v) => eq("race", v, "fast")));
asyncTest("any", () => Promise.any([Promise.reject(1), Promise.resolve(2)]).then((v) => eq("any", v, 2)));
asyncTest("any all rejected", () => Promise.any([Promise.reject(1)]).catch((e) => eq("any aggregate", e instanceof AggregateError, true)));
async function asyncAdd(a, b) { await null; return a + b; }
asyncTest("async function", async () => eq("async result", await asyncAdd(2, 3), 5));
asyncTest("async returns promise", async () => eq("is promise", asyncAdd(1, 1) instanceof Promise, true));
async function thrower() { await null; throw new Error("async boom"); }
asyncTest("async throw", async () => {
  try { await thrower(); check("should not get here", false); }
  catch (e) { eq("async throw caught", e.message, "async boom"); }
});
asyncTest("await non-promise", async () => eq("await value", await 5, 5));
asyncTest("await rejected", async () => {
  var r;
  try { await Promise.reject("rej"); } catch (e) { r = e; }
  eq("await rejected throws", r, "rej");
});
asyncTest("async arrow", async () => { var f = async (x) => x * 2; eq("async arrow", await f(4), 8); });
asyncTest("async method", async () => { var o = { async m() { return this.v; }, v: 3 }; eq("async method this", await o.m(), 3); });
asyncTest("await in loop", async () => { var s = 0; for (var i = 0; i < 10; i++) s += await i; eq("await loop", s, 45); });
asyncTest("await order", async () => {
  var order = [];
  async function a() { order.push("a1"); await null; order.push("a2"); }
  var p = a();
  order.push("after call");
  await p;
  eq("await order", order, ["a1", "after call", "a2"]);
});
asyncTest("parallel awaits", async () => {
  var r = await Promise.all([asyncAdd(1, 2), asyncAdd(3, 4)]);
  eq("parallel", r, [3, 7]);
});
asyncTest("try finally with await", async () => {
  var steps = [];
  async function f() { try { await null; steps.push("t"); return "r"; } finally { steps.push("f"); } }
  eq("value", await f(), "r");
  eq("steps", steps, ["t", "f"]);
});
asyncTest("async generator", async () => {
  async function* ag() { yield 1; await null; yield 2; }
  var out = [];
  for await (const v of ag()) out.push(v);
  eq("for await async gen", out, [1, 2]);
});
asyncTest("for await sync iterable", async () => {
  var out = [];
  for await (const v of [Promise.resolve("a"), "b"]) out.push(v);
  eq("for await array", out, ["a", "b"]);
});
asyncTest("async generator next", async () => {
  async function* ag() { var x = yield 1; yield x * 10; }
  var g = ag();
  eq("first", (await g.next()).value, 1);
  eq("second", (await g.next(4)).value, 40);
  eq("done", (await g.next()).done, true);
});
asyncTest("async generator yields promise", async () => {
  async function* ag() { yield Promise.resolve("p"); }
  eq("unwrapped", (await ag().next()).value, "p");
});
asyncTest("then ordering", async () => {
  var o = [];
  var p = Promise.resolve();
  p.then(() => o.push(1)).then(() => o.push(3));
  p.then(() => o.push(2)).then(() => o.push(4));
  await null; await null; await null;
  eq("interleaved", o, [1, 2, 3, 4]);
});
asyncTest("promise subclass-free resolve", async () => {
  var p = Promise.resolve(1);
  eq("resolve same", Promise.resolve(p) === p, true);
});
asyncTest("deep await chain", async () => {
  async function depth(n) { return n === 0 ? 0 : 1 + await depth(n - 1); }
  eq("depth 100", await depth(100), 100);
});
asyncTest("await thenable", async () => eq("thenable await", await { then(r) { r(9); } }, 9));
