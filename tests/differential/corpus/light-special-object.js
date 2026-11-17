var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
class A { m() { return "A.m"; } static s() { return "A.s"; } get g() { return "A.g"; } }
class B extends A {
  m() { return "B>" + super.m(); }
  static s() { return "B>" + super.s(); }
  get g() { return "B>" + super.g; }
  f = super.m();
  h = () => super.m();
}
for (var i = 0; i < 200; i++) { new B().m(); B.s(); new B().g; }
t(() => new B().m()); t(() => B.s()); t(() => new B().g); t(() => new B().f); t(() => new B().h());
// a method moved to another object keeps its home object
var o = { m: B.prototype.m }; t(() => o.m());
var o2 = Object.setPrototypeOf({ m() { return "o2>" + super.m(); } }, { m() { return "base"; } });
for (var i = 0; i < 100; i++) o2.m(); t(() => o2.m());
// fields reading class statics and the class binding
class C { static d = 5; x = C.d; y = C.d + 1; } for (var i = 0; i < 100; i++) new C(); t(() => { var c = new C(); return c.x + "," + c.y; });
C.d = 9; t(() => new C().x);
// named function expression self reference
var fe = function self(n) { return n ? self(n - 1) + 1 : 0; }; for (var i = 0; i < 100; i++) fe(3); t(() => fe(5));
// the home object of a class re-evaluated
var mk = () => class { m() { return super.toString === Object.prototype.toString; } }; t(() => new (mk())().m() + "," + new (mk())().m());
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
