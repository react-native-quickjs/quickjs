// Top-level class, let and const bindings (the lexical object, not the global object) read by region code: the class read through a constant path,
// a global object property of the same name that the lexical binding shadows, and a let that is reassigned while the loop runs.
const out = typeof print === "function" ? print : console.log;
function early(n) {
  let s = 0;
  for (let i = 0; i < n; i++) s += Late.k + i;
  return s;
}
try { early(10); } catch (e) { out(e instanceof ReferenceError); }
let Late = { k: 5 };
out(early(3000));
globalThis.Vec = class { constructor() { this.x = -1; this.y = -1; } };
const Limit = 7;
let Scale = 2;
class Vec {
  constructor(x, y) { this.x = x; this.y = y; }
  static add(a, b) { return new Vec(a.x + b.x, a.y + b.y); }
  static scale(a, f) { return new Vec(a.x * f, a.y * f); }
  dot(b) { return this.x * b.x + this.y * b.y; }
}
function walk(n) {
  let s = 0;
  let p = new Vec(1, 2);
  const q = new Vec(3, 4);
  for (let i = 0; i < n; i++) {
    const r = Vec.add(Vec.scale(p, Scale), q);
    s += r.dot(q) % Limit;
    if (i === (n >> 1)) Scale = 3;
    p = new Vec(i & 3, (i >> 2) & 3);
  }
  return s;
}
out(walk(4000), walk(4000), globalThis.Vec === Vec, new globalThis.Vec().x);
