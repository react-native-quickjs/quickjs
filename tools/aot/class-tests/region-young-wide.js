// Class instances of 5 to 8 fields made in a hot loop (nursery cells of their own size classes), their fields written after construction, held in locals across
// calls that overwrite the fields naming them, and some kept in an array so they outlive the young collection.
const out = typeof print === "function" ? print : console.log;
class V6 {
  constructor(a, b) { this.a = a; this.b = b; this.c = a + b; this.d = a * 0.5; this.e = null; this.f = 0; }
}
class V8 {
  constructor(k) { this.p = k; this.q = k + 1; this.r = k + 2; this.s = k + 3; this.t = k * 1.5; this.u = null; this.v = null; this.w = 0; }
}
class Holder {
  constructor() { this.cur = null; this.n = 0; }
  swap(x) { const old = this.cur; this.cur = x; this.n++; return old; }
}
function work(h, i) {
  const a = new V6(i, i + 1);
  const b = new V8(i);
  a.e = b;            // a young cell stored into a young cell
  b.u = a;            // and back (a cycle of young cells)
  a.f = a.c * 2;
  const prev = h.swap(a);   // an out-of-line call that replaces the field holding the previous value
  h.swap(b);                // the field no longer names `a`: only this frame does
  let s = a.c + a.f + b.t + b.u.d;
  if (prev !== null) s += prev.p;   // the previous V8, which only the holder's earlier field and this frame named
  b.w = s;
  return b;
}
function run(n) {
  const h = new Holder();
  const keep = [];
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const b = work(h, i);
    sum += b.w + b.u.e.p;
    if (i % 997 === 0) keep.push(b);   // a survivor: promoted by a young collection
  }
  let ks = 0;
  for (let j = 0; j < keep.length; j++) { const b = keep[j]; ks += b.u.a + b.u.e.s + b.t; }
  return [sum, ks, keep.length, h.n];
}
for (let r = 0; r < 3; r++) out(run(200000).join(" "));
