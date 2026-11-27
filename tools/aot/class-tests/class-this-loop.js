// A class method keeps its this binding across field reads of local objects and lexical declarations inside a loop, calling another method of this each iteration.
class P { constructor(x) { this.x = x; } }
class E {
  constructor() { this.total = 0; }
  add(v) { this.total += v; }
  run(items) {
    for (let i = 0; i < items.length; i++) { const it = items[i]; const v = it.x * 2; this.add(v); }
    return this.total;
  }
}
let s = 0;
for (let k = 0; k < 2000; k++) { const e = new E(); s += e.run([new P(1), new P(2), new P(k)]); }
(typeof print === "function" ? print : console.log)(s);
