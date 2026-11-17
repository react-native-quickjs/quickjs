var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
class A { constructor(x) { this.x = x; } get() { return this.x; } }
for (var i = 0; i < 200; i++) new A(i);
t(() => new A(5).get());
t(() => A(1));
t(() => A.call({}, 1));
t(() => Reflect.apply(A, undefined, [1]));
t(() => { var f = A; return f(); });
class B extends A { constructor(x) { super(x); this.y = 2; } }
for (var i = 0; i < 100; i++) new B(i);
t(() => { var b = new B(3); return b.x + "," + b.y; });
t(() => B(1));
// new.target differing from the constructor
function Other() {}
Other.prototype = { tag: "other" };
t(() => { var o = Reflect.construct(A, [7], Other); return o.x + "," + o.tag + "," + (o instanceof A); });
t(() => Reflect.construct(A, [1], B) instanceof B);
// called through bind, call, apply, spread
t(() => new (A.bind(null, 9))().x);
t(() => new A(...[4]).x);
t(() => Function.prototype.call.call(A, {}));
// an arrow in a field-less class constructor
class C { constructor() { this.f = () => this; } }
for (var i = 0; i < 100; i++) new C();
t(() => { var c = new C(); return c.f() === c; });
// class constructors that return objects
class D { constructor() { return { r: 1 }; } } t(() => new D().r);
class E { constructor() { return 5; } } t(() => typeof new E());
// a class whose constructor throws before and after fields
class F { x = 1; constructor(t) { if (t) throw new RangeError("boom"); } }
for (var i = 0; i < 50; i++) new F(false);
t(() => new F(true));
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
