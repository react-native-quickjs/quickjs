// A rest parameter that is only spread into a call: the call gets exactly the arguments, with none, with array iteration
// patched (the spread then runs the patched iterator on a real array), and after an exit between the rest and the call.
function fwd(f, ...a) { return f(...a); }
function lead(f, x, ...a) { return f(x, ...a); }
function viaField(o, f, ...a) { const v = o.p; return f(v, ...a); }
function show() { return arguments.length + ":" + Array.prototype.join.call(arguments, ","); }

const out = [];
for (let i = 0; i < 3000; i++) {
  out.push(fwd(show, i, i + 1));
  out.push(lead(show, "x", i));
  out.push(viaField({ p: i }, show, "y"));
}
out.push(fwd(show));
out.push(lead(show));
out.push(viaField({ q: 1, p: "shape" }, show, 1, 2));
out.push(viaField(Object.create({ p: "proto" }), show));

const orig = Array.prototype[Symbol.iterator];
let seen = null;
Array.prototype[Symbol.iterator] = function* () { seen = this; yield "patched"; yield this.length; };
out.push(fwd(show, 1, 2, 3));
out.push(lead(show, "x", 4, 5));
Array.prototype[Symbol.iterator] = orig;
out.push(fwd(show, 6, 7));
out.push(String(Array.isArray(seen)) + ":" + seen.join(","));

console.log(out.slice(0, 3).join("|"));
console.log(out.slice(-11).join("|"));
console.log(out.length);
