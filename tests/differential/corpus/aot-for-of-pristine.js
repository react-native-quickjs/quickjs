/*
 * Differential corpus: for-of over arrays while the array iterator is pristine.
 *
 * The fast start is taken only while Array.prototype[Symbol.iterator] and the
 * array iterator's next are the originals; a patched one, an own property and a
 * hole must give the interpreter's result. Output is printed only while the
 * originals are in place, because the node oracle's print iterates arrays.
 */
let a = [1, 2, 3], s = 0;
for (let r = 0; r < 100000; r++) for (const x of a) s += x;
print(s);
let h = [4, 5]; h.extra = 1; for (const x of h) s += x; print(s);
const saved = Array.prototype[Symbol.iterator];
Array.prototype[Symbol.iterator] = function* () { yield 100; };
for (const x of a) s += x;
Array.prototype[Symbol.iterator] = saved;
print(s);
const N = Object.getPrototypeOf([][Symbol.iterator]()); const on = N.next;
N.next = function () { const r = on.call(this); if (!r.done) r.value *= 10; return r; };
for (const x of a) s += x;
N.next = on;
print(s);
for (const x of [7, , 9]) s += x === undefined ? 1000 : x; print(s);
