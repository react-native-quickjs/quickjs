// shift and pop on arrays of every kind, down to nothing and past it, and arrays that grow one element at a time.
const fmt = (v) => Array.isArray(v) ? '[' + Array.from({ length: v.length }, (_, i) => (i in v ? fmt(v[i]) : 'hole')).join() + ']' : typeof v === 'string' ? v : typeof v === 'object' && v !== null ? JSON.stringify(v) : String(v);
const say = (...v) => print(v.map(fmt).join(' '));
const show = (a) => JSON.stringify(a) + ' ' + a.length + ' ' + Object.keys(a).join();
for (const make of [() => [1, 2, 3], () => ['a', { b: 1 }, null], () => [1.5, 2, 3.5], () => [1, , 3], () => [, 1], () => Array(3), () => { const a = [1, 2]; a.length = 5; return a; }, () => { const a = [1, 2, 3]; a.x = 1; return a; },
  () => { class A extends Array {} return A.from([1, 2, 3]); }, () => Object.preventExtensions([1, 2, 3]), () => Array.from({ length: 40 }, (_, i) => i)]) {
  for (const op of ['shift', 'pop']) {
    const a = make(), out = [];
    for (let i = 0; i < 4; i++) out.push(String(a[op]()), a.length);
    say(op, out.join(), show(a));
    a.length < 3 && Object.isExtensible(a) && a.push(op, 'more');
    say(show(a));
  }
}
for (const a of [Object.freeze([1, 2]), Object.seal([1, 2]), Object.defineProperty([1, 2], 'length', { writable: false }), Object.freeze([])]) for (const op of ['shift', 'pop']) try { say(op, a[op](), show(a)); } catch (e) { say(op, e.name, show(a)); }
Array.prototype[1] = 'proto';
{ const a = [1, , 3]; say(a.shift(), show(a), a.pop(), show(a), a.pop(), a.pop(), show(a)); const b = [7, 8]; say(b.pop(), b[1], b.shift(), b[1], show(b)); }
delete Array.prototype[1];
const like = { length: 2, 0: 'x', 1: 'y' };
say(Array.prototype.shift.call(like), JSON.stringify(like), Array.prototype.pop.call(like), JSON.stringify(like), Array.prototype.pop.call(like), JSON.stringify(like));
const queue = []; let sum = 0;
for (let i = 0; i < 2000; i++) { queue.push({ i }, i); if (i % 3) sum += queue.shift().i ?? 0; if (i % 5 === 0) queue.pop(); if (typeof queue[0] === 'number') queue.shift(); }
say(sum, queue.length);
const lists = Array.from({ length: 9 }, () => []);
for (let n = 0; n < 9; n++) for (let i = 0; i < n; i++) { lists[n].push(i % 2 ? 'e' + i : { i }); lists[n][lists[n].length] = i / 2; }
say(JSON.stringify(lists));
