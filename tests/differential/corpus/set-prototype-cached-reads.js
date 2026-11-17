// Reads through cached prototype chains while prototypes of objects are replaced: an object that is nobody's prototype, then one that is.
var out = [];
function readX(o) { return o.x; }
function readM(o) { return o.m(); }
var A = { x: "A.x", m() { return "A.m"; } }, B = { x: "B.x", m() { return "B.m"; } };
var leaf = Object.create(A);
for (var i = 0; i < 50; i++) readX(leaf);
out.push(readX(leaf));
Object.setPrototypeOf(leaf, B);              // leaf is nobody's prototype
out.push(readX(leaf), readM(leaf));
var mid = Object.create(A), kid = Object.create(mid);
for (var i = 0; i < 50; i++) { readX(kid); readM(kid); }
out.push(readX(kid), readM(kid));
Object.setPrototypeOf(mid, B);               // mid is kid's prototype
out.push(readX(kid), readM(kid));
var lone = { x: "lone" }; var other = Object.create(lone);
for (var i = 0; i < 50; i++) readX(other);
Object.setPrototypeOf(lone, { x: "new-proto-of-lone" }); delete lone.x;   // lone is other's prototype
out.push(readX(other));
var objs = [];
for (var i = 0; i < 200; i++) { var q = { a: i }; Object.setPrototypeOf(q, i % 2 ? A : B); objs.push(q); }
var s = ""; for (var i = 0; i < 200; i += 37) s += objs[i].x + ",";
out.push(s);
class P { get g() { return "P.g"; } } class Q extends P {} var qi = new Q();
for (var i = 0; i < 50; i++) qi.g;
Object.setPrototypeOf(Q.prototype, { get g() { return "other.g"; } });
out.push(qi.g);
(typeof print === "function" ? print : console.log)(out.join("|"));
