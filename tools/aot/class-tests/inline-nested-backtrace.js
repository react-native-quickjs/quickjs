// expect: fn=outer enters>0
// A callee inlined into its caller changes state and then throws: the stack the error
// carries lists the callee, its caller and the caller's caller, as in the interpreter.
function leaf(o, v) { o.a = v; return o.b.c; }
function mid(o, v) { return leaf(o, v) + 1; }
function outer(n, o) {
  var s = 0, i;
  for (i = 0; i < n; i++) s += mid(o, i);
  return s;
}
var acc = 0, i, out = [];
for (i = 0; i < 3000; i++) acc += outer(3, { a: 0, b: { c: 1 } });
function frames(s) { return String(s).split("\n").map(function (l) { return l.trim(); }).join(" | "); }
var o2 = { a: 0 };
try { outer(2, o2); } catch (e) { out.push(frames(e.stack)); }
try { outer(2, { a: 1, b: null }); } catch (e) { out.push(frames(e.stack)); }
print(acc, o2.a, out.join("\n"));
