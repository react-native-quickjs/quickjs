// Source that ends inside a keyword right after '(' is a syntax error, and the arrow check reads no byte past its end.
var srcs = ['x = (t', 'x = (fun', '(n', 'f((typeo', '(c'];
for (var i = 0; i < srcs.length; i++) {
  try { eval(srcs[i]); print('parsed', srcs[i]); } catch (e) { print(srcs[i], e instanceof SyntaxError); }
}
