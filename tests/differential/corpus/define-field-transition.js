var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
class A { a = 1; b = "s"; c = null; d; }
class B extends A { e = 5; a = 9; }
function keys(o) { return Reflect.ownKeys(o).join(",") + "=" + Reflect.ownKeys(o).map(function (k) { return String(o[k]); }).join(","); }
for (var i = 0; i < 50; i++) { new A(); new B(); }
t(() => keys(new A())); t(() => keys(new B()));
// field named like an accessor / readonly property on the prototype: a definition shadows, a store would not
class P { set x(v) { out.push("setter"); } get x() { return "proto"; } }
class Q extends P { x = 3; }
for (var i = 0; i < 50; i++) new Q();
t(() => new Q().x); t(() => Object.getOwnPropertyDescriptor(new Q(), "x").writable);
var ro = {}; Object.defineProperty(ro, "y", {value: 1, writable: false}); class R2 { y = 2; } 
R2.prototype.__proto__ = ro; for (var i = 0; i < 50; i++) new R2(); t(() => new R2().y);
// the prototype gains a setter after the transition was cached
class S { z = 1; } for (var i = 0; i < 50; i++) new S();
Object.defineProperty(S.prototype, "z", {set(v) { out.push("late-setter"); }, configurable: true});
t(() => new S().z);
// non-extensible and frozen receivers through super return
class Base { constructor() { return Object.preventExtensions({}); } } class D1 extends Base { f = 1; }
t(() => new D1()); t(() => Object.keys(Object.freeze(new (class { g = 1; })())).join());
class Base2 { constructor() { return Object.freeze({}); } } class D2 extends Base2 { f = 1; } t(() => new D2());
// Proxy receiver: defineProperty trap, in order
var log = []; class Base3 { constructor() { return new Proxy({}, {defineProperty(t, k, d) { log.push(String(k)); return Reflect.defineProperty(t, k, d); }}); } }
class D3 extends Base3 { p = 1; q = 2; } new D3(); t(() => log.join());
// existing own property: redefined in place, order unchanged
class Base4 { constructor() { this.m = 0; this.n = 0; } } class D4 extends Base4 { n = 5; m = 6; } t(() => keys(new D4()));
// same atom added at different shapes
class E1 { v = 1; } class E2 { w = 0; v = 2; } for (var i = 0; i < 30; i++) { new E1(); new E2(); } t(() => keys(new E1()) + "|" + keys(new E2()));
// object literal duplicate keys and computed keys
t(() => keys({a: 1, b: 2, a: 3})); t(() => { var k = "q"; return keys({[k]: 1, q: 2}); });
// array subclass and function-valued fields
class Arr extends Array { tag = "t"; } t(() => { var a = new Arr(); a.push(1); return a.tag + a.length; });
class Fn { f = () => this.g; g = 7; } t(() => new Fn().f());
// a prototype object receiving a definition
var protoObj = {}; var child = Object.create(protoObj); for (var i = 0; i < 30; i++) ({__proto__: protoObj}); protoObj.x = 1; t(() => child.x);
(typeof print === "function" ? print : console.log)(out.join("|"));
