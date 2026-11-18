// Public, private and static fields and a static initialiser block; fields of a derived class run after super().
class Counter {
  count = 0;
  step = 1;
  #secret = 7;
  static made = 0;
  static label = 'ctr';
  static { Counter.made = 100; }
  constructor(step) { if (step) this.step = step; Counter.made++; }
  inc() { this.count += this.step; return this; }
  get secret() { return this.#secret; }
  static count() { return Counter.made; }
}
class Fancy extends Counter {
  extra = this.step * 2;
  constructor() { super(3); this.after = this.count; }
  inc() { super.inc(); return super.inc(); }
}
function run(n) {
  var c = new Counter(), f = new Fancy(), i, s = 0;
  for (i = 0; i < n; i++) { c.inc(); f.inc(); s = (s + c.count + f.count + f.extra) | 0; }
  return [s, c.secret, f.secret, Counter.count(), Fancy.count(), Counter.label, f.after];
}
print(run(3000));
