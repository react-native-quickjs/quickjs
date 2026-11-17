var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
class A { #y = 2; x = 1; w = 0; set px(v) { this.x = v; } get px() { return this.x; } set py(v) { this.#y = v; } get py() { return this.#y; } set pw(v) { this.w = v; } }
var a = new A();
for (var i = 0; i < 300; i++) { a.px = i; a.py = i; }
t(() => a.px + "," + a.py);
// the receiver does not have the field
var b = Object.create(A.prototype); t(() => { b.px = 4; return b.x + "," + Object.keys(b).join(); });
t(() => { b.py = 4; return 1; });
t(() => { Reflect.set(A.prototype, "py", 1, {}); return 1; });
// read-only own property of the same name: the setter's store is a no-op or throws like the assignment
var c = new A(); Object.defineProperty(c, "x", { value: 5, writable: false }); t(() => { c.px = 9; return c.x; });
"use strict";
t(() => (function () { "use strict"; c.px = 9; return c.x; })());
// an accessor of that name on the instance
var d = new A(); Object.defineProperty(d, "x", { get() { return "g"; }, set(v) { out.push("inst-set"); }, configurable: true }); t(() => { d.px = 3; return d.x; });
// frozen receiver
var e = Object.freeze(new A()); t(() => { e.px = 2; return e.x; });
t(() => (function () { "use strict"; e.px = 2; })());
// the setter is replaced after the cache filled
var f = new A(); for (var i = 0; i < 100; i++) f.px = i;
Object.defineProperty(A.prototype, "px", { set(v) { this.x = v * 2; }, get() { return this.x; }, configurable: true }); t(() => { f.px = 4; return f.x; });
// proxy and prototype receivers
var p = new Proxy(new A(), {}); for (var i = 0; i < 50; i++) p.pw = i; t(() => p.w);
function setProtoW(o, v) { o.pw = v; }
var proto = Object.create(A.prototype); proto.w = 1; var child = Object.create(proto); for (var i = 0; i < 50; i++) setProtoW(child, i);
t(() => child.w + "," + proto.w + "," + Object.keys(child).join());
// object values are kept alive
var g = new A(); (function () { g.pw = { k: 1 }; })(); t(() => g.w.k);
class B extends A { constructor() { super(); this.pw = [1, 2]; } } t(() => new B().w.length);
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
