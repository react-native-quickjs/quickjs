// An object literal in a second realm read by a compiled function. The literal's Object.prototype is the realm's own, so a
// layout bound to the main realm must not claim it: the entry check hands it to the generic body, and the answer is the same.
const out = typeof print === "function" ? print : console.log;
function lit(i) { const o = { a: i, b: i + 1, c: i + 2 }; return o.a + o.b + o.c; }
let s = 0;
if (typeof newRealm === "function") {
  // The same source in another realm: the function's bytecode (and digest) is the main one's, so the unit binds it there,
  // and that realm becomes the realm whose Object.prototype the literal layouts are built against.
  const f = newRealm().eval("(" + lit.toString() + ")");
  for (let i = 0; i < 3000; i++) s += f(i);
}
for (let i = 0; i < 3000; i++) s += lit(i);   // the main realm's literal: the layout does not match, the generic body answers
out(s);
