/*
 * Differential corpus: array destructuring into plain names.
 *
 * A pattern of plain identifiers copies a pristine array's elements without a try
 * record; anything else (a string, a Set, a generator, an iterator whose next()
 * throws, a patched Array.prototype[Symbol.iterator]) runs the full iterator
 * protocol, closing an unfinished iterator and leaving one whose next() threw.
 */
function f(x) { const [a, b] = x; return a + ":" + b; }
print(f([1, 2, 3]), f([1]), f("xy"), f(new Set([5, 6])));
let log = [];
function* g() { try { yield 1; yield 2; yield 3; } finally { log.push("closed"); } }
print(f(g()), log.join());
let it = { [Symbol.iterator]() { return { next() { throw new Error("boom"); }, return() { log.push("ret"); return {}; } }; } };
try { f(it); } catch (e) { print(e.message, log.join()); }
try { f(null); } catch (e) { print(e.constructor.name); }
let [p, q,] = [7, 8]; var [r] = [9]; print(p, q, r);
const saved = Array.prototype[Symbol.iterator];
Array.prototype[Symbol.iterator] = function* () { yield "patched"; };
const patched = f([1, 2]);
Array.prototype[Symbol.iterator] = saved;
print(patched);
function h(n) { const [mul, exp] = [n, n * 2]; return mul + exp; }
let s = 0; for (let i = 0; i < 100000; i++) s += h(i); print(s);
