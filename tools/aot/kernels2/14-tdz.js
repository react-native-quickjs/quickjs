// Temporal dead zone: a read before the binding's initialisation throws, and a local initialised on every path runs without a check.
function t(f) { try { return String(f()); } catch (e) { return e.constructor.name; } }
function run() {
  var out = [];
  out.push(t(function () { return x0; let x0 = 1; }));
  out.push(t(function () { let r = 0; for (let i = 0; i < 3; i++) { const v = i * 2; r += v; } return r; }));
  out.push(t(function () { let r = 0; for (let i = 0; i < 4; i++) { if (i & 1) { let z = i; r += z; } else { r -= 1; } } return r; }));
  out.push(t(function () { let f; { let q = 5; f = function () { return q; }; } return f(); }));
  out.push(t(function () { const g = () => w; const r = t(g); let w = 2; return r + g(); }));
  out.push(t(function () { switch (1) { case 0: let k = 1; break; case 1: return typeof k; } }));
  out.push(t(function () { let c = 0; try { c = d; } catch (e) { c = 9; } let d = 1; return c + d; }));
  out.push(t(function () { let n = 0; label: for (const a of [1, 2, 3]) { for (const b of [1, 2]) { if (b === 2) continue label; n += a * b; } } return n; }));
  out.push(t(function () { let s = 0; try { throw 1; } catch (e) { let u = 3; s = u; } finally { let v = 4; s += v; } return s; }));
  out.push(t(function () { let a = 1; if (a) { let b = a + 1; return b; } return 0; }));
  return out;
}
print(run());
