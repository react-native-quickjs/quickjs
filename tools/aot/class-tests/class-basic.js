// Base classes: constructor, instance methods, static methods, accessors, a class stored in a global and in a local.
class Vec {
  constructor(x, y) { this.x = x; this.y = y; }
  dot(o) { return this.x * o.x + this.y * o.y; }
  add(o) { return new Vec(this.x + o.x, this.y + o.y); }
  static sub(a, b) { return new Vec(a.x - b.x, a.y - b.y); }
  static scale(a, k) { return new Vec(a.x * k, a.y * k); }
  get len2() { return this.dot(this); }
}
function run(n) {
  var s = 0, v = new Vec(1, 2), i;
  for (i = 0; i < n; i++) {
    var d = Vec.sub(v, new Vec(i & 3, 1));
    s = (s + d.dot(v) + Vec.scale(d, 2).len2 + v.add(d).dot(d)) | 0;
  }
  return s;
}
function localClass(n) {
  class Box { constructor(v) { this.v = v; } get() { return this.v; } static mk(v) { return new Box(v); } }
  var s = 0, i;
  for (i = 0; i < n; i++) s += Box.mk(i).get();
  return s;
}
print(run(20000), localClass(5000), Vec.prototype.constructor === Vec, typeof Vec, Object.getOwnPropertyNames(Vec).join());
try { Vec(1, 2); } catch (e) { print(e instanceof TypeError); }
