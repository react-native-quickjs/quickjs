// A class naming itself inside its own body: `new Color` from a static method, and a static field read through the class's own name.
const out = typeof print === "function" ? print : console.log;
class Color {
  constructor(r, g, b) { this.r = r; this.g = g; this.b = b; }
  static add(a, b) { return new Color(a.r + b.r, a.g + b.g, a.b + b.b); }
  static scale(c, f) { return new Color(c.r * f, c.g * f, c.b * f); }
  static blend(a, b) { return Color.add(Color.scale(a, 0.5), Color.scale(b, 0.5)); }
  static count = 3;
  static own() { return Color.count; }
  static zero() { return new Color(0, 0, 0); }
}
function run(n) {
  let s = 0;
  const a = new Color(1, 2, 3), b = new Color(4, 5, 6);
  for (let i = 0; i < n; i++) {
    const c = Color.blend(a, b);
    s += c.r + c.g + c.b + Color.own();
  }
  const z = Color.zero();
  return [s, z.r, z.g, z.b];
}
out(run(3000));
