/*
 * Differential corpus: constructor layouts that are a prefix of the shape objects end with.
 *
 * L's constructor makes four fields and every caller adds a fifth: the compiled
 * constructor stores into the layout's first four slots and the add after it
 * finds the shape the engine would have made.
 */
class L { constructor(a, b) { this.p = undefined; this.a = a; this.b = b; this.c = 0; } sum() { return this.a + this.b + this.c + this.extra; } }
class W { constructor() { this.legs = []; } add(x, y) { let l = new L(x, y); l.extra = x * 2; this.legs.push(l); return l; } }
let s = 0;
for (let r = 0; r < 300; r++) { let w = new W(); for (let i = 0; i < 100; i++) s += w.add(i, r).sum(); }
let l = new L(1, 2); print(s, Object.keys(l).join(","), JSON.stringify(l), "extra" in l);
