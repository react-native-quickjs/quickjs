// A class's static helpers called in a hot loop: each helper is a constant path (V.sub, V.scale) returning a new instance.
class V {
  constructor(x, y) { this.x = x; this.y = y; }
  static sub(a, b) { return new V(a.x - b.x, a.y - b.y); }
  static scale(a, k) { return new V(a.x * k, a.y * k); }
}
class E {
  run(n) {
    let s = 0;
    for (let i = 0; i < n; i++) {
      const p = new V(i, i + 1);
      const q = new V(1, 2);
      const d = V.sub(p, q);
      const e = V.scale(d, 2);
      s += e.x + e.y;
    }
    return s;
  }
}
const out = typeof print === "function" ? print : console.log;
let s = 0;
for (let k = 0; k < 3000; k++) s += new E().run(100);
out(s);
