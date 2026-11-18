// The class reaches code the analysis cannot see, which replaces a static and an instance method: the calls must follow the replacement.
class Vec {
  constructor(x) { this.x = x; }
  get() { return this.x; }
  static make(x) { return new Vec(x); }
}
function tweak(c, name) {
  if (globalThis.TWEAK) { c[name] = function (x) { return { get() { return 1000 + x; } }; }; c.prototype.get = function () { return 7; }; }
}
function run(n) {
  var s = 0, i;
  for (i = 0; i < n; i++) s += Vec.make(i & 7).get();
  return s;
}
var r1 = run(20000);
globalThis.TWEAK = true;
tweak(Vec, "make");
print(r1, run(100));
