// At its declaration a block function's `var` takes the value that the block's
// variable has there, not a new closure.
var out = [];
function $p(x) { out.push(String(x)); return x; }
function $e(f) { try { $p(f()); } catch (e) { $p(e.name); } }
$e(function(){ { b = 1; function b(){} } return typeof b; });
$e(function(){ { b++; function b(){} } return typeof b; });
$e(function(){ var x; { x = b; function b(){} } return x === b; });
$e(function(){ { b.z = 1; function b(){} } return b.z; });
$e(function(){ { function b(){return 1} b = 3; function b(){return 2} } return typeof b; });
$e(function(){ eval('{ b = 1; function b(){} }'); return typeof b; });
$e(function(){ switch(1){ case 1: b = 5; case 2: function b(){} } return typeof b; });
$e(function(){ if (1) function b(){} return typeof b; });
$e(function(){ { function b(){return 1} function b(){return 2} } return b(); });
$e(function(){ { { function b(){return 1} function b(){return 2} } let b; } return typeof b; });
$e(function(){ switch(1){ case 1: function b(){return 1} case 2: function b(){return 2} } return b(); });
print(out.join('\n'));
