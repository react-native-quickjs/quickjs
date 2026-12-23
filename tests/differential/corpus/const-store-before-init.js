// A store to a constant before its declaration has run is a ReferenceError,
// after it a TypeError; the right side is evaluated first.
var out = [];
function $p(x) { out.push(String(x)); return x; }
function $e(f) { try { $p(f()); } catch (e) { $p(e.name); } }
$e(function(){ a = 1; const a = 2; });
$e(function(){ const a = (a = 1); });
$e(function(){ const a = 1; a = 2; });
$e(function(){ const a = 1; a = $p('rhs'); });
$e(function(){ const a = 1; a += $p('rhs'); });
$e(function(){ a = $p('rhs'); const a = 1; });
$e(function(){ a += $p('rhs'); const a = 1; });
$e(function(){ a++; const a = 1; });
$e(function(){ const a = 1; a++; });
$e(function(){ const a = {valueOf(){ $p('v'); return 1; }}; ++a; });
$e(function(){ const a = 0; return a &&= $p('rhs'); });
$e(function(){ const a = 0; a ||= $p('rhs'); });
$e(function(){ const a = null; a ??= $p('rhs'); });
$e(function(){ a ??= $p('rhs'); const a = 1; });
$e(function(){ [a] = [$p('rhs')]; const a = 1; });
$e(function(){ const a = 1; [a] = [$p('rhs')]; });
$e(function(){ ({a} = {a: $p('rhs')}); const a = 1; });
$e(function(){ for (a of [1]) {} const a = 1; });
$e(function(){ const a = 1; for (a of [1]) {} });
$e(function(){ for (a in {x:1}) {} const a = 1; });
$e(function(){ (() => { a = $p('rhs'); })(); const a = 1; });
$e(function(){ const a = 1; (() => { a = $p('rhs'); })(); });
$e(function(){ const f = () => { a = 1; }; const a = 1; f(); });
$e(function(){ (() => () => { a++; })()(); const a = 1; });
$e(function(){ eval('a = 1'); const a = 1; });
$e(function(){ const a = 1; eval('a = $p("rhs")'); });
$e(function(){ switch (1) { case 0: const a = 1; case 1: a = 2; } });
$e(function(){ for (const a = 0; a < 2; a++) { $p('in'); } });
$e(function(){ for (const a of [1,2]) { $p('in'); a = 3; } });
$e(function(){ const f = function g(){ g = 1; return typeof g; }; return f(); });
$e(function(){ 'use strict'; const f = function g(){ g = $p('rhs'); }; f(); });
$e(function(){ class A { static x = (A = 1); } });
$e(function(){ class A { static f(){ A = $p('rhs'); } } A.f(); });
$e(function(){ class A { [A = 1](){} } });
$e(function(){ a1 = 1; }); const a1 = 2; $e(function(){ a1 = $p('rhs'); });;
$e(function(){ let a = (a = 1); });
$e(function(x = (y = 1), y){ return y; });
$e(function(){ for (let i = 0; i < 2; i++) { if (i) a = 1; $p(i); } const a = 1; });
$e(function(){ try { a = 1; } catch (e) { $p(e.name); } const a = 5; try { a = 1; } catch (e) { $p(e.name); } return a; });
print(out.join('\n'));
