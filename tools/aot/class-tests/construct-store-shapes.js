// A constructor whose field stores also accept a receiver already in the class layout's final shape (a direct construct):
// the constructor must still be correct when it runs on a shape that is not final (a subclass's super(), Reflect.construct)
// and when its field assignment order differs on one path.
const out = typeof print === "function" ? print : console.log;

class Base { constructor(a, b) { this.a = a; this.b = b; } sum() { return this.a + this.b; } }
class Sub extends Base { constructor(a, b, c) { super(a, b); this.c = c; } sum() { return super.sum() + this.c; } }
class Ord { constructor(a, b, flip) { if (flip) { this.y = b; this.x = a; } else { this.x = a; this.y = b; } } }

function make(n) { return new Base(n, n + 1); }
function makeSub(n) { return new Sub(n, n + 1, n + 2); }
function reflect(n) { return Reflect.construct(Base, [n, n + 1]); }
function reflectSub(n) { return Reflect.construct(Sub, [n, n + 1, n + 2]); }
function makeOrd(a, b, f) { return new Ord(a, b, f); }

let s = 0;
for (let i = 0; i < 2000; i++) {
  s += make(i).sum();
  s += makeSub(i).sum();
  s += reflect(i).sum();
  s += reflectSub(i).sum();
  const o = makeOrd(i, i + 1, (i & 1) === 1);
  s += o.x + o.y;
}
out(s);
