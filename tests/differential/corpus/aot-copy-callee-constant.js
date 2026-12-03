// A copied callee's double constant is read from the callee's own constant pool, not the caller's.
function K0(p_e, p_d, p_a, p_c, p_f) {
}
K0.prototype.sum = function () { var s = 0; s += this.e; s += this.d; s += this.a; s += this.c; s += this.f; return s; };
function K1(p_f, p_a, p_d, p_e, p_b) {
  this.f = p_f;
  this.a = p_a;
  this.d = p_d;
  this.e = p_e;
  this.b = p_b;
}
K1.prototype.sum = function () { var s = 0; s += this.f; s += this.a; s += this.d; s += this.e; s += this.b; return s; };
function K2(p_c, p_e, p_f) {
}
function K3(p_b, p_a) {
}
function Vec(x, y, z) { this.x = x; this.y = y; this.z = z; }
function f0(o, n) {
  var acc = 0, i = 0;
  for (i = 0; i < n; i++) {
    acc += o.sum() * (0.5 + 1e10);
  }
  return acc;
}
function f1(o, n) {
  var acc = 0, i = 0;
  for (i = 0; i < n; i++) {
  }
}
function f2(o, n) {
  for (i = 0; i < n; i++) {
  }
}
function f3(o, n) {
  for (i = 0; i < n; i++) {
  }
}
function f4(o, n) {
  var acc = 0, i = 0;
  for (i = 0; i < n; i++) {
  }
}
function rec(k, o) { return k <= 0 ? o.sum() : rec(k - 1, o) + k; }
function main(mode) {
  var res = [], arr = [];
  for (var r = 0; r < 6; r++) {
    var obj0 = new K1(0, 10.5, 14, 16, 4);
    res.push(f0(obj0, 7));
    arr.push(obj0);
    var obj1 = new K2(3, 10, 3);
    var obj4 = new K0(5.5, 8.5, 15, 15, 11);
    res.push(rec(5, arr[arr.length - 1]));
  }
  return res.join(" ");
}
for (var t = 0; t < 400; t++) main(0);
print(main(0));
