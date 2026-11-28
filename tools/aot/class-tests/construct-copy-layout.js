// A class constructed hot (its constructor body runs as a construct-entry copy, the object from the class
// layout): replacing the class's prototype at run time breaks the layout, and the next constructs and stores
// must fall back to the generic path and stay correct. Also a constructor invoked without `new` must throw.
class P { constructor(x, y) { this.x = x; this.y = y; } }
function hot(n) { let s = 0; for (let i = 0; i < n; i++) { const p = new P(i, i + 1); s += p.x + p.y; } return s; }
const a = hot(5000);
const old = P.prototype;
P.prototype = { z: 1 };
const r1 = new P(7, 8);
const inst = r1 instanceof P;
P.prototype = old;
const r2 = new P(3, 4);
let threw = "";
try { P(9, 10); } catch (e) { threw = e.constructor.name; }
print(a + " " + r1.x + r1.y + " " + inst + " " + r2.x + r2.y + " " + threw + " " + (r2 instanceof P));
