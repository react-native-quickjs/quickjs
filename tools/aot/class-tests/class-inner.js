// A class that names itself inside its own methods (the inner binding), a class expression, a class made in a loop and a class bound in a closure.
class Node1 {
  constructor(v) { this.v = v; }
  next(v) { return new Node1(this.v + v); }
  static of(v) { return new Node1(v); }
}
var Expr = class Inner { constructor() { this.k = Inner.name; } make() { return new Inner(); } };
function build(n) {
  var out = [], i;
  for (i = 0; i < n; i++) {
    class Loc { constructor(a) { this.a = a + i; } twice() { return new Loc(this.a).a; } }
    out.push(new Loc(i).twice());
  }
  return out.join();
}
function closure() {
  var made = 0;
  class Cl { constructor() { made++; } static count() { return made; } }
  new Cl(); new Cl();
  return Cl.count();
}
var n = Node1.of(1), i;
for (i = 0; i < 2000; i++) n = n.next(1);
print(n.v, new Expr().make().k, build(5), closure());
