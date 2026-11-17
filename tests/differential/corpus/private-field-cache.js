var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
class A { #x = 1; #y = 2; static has(o) { return #x in o; } get() { return this.#x + this.#y; } set(v) { this.#x = v; return this.#x; } static peek(o) { return o.#x; } static poke(o, v) { o.#x = v; } }
for (var i = 0; i < 200; i++) { var a = new A(); a.get(); a.set(i); }
t(() => new A().get());
t(() => A.peek({}));
t(() => A.poke({}, 1));
t(() => A.peek(null));
t(() => A.peek(1));
t(() => A.has({}) + "," + A.has(new A()));
// a different class with the same field name keys its own symbol
class B { #x = 10; static peek(o) { return o.#x; } }
t(() => B.peek(new A()));
t(() => B.peek(new B()));
// same receiver shape reached through different constructors
class C extends A { z = 5; #w = 3; w() { return this.#w; } }
for (var i = 0; i < 100; i++) new C().w();
t(() => new C().w() + A.peek(new C()));
// a base returning an object: the derived private fields stamp it, twice fails
class R { constructor(o) { return o; } }
class S extends R { #p = 1; static g(o) { return o.#p; } }
var o = {}; new S(o); t(() => S.g(o)); t(() => new S(o));
// proxy receivers
t(() => new S(new Proxy({}, {})) instanceof S);
// private methods and accessors
class M { #m() { return 7; } get #g() { return 8; } set #g(v) { out.push("set" + v); } t() { this.#g = 1; return this.#m() + this.#g; } }
for (var i = 0; i < 50; i++) new M().t(); t(() => new M().t());
// the same shape with fields added in different orders
class O1 { #a = 1; #b = 2; static s(o) { return o.#a + "," + o.#b; } }
for (var i = 0; i < 100; i++) O1.s(new O1()); t(() => O1.s(new O1()));
// field deleted from a wrapped object is not possible; object with many public props
class W { #v = 1; constructor(n) { for (var i = 0; i < n; i++) this["k" + i] = i; } static g(o) { return o.#v; } }
for (var i = 0; i < 30; i++) t(() => W.g(new W(i)));
t(() => W.g(new W(40)));
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
