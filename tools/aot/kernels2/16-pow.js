// `**` with ints, doubles, -0, NaN, Infinity, and the rule that a non-finite exponent of +-1 is NaN.
function pw(x, y) { return x ** y; }
function run() {
  var out = [];
  out.push(pw(2, 10), pw(2, -1), pw(2.5, 2), pw(-2, 3), pw(-2, 2), pw(0, 0), pw(-0, 1), pw(0, -1), pw(-0, -1));
  out.push(pw(1, Infinity), pw(-1, Infinity), pw(-1, -Infinity), pw(1, NaN), pw(NaN, 0));
  out.push(pw(2 ** 31, 1), pw(2, 30), pw(2, 31), pw(2, 32), pw(10, 0.5), pw(-8, 1 / 3));
  var s = 0, i;
  for (i = 0; i < 1000; i++) { s += i ** 2; s += (i % 3) ** 0.5; s += (-1) ** i; }
  out.push(s);
  return out;
}
print(run());
