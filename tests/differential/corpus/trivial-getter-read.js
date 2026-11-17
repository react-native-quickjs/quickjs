var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
class A { x = 1; get px() { return this.x; } get missing() { return this.nope; } get acc() { return this.px; } }
var a = new A();
for (var i = 0; i < 100; i++) a.px;
t(() => a.px);
a.x = 5; t(() => a.px);
// the field turns into an accessor on the instance
Object.defineProperty(a, "x", { get() { out.push("inst-getter"); return 9; }, configurable: true });
t(() => a.px);
// the field is absent: the chain answers, including a prototype getter
var b = new A(); delete b.x; t(() => b.px);
A.prototype.x = "proto"; t(() => b.px);
Object.defineProperty(A.prototype, "x", { get() { return "protoget"; }, configurable: true }); t(() => b.px);
t(() => new A().missing);
t(() => new A().acc);
// receiver is a subclass instance with an overriding field and a different shape
class B extends A { y = 2; x = 3; }
for (var i = 0; i < 100; i++) new B().px;
t(() => new B().px);
// the receiver is a proxy / primitive wrapper
t(() => Reflect.get(A.prototype, "px", new Proxy({ x: 4 }, {})));
t(() => Reflect.get(A.prototype, "px", { x: 6 }));
t(() => Reflect.get(A.prototype, "px", 7));
// getter on a prototype object found with a non-object receiver through Object.create
var o = Object.create(new A()); t(() => o.px);
var o2 = Object.create({ get px() { return this.x; } }); o2.x = 11; for (var i = 0; i < 50; i++) o2.px; t(() => o2.px);
// getter redefined after the cache filled
var p = { get v() { return this.w; }, w: 1 }; for (var i = 0; i < 50; i++) p.v; t(() => p.v);
Object.defineProperty(p, "v", { get() { return "redef"; } }); t(() => p.v);
// a field value that is an object
class H { o = { k: 1 }; get po() { return this.o; } } var h = new H(); for (var i = 0; i < 50; i++) h.po; t(() => h.po === h.o);
// private getters of the form `return this.#x`
class P { #x = 3; get x() { return this.#x; } static g(o) { return Reflect.get(P.prototype, "x", o); } }
var pp = new P(); for (var i = 0; i < 100; i++) pp.x;
t(() => pp.x); t(() => P.g({})); t(() => P.g(new Proxy(pp, {}))); t(() => P.g(1));
class Q extends P { #x = 9; get qx() { return this.#x; } }
for (var i = 0; i < 100; i++) new Q().x;
t(() => new Q().x + "," + new Q().qx);
class PS { static #s = 1; get s() { return PS.#s; } } t(() => new PS().s);
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
