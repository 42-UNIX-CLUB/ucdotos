// SPDX-License-Identifier: GPL-2.0-or-later
// Classes.
class Animal {
  constructor(name) { this.name = name; }
  speak() { return this.name + " makes a sound"; }
  get upper() { return this.name.toUpperCase(); }
  set nick(v) { this._nick = v; }
  static create(n) { return new this(n); }
  static get kind() { return "animal"; }
}
class Dog extends Animal {
  constructor(name) { super(name); this.legs = 4; }
  speak() { return super.speak() + " (woof)"; }
  get upper() { return "DOG " + super.upper; }
  static create(n) { return super.create(n + "!"); }
}
var d = new Dog("rex");
eq("method", d.speak(), "rex makes a sound (woof)");
eq("getter super", d.upper, "DOG REX");
d.nick = "r";
eq("inherited setter", d._nick, "r");
eq("static inherited", Dog.create("a").name, "a!");
eq("static this", Dog.create("b") instanceof Dog, true);
eq("static getter", Dog.kind, "animal");
eq("instanceof", d instanceof Animal, true);
eq("constructor", d.constructor, Dog);
eq("proto chain", Object.getPrototypeOf(Dog.prototype) === Animal.prototype, true);
eq("ctor proto", Object.getPrototypeOf(Dog) === Animal, true);
eq("name", Dog.name, "Dog");
eq("typeof", typeof Dog, "function");
throws("call without new", () => Dog("x"), TypeError);
eq("methods not enumerable", Object.keys(Animal.prototype), []);
class Empty {}
eq("default ctor", new Empty() instanceof Empty, true);
class Derived extends Animal {}
eq("default derived ctor", new Derived("z").name, "z");
class Fields {
  x = 1;
  y = this.x + 1;
  static s = "st";
  ["comp" + "uted"] = 3;
  arrow = () => this.x;
}
var f = new Fields();
eq("field", f.x, 1);
eq("field uses this", f.y, 2);
eq("static field", Fields.s, "st");
eq("computed field", f.computed, 3);
eq("arrow field this", f.arrow.call(null), 1);
class FieldsDerived extends Fields {
  z = 10;
  constructor() { super(); this.w = this.z + this.x; }
}
eq("derived fields", new FieldsDerived().w, 11);
class Priv {
  #secret = 42;
  #m() { return this.#secret + 1; }
  get value() { return this.#m(); }
  static #count = 0;
  static inc() { return ++Priv.#count; }
  has(o) { return #secret in o; }
}
eq("private field", new Priv().value, 43);
eq("private static", (Priv.inc(), Priv.inc()), 2);
eq("private in", new Priv().has(new Priv()), true);
eq("private in other", new Priv().has({}), false);
eq("private not visible", Object.keys(new Priv()), []);
class StaticBlock {
  static v;
  static { this.v = "init"; }
}
eq("static block", StaticBlock.v, "init");
throws("this before super", () => { class B extends Animal { constructor() { this.x = 1; super(); } } new B(); }, ReferenceError);
throws("no super call", () => { class B extends Animal { constructor() { } } new B(); }, ReferenceError);
class ExtNull extends null { constructor() { return Object.create(ExtNull.prototype); } }
eq("extends null", Object.getPrototypeOf(ExtNull.prototype), null);
class MyErr extends Error {
  constructor(m) { super(m); this.name = "MyErr"; }
}
var me = new MyErr("bad");
eq("extends Error message", me.message, "bad");
eq("extends Error instanceof", me instanceof Error, true);
eq("extends Error instanceof own", me instanceof MyErr, true);
eq("extends Error toString", String(me), "MyErr: bad");
class MyArr extends Array {
  sum() { return this.reduce((a, b) => a + b, 0); }
}
var ma = new MyArr();
ma.push(1, 2, 3);
eq("extends Array", ma.sum(), 6);
eq("extends Array length", ma.length, 3);
eq("extends Array isArray", Array.isArray(ma), true);
class MyMap extends Map { getOr(k, d) { return this.has(k) ? this.get(k) : d; } }
var mm = new MyMap([["a", 1]]);
eq("extends Map", mm.getOr("a", 0) + mm.getOr("b", 5), 6);
var Expr = class Named { who() { return Named.name; } };
eq("class expression name", new Expr().who(), "Named");
var Anon = class {};
eq("anonymous class name", Anon.name, "Anon");
class Acc {
  static #n = 0;
  get [Symbol.toStringTag]() { return "Acc"; }
  [Symbol.iterator]() { let i = 0; return { next: () => ({ value: i, done: i++ >= 2 }) }; }
}
eq("computed symbol method", [...new Acc()], [0, 1]);
eq("symbol getter", Object.prototype.toString.call(new Acc()), "[object Acc]");
class GenMethod { *gen() { yield 1; yield 2; } async am() { return 5; } }
eq("generator method", [...new GenMethod().gen()], [1, 2]);
class SuperProp {
  m() { return "base"; }
}
class SubProp extends SuperProp {
  m() { const f = () => super.m(); return f() + "-sub"; }
}
eq("super in arrow", new SubProp().m(), "base-sub");
var objWithSuper = { __proto__: { greet() { return "hi"; } }, greet() { return super.greet() + "!"; } };
eq("super in object literal", objWithSuper.greet(), "hi!");
class Counter {
  static count = 0;
  constructor() { Counter.count++; }
}
new Counter(); new Counter();
eq("static counter", Counter.count, 2);
class A3 { constructor() { this.v = new.target.name; } }
class B3 extends A3 {}
eq("new.target in super", new B3().v, "B3");
class Getters { get a() { return 1; } set a(v) { this._a = v; } }
var g = new Getters();
g.a = 5;
eq("getter setter pair", [g.a, g._a], [1, 5]);
eq("class toString", String(class X { m() {} }).startsWith("class X"), true);
