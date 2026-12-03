// A name found absent on an object's unshared shape (after a delete) appears when the object gains it in place.
function K0(f, c) { this.f = f; this.c = c; }
function f0(o, n) {
  var acc = 0, i = 0;
  for (i = 0; i < n; i++) {
    if (i === 2) o.late = 0.5; acc += (o.late || 0);
    if (i === 2) o.late = 9; acc += (o.late || 0);
  }
  return acc;
}
for (var t = 0; t < 400; t++) f0(new K0(1, 2), 4);
var oo = new K0(1, 2); oo.zz = 1; delete oo.f; print('shape', f0(oo, 4));
print('plain', f0(new K0(1, 2), 4));
