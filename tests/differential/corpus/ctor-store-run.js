var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
function V(x, y, z) { this.x = x; this.y = y; this.z = z; }
function R(a, b) { this.p = a; this.d = b; }
function Q(a, b, c, d) { this.a = a; this.b = b; this.c = c; this.d = d; }
class C { constructor(x, y, z) { this.x = x; this.y = y; this.z = z; } }
class F { x = 0; y = 0; constructor(x, y) { this.x = x; this.y = y; } }
for (var i = 0; i < 300; i++) { new V(i, 2, 3); new R(1, i); new Q(1, 2, 3, i); new C(i, 1, 2); new F(i, 2); }
t(() => JSON.stringify([new V(1, 2, 3), new R(4, 5), new Q(1, 2, 3, 4), new C(7, 8, 9), new F(1, 2)]));
t(() => Object.keys(new Q(1, 2, 3, 4)).join());
// objects reachable only through the stores survive collections
var keep = []; for (var i = 0; i < 20000; i++) keep.push(new V({ i }, [i], "s" + i));
t(() => keep[19999].x.i + "," + keep[19999].y[0] + "," + keep[19999].z);
// a setter on the prototype for a later store takes over
var hit = [];
Object.defineProperty(V.prototype, "z", { set(v) { hit.push(v); }, configurable: true });
t(() => { var v = new V(1, 2, 3); return Object.keys(v).join() + "|" + hit.join(); });
delete V.prototype.z;
t(() => Object.keys(new V(1, 2, 3)).join());
// a read-only property on the prototype makes the store a no-op (sloppy) or an error (strict)
Object.defineProperty(R.prototype, "d", { value: 1, writable: false, configurable: true });
t(() => { var r = new R(1, 2); return Object.keys(r).join() + "|" + r.d; });
function RS(a, b) { "use strict"; this.p = a; this.d = b; }
for (var i = 0; i < 100; i++) { try { new RS(1, 2); } catch (e) {} }
Object.defineProperty(RS.prototype, "d", { value: 1, writable: false, configurable: true });
t(() => new RS(1, 2));
// the receiver is not fresh
t(() => { var o = { x: 5 }; V.call(o, 1, 2, 3); return JSON.stringify(o); });
t(() => { var o = Object.freeze({}); V.call(o, 1, 2, 3); return JSON.stringify(o); });
t(() => { var o = Object.preventExtensions({ x: 1 }); V.call(o, 7, 8, 9); return JSON.stringify(o); });
t(() => { var o = new Proxy({}, { set(t, k, v) { out.push("trap:" + k); t[k] = v; return true; } }); V.call(o, 1, 2, 3); return 1; });
t(() => JSON.stringify(V.call([], 1, 2, 3)));
t(() => { var a = []; V.call(a, 1, 2, 3); return a.x + a.length; });
// a throwing setter in the middle leaves the earlier stores in place
function S(a, b, c) { this.a = a; this.b = b; this.c = c; }
for (var i = 0; i < 100; i++) new S(1, 2, 3);
Object.defineProperty(S.prototype, "b", { set(v) { throw new RangeError("b"); }, configurable: true });
t(() => { var o = {}; try { S.call(o, 1, 2, 3); } catch (e) { out.push(e.message); } return JSON.stringify(o); });
// the same value stored twice and the same name stored twice
function D(a) { this.m = a; this.n = a; this.m = 9; }
for (var i = 0; i < 100; i++) new D(1);
t(() => JSON.stringify(new D(4)));
// a prototype object receives the stores
t(() => { V.call(V.prototype, 1, 2, 3); return Object.keys(V.prototype).join(); });
t(() => JSON.stringify(new V(1, 2, 3)));
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
