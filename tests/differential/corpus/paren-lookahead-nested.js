// Arrow-function detection, for-of heads, destructuring assignment and templates through nested parentheses and line breaks after ')'.
var out = [];
var f1 = ((a, b) => (c => a + b + c));
out.push(f1(1, 2)(3));
var f2 = (((x = (1, 2)) => x));
out.push(f2(), f2(9));
var f3 = ((a,
  b) => a * b);
out.push(f3(3, 4));
var g = (function () { return ((p) => `${((q) => q + 1)(p)}-${(p, 7)}`)(4); })();
out.push(g);
var o = {}, arr = [];
([o.b, arr[1]] = [3, 4]);
(({ c: o.c } = { c: 5 }));
out.push(o.b, o.c, arr.join());
var seen = [];
for (var e of ((1, [10, 20]))) seen.push(e);
for (var k in (({ z: 1 }))) seen.push(k);
for (((o.t)) of [8]) seen.push(o.t);
out.push(seen.join());
var h = ((a = (b) => b, c = ((d) => d)) => a(1) + c(2));
out.push(h());
var ws = (((1))
  ) + 1;
out.push(ws);
var re = ((/a\)/.test("a)")), (1 / 2) / 1);
out.push(re);
var as = (async (x) => x)(3) instanceof Promise;
out.push(as);
var s = ((1)) ; 
out.push(s);
print(out.join("|"));
print(seen.length);
