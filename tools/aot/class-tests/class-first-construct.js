// A class constructor whose first instruction is the `new` check: constructed directly (expanded) and through a value (not expanded).
const out = typeof print === "function" ? print : console.log;
class Box {
  constructor(v) { this.v = v; }
  double() { return this.v * 2; }
}
class Pair {
  constructor(a, b) { this.a = a; this.b = b; }
}
function makeFirst(n) { const b = new Box(n); return b.double(); }
function makePair(n) { const p = new Pair(n, n + 1); return p.a + p.b; }
function makeThrough(ctor, n) { return new ctor(n).double(); }
function run(n) {
  let s = 0;
  for (let i = 0; i < n; i++) {
    s += makeFirst(i);
    s += makePair(i);
    if ((i & 63) === 0) s += makeThrough(Box, i);
  }
  return s;
}
out(run(3000));
