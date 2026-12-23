// A function declared in a block makes no `var` when a later let, const or
// class of its name in an enclosing block would clash with it.
var out = [];
function $p(x) { out.push(String(x)); return x; }
function $e(f) { try { $p(f()); } catch (e) { $p(e.name); } }
$e(function(){ { { function b(){} } const b = 1; } return typeof b; });
$e(function(){ { { function b(){} } let b = 1; } return typeof b; });
$e(function(){ { { function b(){} } class b{} } return typeof b; });
$e(function(){ { { function b(){} } let [b] = [1]; } return typeof b; });
$e(function(){ { { function b(){return 1} } function b(){return 2} } return b(); });
$e(function(){ { { function b(){return 1} } async function b(){} } return typeof b; });
$e(function(){ { function b(){} } let b = 1; return typeof b; });
$e(function(){ { function b(){} } { let b = 1; } return typeof b; });
$e(function(){ var b = 3; { { function b(){} } const b = 1; } return typeof b; });
$e(function(){ { { function b(){} } const b = 1; } var b; return typeof b; });
$e(function(){ { { function b(){} } const b = 1; } { function b(){return 5} } return b(); });
$e(function(){ { function b(){return 5} } { { function b(){return 6} } const b = 1; } return b(); });
$e(function(b){ { { function b(){} } const b = 1; } return typeof b; });
$e(function(){ switch(1){ case 1: { function b(){} } case 2: let b; } return typeof b; });
$e(function(){ switch(1){ case 0: let b; case 1: { function b(){} } } return typeof b; });
$e(function(){ { { { function b(){} } } let b; } return typeof b; });
$e(function(){ { { { function b(){} } let b; } let b; } return typeof b; });
$e(function(){ { if (1) function b(){} let b; } return typeof b; });
$e(function(){ { x: function b(){} } return typeof b; });
$e(function(){ try { throw 1 } catch (b) { { function b(){} } } return typeof b; });
$e(function(){ try { throw [1] } catch ([b]) { { function b(){} } } return typeof b; });
$e(function(){ for (let b of [1]) { { function b(){} } } return typeof b; });
$e(function(a = 1){ { { function b(){} } const b = 1; } return typeof b; });
$e(function(a = () => typeof b){ { { function b(){} } const b = 1; } return a(); });
$e(function(){ { { function b(){} } const b = 1; } return (() => typeof b)(); });
$e(function(){ { { function b(){} } const b = 1; } return eval('typeof b'); });
$e(function(){ eval('{ { function b(){} } const b = 1; }'); return typeof b; });
$e(function(){ eval('{ function b(){} } let b = 1;'); return typeof b; });
$e(function(){ { { function arguments(){} } let arguments; } return typeof arguments; });
$e(function(){ { { function b1(){} function b2(){} function b3(){} } let b2; } return typeof b1 + typeof b2 + typeof b3; });
$e(function(){ { { function b(){return 1} b = 3; } const b = 1; } return typeof b; });
$e(function(){ { { async function b(){} } const b = 1; } return typeof b; });
$e(function(){ 'use strict'; { { function b(){} } const b = 1; } return typeof b; });
print(out.join('\n'));
