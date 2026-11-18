// Derived classes: explicit and implicit constructors, super calls and super methods, static inheritance, instanceof, a parent that returns another object.
class Shape {
  constructor(name, w) { this.name = name; this.w = w; }
  area() { return this.w; }
  describe() { return this.name + ':' + this.area(); }
  static unit(name) { return new this(name, 1); }
  static make(name, w) { return new Shape(name, w); }
}
class Sq extends Shape {
  constructor(w) { super('sq', w); this.extra = 1; }
  area() { return this.w * this.w + super.area() * 0; }
  describe() { return 'S/' + super.describe(); }
}
class Circle extends Shape {
  area() { return 3 * this.w * this.w; }
}
class Tall extends Sq {
  constructor(w, h) { super(w); this.h = h; }
  area() { return super.area() * this.h; }
}
class Weird extends Shape {
  constructor() { super('weird', 1); return { name: 'swapped', area() { return 99; }, describe() { return 'swapped'; } }; }
}
function run(n) {
  var shapes = [new Sq(2), new Circle('c', 3), new Tall(2, 5), Shape.make('b', 4), Sq.make('m', 2), Circle.unit('u')], s = 0, i, j;
  for (i = 0; i < n; i++)
    for (j = 0; j < shapes.length; j++) s = (s + shapes[j].area() + shapes[j].describe().length) | 0;
  return s;
}
var w = new Weird();
print(run(5000), w.describe(), w.area(), new Tall(1, 2) instanceof Sq, new Tall(1, 2) instanceof Circle, Object.getPrototypeOf(Tall) === Sq, Circle.unit('x').describe());
class Late extends Shape {}
class Later extends Late { constructor(a) { super('later', a); } }
print(new Later(3).describe(), Later.unit('z').describe(), (function () { try { Sq(1); } catch (e) { return e instanceof TypeError; } })());
