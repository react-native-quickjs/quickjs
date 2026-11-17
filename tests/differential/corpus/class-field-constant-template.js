var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
function keys(o) { return Reflect.ownKeys(o).map(String).join(",") + "=" + Reflect.ownKeys(o).map(function (k) { return String(o[k]); }).join(","); }
class V { x = 0; y = 1; z = -2.5; ok = true; n = null; u = undefined; w; }
for (var i = 0; i < 100; i++) new V();
t(() => keys(new V()));
class W extends V { q = 7; x = 9; } for (var i = 0; i < 100; i++) new W(); t(() => keys(new W()));
class M { a = 1; b = [1]; c = 3; } for (var i = 0; i < 100; i++) new M(); t(() => keys(new M()));
class S { s = "str"; k = 1; } t(() => keys(new S()));
// the same constructor function re-evaluated: one template per code, many closures
var fs = []; for (var i = 0; i < 3; i++) fs.push(class { f = 5; g = 6; }); t(() => fs.map(c => keys(new c())).join(";"));
// receivers the definitions can observe: setter/readonly on the prototype, frozen, proxy, returned objects
class PS { set x(v) { out.push("setter"); } } class QS extends PS { x = 1; y = 2; } for (var i = 0; i < 50; i++) new QS(); t(() => keys(new QS()));
class Base { constructor() { return Object.preventExtensions({}); } } class D1 extends Base { f = 1; } for (var i = 0; i < 3; i++) t(() => new D1());
class Base2 { constructor() { return Object.freeze({q: 1}); } } class D2 extends Base2 { f = 1; } t(() => new D2());
var log = []; class Base3 { constructor() { return new Proxy({}, {defineProperty(t, k, d) { log.push(String(k)); return Reflect.defineProperty(t, k, d); }}); } }
class D3 extends Base3 { p = 1; q = 2; } for (var i = 0; i < 3; i++) new D3(); t(() => log.join());
class Base4 { constructor() { this.m = "pre"; Object.defineProperty(this, "n", {value: 1, writable: false, configurable: false}); } } class D4 extends Base4 { m = 6; n = 7; } t(() => new D4());
class Base5 { constructor() { this.m = "pre"; this.z = 0; } } class D5 extends Base5 { z = 6; m = 7; } t(() => keys(new D5()));
// instance shapes seen by the template: several parents, then the same one again
class P1 { p = 1; } class C1 extends P1 { c = 2; } class C2 extends P1 { d = 3; c = 4; }
for (var i = 0; i < 40; i++) { new C1(); new C2(); new P1(); } t(() => [new C1(), new C2(), new P1()].map(keys).join(";"));
// a prototype that later gets a setter for a field name: definitions ignore it
class L { lx = 1; } for (var i = 0; i < 30; i++) new L(); Object.defineProperty(L.prototype, "lx", {set(v) { out.push("late"); }, configurable: true}); t(() => keys(new L()));
// the field object is independent per instance
class I { v = 0; } var a = new I(), b = new I(); a.v = 5; t(() => b.v + "," + a.v);
// many fields (beyond inline capacity)
class Big { a1=1;a2=2;a3=3;a4=4;a5=5;a6=6;a7=7;a8=8;a9=9;a10=10;a11=11;a12=12;a13=13;a14=14;a15=15;a16=16;a17=17;a18=18;a19=19;a20=20; } for (var i = 0; i < 50; i++) new Big(); t(() => Object.keys(new Big()).length + ":" + new Big().a20);
// fields on a class with a brand (private method) still initialise
class Br { #m() { return 1; } f = 3; get() { return this.#m() + this.f; } } t(() => new Br().get());
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
