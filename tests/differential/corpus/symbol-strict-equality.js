// === and !== on two symbols compare identity, in a branch, as a value and through a Symbol.for registry entry.
var a = Symbol("x"), b = Symbol("x"), g1 = Symbol.for("k"), g2 = Symbol.for("k"), w = Symbol.iterator;
function br(p, q) { if (p === q) return "eq"; return "ne"; }
function brn(p, q) { if (p !== q) return "ne"; return "eq"; }
function val(p, q) { return [p === q, p !== q, p == q, p != q]; }
var out = [];
for (var i = 0; i < 3; i++) {
  out.push(br(a, a), br(a, b), br(g1, g2), br(w, Symbol.iterator), br(a, 1), br(a, "x"), br(a, Object(a)));
  out.push(brn(a, a), brn(a, b), brn(g1, g2));
  out.push(JSON.stringify(val(a, a)), JSON.stringify(val(a, b)), JSON.stringify(val(g1, g2)), JSON.stringify(val(a, null)));
}
print(out.join(","));
