// Names resolved through a function with a large variable table: a name the table lacks, one it has in an outer block, a with object and eval.
function big(arg) {
  var v0 = 0; var v1 = 1; var v2 = 2; var v3 = 3; var v4 = 4; var v5 = 5; var v6 = 6; var v7 = 7; var v8 = 8; var v9 = 9; var v10 = 10; var v11 = 11; var v12 = 12; var v13 = 13; var v14 = 14; var v15 = 15; var v16 = 16; var v17 = 17; var v18 = 18; var v19 = 19; var v20 = 20; var v21 = 21; var v22 = 22; var v23 = 23; var v24 = 24; var v25 = 25; var v26 = 26; var v27 = 27; var v28 = 28; var v29 = 29; var v30 = 30; var v31 = 31; var v32 = 32; var v33 = 33; var v34 = 34; var v35 = 35; var v36 = 36; var v37 = 37; var v38 = 38; var v39 = 39;
  let l0 = 0; let l1 = 1; let l2 = 2; let l3 = 3; let l4 = 4; let l5 = 5; let l6 = 6; let l7 = 7; let l8 = 8; let l9 = 9; let l10 = 10; let l11 = 11; let l12 = 12; let l13 = 13; let l14 = 14; let l15 = 15; let l16 = 16; let l17 = 17; let l18 = 18; let l19 = 19; let l20 = 20; let l21 = 21; let l22 = 22; let l23 = 23; let l24 = 24; let l25 = 25; let l26 = 26; let l27 = 27; let l28 = 28; let l29 = 29; let l30 = 30; let l31 = 31; let l32 = 32; let l33 = 33; let l34 = 34; let l35 = 35; let l36 = 36; let l37 = 37; let l38 = 38; let l39 = 39;
  var out = [];
  out.push(v39 + l39, typeof undeclared, typeof Math, arguments.length);
  { let l5 = "inner"; out.push(l5, (function () { return l5 + v5 + typeof nothing; })()); }
  with ({ v7: "w", extra: 1 }) { out.push(v7, extra, (function () { return v7 + l7; })()); }
  out.push(eval("v3 + l3 + arg"));
  function inner() { return [v0, l0, typeof missing, arguments.length]; }
  out.push(inner(1, 2).join("/"));
  var f = function self() { return typeof self; };
  out.push(f());
  return out.join(",");
}
print(big("a"));
print(big("b"));
