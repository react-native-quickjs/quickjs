// A construct whose argument is a call's result that the AOT analysis keeps as
// an unboxed int (Math.abs of an int). The construct takes over the reference
// of a call result passed straight to it, which only a boxed value holds: an
// unboxed one has no JSValue local, and the unit failed to compile.
function K0(p_b, p_a) {
}
function K2(p_f, p_b, p_c, p_d, p_e) {
  this.e = p_e;
}
K2.prototype.sum = function () { var s = 0; s += this.f; s += this.b; s += this.c; s += this.d; s += this.e; return s; };
function K3(p_c, p_f, p_a) {
}
function f0(o, n) {
  for (i = 0; i < n; i++) {
  }
}
function f2(o, n) {
  var acc = 0, i = 0;
  for (i = 0; i < n; i++) {
    var t0 = new K0((3 % 7), (3 % 7), n, 0, (o.d), (3 - 6));
    var t1 = new K2(Math.floor(0, n), Math.abs(3), n, (i * i), Math.abs(2147483647), 3);
    acc += t1.sum();
  }
}
function f3(o, n) {
  for (i = 0; i < n; i++) {
  }
  for (i = 0; i < n; i++) {
  }
}
function main(mode) {
  var res = [], arr = [];
  for (var r = 0; r < 6; r++) {
    var obj2 = new K2(18.5, 9, 15, 11.5, 14.5);
    res.push(f2(obj2, 6));
  }
  for (var i = 0; i < 2; i++) {
  }
  for (var i = 0; i < 2; i++) {
  }
  return res.length;
}
var total = 0;
for (var t = 0; t < 400; t++) total += main(0);
print(total);
print(new K2(1, 2, 3, 4, Math.abs(-5)).sum());
