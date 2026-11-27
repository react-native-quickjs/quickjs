// Field reads of argument slots in a hot function, then other shapes and a getter-defined field.
const out = typeof print === "function" ? print : console.log;
function f(p, q) { return p.x * 2 + q.y; }
class P { constructor(x, y) { this.x = x; this.y = y; } }
let s = 0;
for (let i = 0; i < 200000; i++) s += f(new P(i, i + 1), new P(i + 2, i + 3));
for (let i = 0; i < 1000; i++) s += f({ x: 1, y: 2, z: 3 }, { x: 4, y: 5, z: 6 });
const g = { y: 7 };
Object.defineProperty(g, "x", { get() { return 5; } });
for (let i = 0; i < 1000; i++) s += f(g, { y: 2 });
out(s);
