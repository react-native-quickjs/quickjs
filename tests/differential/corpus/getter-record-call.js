// Getters written in JavaScript, read through named-field sites: inherited, shadowed, throwing, recursive, setter-only, with arguments, redefined between reads.
var out = [];
class A { constructor() { this._v = 1; } get v() { return this._v; } get who() { return this.constructor.name; } get args() { return arguments.length; } set only(x) { this._o = x; } get boom() { throw new RangeError("boom " + this._v); } static get sname() { return this.name; } }
class B extends A { get v() { return super.v + 10; } }
class C extends B {}
var a = new A(), b = new B(), c = new C();
for (var i = 0; i < 40; i++) {
  out.push(a.v, b.v, c.v, c.who, a.args);
}
out.length = 0;
out.push(a.v, b.v, c.v, c.who, a.args, a.only, A.sname, C.sname);
a.only = 5; out.push(a._o);
for (var i = 0; i < 20; i++) { try { a.boom; } catch (e) { if (i == 19) out.push(e.name + ":" + e.message); } }
var o = Object.create(a); o._v = 7; out.push(o.v);
var p = { get x() { return this.y + 1; }, y: 4 }; var q = Object.create(p); q.y = 40;
for (var i = 0; i < 30; i++) q.x; out.push(q.x, p.x);
Object.defineProperty(A.prototype, "v", { get() { return "redef"; }, configurable: true });
out.push(a.v, c.v);
Object.defineProperty(A.prototype, "v", { value: 99, configurable: true });
out.push(a.v);
delete A.prototype.v; out.push(a.v);
var depth = 0; var rec = { get r() { depth++; return depth < 50 ? this.r : depth; } };
out.push(rec.r);
var so = { get s() { return this.s; } }; try { so.s; out.push("no"); } catch (e) { out.push(e instanceof RangeError); }
var gen = { get g() { return (function* () { yield 1; })().next().value; } };
for (var i = 0; i < 10; i++) gen.g; out.push(gen.g);
var st = { get e() { return new Error("x").stack.split("\n")[1].indexOf("e") >= 0; } }; for (var i = 0; i < 5; i++) st.e; out.push(st.e);
var holder = { get h() { holder2 = 1; return Object.keys(this).length; }, a: 1 }; var holder2; out.push(holder.h, holder.h);
var px = new Proxy({ get z() { return 1; } }, {}); out.push(px.z);
print(out.join("|"));
