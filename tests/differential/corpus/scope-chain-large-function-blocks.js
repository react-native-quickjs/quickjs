// Block-scoped names resolved in a function with a large variable table: nearest block wins, the latest declaration of a name in a block wins, a later let is seen from a closure, const assignment throws, TDZ, loop-scoped closures.
function big() {
  var g0 = 0; var g1 = 1; var g2 = 2; var g3 = 3; var g4 = 4; var g5 = 5; var g6 = 6; var g7 = 7; var g8 = 8; var g9 = 9; var g10 = 10; var g11 = 11; var g12 = 12; var g13 = 13; var g14 = 14; var g15 = 15; var g16 = 16; var g17 = 17; var g18 = 18; var g19 = 19; var g20 = 20; var g21 = 21; var g22 = 22; var g23 = 23; var g24 = 24; var g25 = 25; var g26 = 26; var g27 = 27; var g28 = 28; var g29 = 29;
  var out = [];
  let a = "outer-a";
  {
    let a = "mid-a", b = "mid-b";
    {
      let a = "inner-a";
      out.push(a, b, (function () { return a + b; })());
    }
    out.push(a, (() => a)());
  }
  out.push(a);
  const k = 1;
  try { (function () { k = 2; })(); } catch (e) { out.push(e.constructor.name); }
  try { out.push(later); } catch (e) { out.push(e.constructor.name); }
  let later = "later";
  out.push((function () { return later; })());
  var fns = [];
  for (let i = 0; i < 3; i++) { let j = i * 2; fns.push(() => i + ":" + j + ":" + g29); }
  out.push(fns.map(f => f()).join("/"));
  switch (1) { case 1: let s = "sw"; out.push(s); }
  try { throw 1; } catch (a) { out.push(a, (() => a)()); }
  class C { m() { return typeof C + a; } }
  out.push(new C().m());
  return out.join("|");
}
print(big());
print(big());
