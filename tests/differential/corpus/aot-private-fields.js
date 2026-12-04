/*
 * Differential corpus: private fields read, written, defined and added in compiled code.
 *
 * Covers declared and initialised #fields, a subclass that adds its own after
 * super(), public class fields, a private getter path, and a brand check that
 * throws for an object without the field.
 */
class V { #x; #y; #z; constructor(x, y, z) { this.#x = x; this.#y = y; this.#z = z; } sum() { return this.#x + this.#y + this.#z; } }
class W extends V { #w = 4; constructor(a) { super(a, a, a); } w() { return this.#w + this.sum(); } }
let s = 0;
for (let i = 0; i < 200000; i++) { s += new V(i, 1, 2).sum(); if (i % 3 == 0) s += new W(i).w(); }
print(s);
try { V.prototype.sum.call({}); } catch (e) { print(e.constructor.name); }
class P { #a = 1; b = 2; static k = 3; constructor(x) { this.x = x; } get a() { return this.#a; } sum() { return this.#a + this.b + this.x; } }
class Q extends P { #c = 4; d = 5; constructor(x) { super(x); } tot() { return this.#c + this.d + super.sum(); } }
let t = 0;
for (let i = 0; i < 200000; i++) { t += new P(i).sum(); if (i % 2) t += new Q(i).tot(); }
print(t, P.k, new Q(1).a);
