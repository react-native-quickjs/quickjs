// A loop that keeps the best of the objects it makes (`best = info` on a rare branch): the candidate lives on the stack and moves to the heap where it
// becomes the best, which is used after that edge, changed after the loop and returned. Class constructors with no fields, constructed in the loop.
const out = typeof print === "function" ? print : console.log;
class Info {
  constructor() { this.hit = false; this.dist = 0; this.tag = 0; }
}
class Shape {
  constructor(k) { this.k = k; }
  probe(t) {
    const info = new Info();
    const d = ((t * 7 + this.k * 13) % 101) - 20;
    if (d > 0) { info.hit = true; info.dist = d; info.tag = this.k; }
    return info;
  }
}
function nearest(shapes, t) {
  let best = new Info();
  best.dist = 1000;
  let hits = 0;
  for (let i = 0; i < shapes.length; i++) {
    const info = shapes[i].probe(t);
    if (info.hit && info.dist < best.dist) { best = info; hits++; }
  }
  best.tag += hits * 100;
  return best;
}
function run(n) {
  const shapes = [new Shape(1), new Shape(2), new Shape(3), new Shape(4), new Shape(5), new Shape(6), new Shape(7), new Shape(8)];
  let s = 0;
  const keep = [];
  for (let t = 0; t < n; t++) {
    const b = nearest(shapes, t);
    s += b.dist + b.tag;
    if ((t & 255) === 0) keep.push(b);
  }
  let k = 0;
  for (const b of keep) k += b.dist * 3 + b.tag;
  return [s, k, keep.length];
}
out(run(5000));
