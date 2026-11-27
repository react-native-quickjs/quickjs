// Object spread: { ...src } copies a source's own enumerable fields into the literal, in order, and later fields override earlier ones.
function make(n) {
  var o = { a: n, b: n + 1, c: n + 2 };
  var p = { ...o, d: n * 2 };
  var q = { x: 1, ...p, y: n };
  var r = { ...q, ...{ z: n - 1 }, a: -n };
  return [p.a, p.b, p.c, p.d, q.x, q.y, r.z, r.a, r.c];
}
function run(n) {
  var s = 0, i, j;
  for (i = 0; i < n; i++) {
    var v = make(i);
    for (j = 0; j < v.length; j++) s += v[j];
  }
  return s;
}
print(run(3000));
