// `s += x` may write into the string's own block only while nothing else holds it, and a function further up can hold it without a count.
// Each case makes a string, lets an outer function keep it, takes it away from its owner and appends to it in an inner function.
const ROUNDS = 3000, out = [];
let ballast = [];
function check(name, one) {
  let bad = 0, first = '';
  for (let i = 0; i < ROUNDS; i++) {
    const want = 'abcde' + i, got = one(i);
    if (got !== want) { bad++; first = first || got + ' for ' + want; }
    if (i % 700 === 0) ballast = [];   // young objects come and go
  }
  out.push(name + ' ' + bad + ' ' + first);
}
function g(o) { let s = o.s; o.s = null; s += 'X'; return s; }
function f(o) { const a = o.s; g(o); return a; }
const box = { s: null };
check('property', (i) => { box.s = 'abcde' + i; return f(box); });
function g2(q) { let s = q.pop(); s += 'X'; return s; }
function f2(q) { const a = q[q.length - 1]; g2(q); return a; }
const list = [];
check('pop', (i) => { list.push('abcde' + i); return f2(list); });
function g3(s) { let t = s; s = null; t += 'X'; t += 'YZ'; return t; }
function f3(i) { const a = 'abcde' + i; g3(a); return a; }
check('argument', f3);
function g4() { let s = this.s; this.s = undefined; for (let k = 0; k < 3; k++) s += k; return s; }
function f4(o) { const a = o.s; g4.call(o); return a; }
check('this', (i) => { box.s = 'abcde' + i; return f4(box); });
const map = new Map();
function g5(k) { let s = map.get(k); map.delete(k); s += 7; s += 1.5; s += true; return s; }
function f5(k) { const a = map.get(k); g5(k); return a; }
check('map', (i) => { map.set(1, 'abcde' + i); return f5(1); });
check('closure', (i) => {
  let s = 'abcde' + i;
  const take = () => { let t = s; s = ''; t += 'X'; return t; };
  const a = s; take(); return a;
});
function* walk(i) { let s = 'abc'; s += 'de'; s += i; yield s; s += 'X'; yield s; s += 'Y'; return s; }
check('generator', (i) => { const it = walk(i), a = it.next().value, b = it.next().value; it.next(); return b === a + 'X' ? a : b; });
function g6(o, n) { if (n > 0) return g6(o, n - 1); let s = o.s; o.s = null; s += 'X'; return s; }
function f6(o) { const a = o.s; const b = g6(o, 5); return b === a + 'X' ? a : b; }
check('deeper', (i) => { box.s = 'abcde' + i; return f6(box); });
function make(i) { let s = 'ab'; s += 'cd'; s += 'e'; s += i; return s; }
function g7(o) { let s = o.s; o.s = null; s += 'X'; return s; }
function f7(i) { const o = { s: make(i) }, a = o.s; ballast.push(o); g7(o); return a; }
check('young object', f7);
function twice(i) { let a = make(i), b = a; a += 'X'; b += 'Y'; return a.slice(0, -1) === b.slice(0, -1) && a !== b ? a.slice(0, -1) : a + b; }
check('two names', twice);
function keep(i) { let s = make(i); const seen = [s]; s += 'X'; seen.push(s); s += 'Y'; return seen[1] === seen[0] + 'X' && s === seen[1] + 'Y' ? seen[0] : seen.join(); }
check('kept on the way', keep);
check('callback', (i) => { let a = ''; ['abcde' + i].map((s) => { a = s; let t = s; s = 0; t += 'X'; return t; }); return a; });
check('number text', (i) => { const a = '' + i; const h = (n) => { let s = '' + n; s += 'X'; return s; }; h(i); return 'abcde' + a; });
check('text of an object', (i) => { let s = 'abcde' + i; const o = { toString() { const t = s; s = null; return t; } }; const a = s; const h = () => { let t = '' + o; t += 'X'; return t; }; h(); return a; });
{ // the right side runs code while it is turned into a string; the left one is wide or long, and only names of this call hold it
  let sink;
  const work = () => { for (let i = 0; i < 3000; i++) sink = { a: 't' + i, b: [i] }; };
  const wide = { toString() { work(); return '\u1235'; } }, prim = { [Symbol.toPrimitive]() { work(); return '\u1236'; } }, narrow = { valueOf() { work(); return 'xy'; } };
  const long = 'abcdefgh'.repeat(40), list = [{ toString() { work(); return '\u1237'; } }];
  const held = (name, start, one) => {
    let bad = 0, first = '';
    for (let i = 0; i < 40; i++) { const want = start + i, got = one(i); if (got !== want) { bad++; first = first || got.slice(-12); } }
    out.push(name + ' ' + bad + ' ' + first);
  };
  held('wide + object', '\u1234bcde', (i) => { const s = '\u1234bcde' + i; const t = s + wide; return t.length === s.length + 1 ? s : t; });
  held('wide += object', '\u1234bcde', (i) => { let s = '\u1234bcde' + i; const a = s; s += prim; s += wide; return s.length === a.length + 2 ? a : s; });
  held('wide + array', '\u1234bcde', (i) => { const s = '\u1234bcde' + i; const t = s + list; return t.length === s.length + 1 ? s : t; });
  held('long + object', long, (i) => { const s = long + i; const t = s + narrow; return t.length === s.length + 2 ? s : t; });
  held('wide concat', '\u1234bcde', (i) => { const s = '\u1234bcde' + i; const t = s.concat(wide, prim, 1, wide); return t === s + '\u1235\u12361\u1235' ? s : t; });
  held('concat of nothing', '\u1234bcde', (i) => { const s = '\u1234bcde' + i; const t = s.concat('', wide, 'z', 2); const u = s.concat({ toString() { work(); return ''; } }, wide); return t === s + '\u1235z2' && u === s + '\u1235' ? s : t; });
  held('concat of a held string', '\u1234bcde', (i) => { const s = '\u1234bcde' + i; const t = ''.concat({ toString() { return s; } }, wide, wide); return t === s + '\u1235\u1235' ? s : t; });
  held('template', '\u1234bcde', (i) => { const s = '\u1234bcde' + i; const t = `${s}${wide}${prim}`; return t.length === s.length + 2 ? s : t; });
}
{ // long accumulators, two at a time, and one that becomes a map key and a property name on the way
  let a = '', b = '', h = 0; const m = new Map(), names = {};
  for (let i = 0; i < 20000; i++) { a += i % 10; b += 'xy'; if (i % 4999 === 0) { m.set(a, i); names[b] = i; } }
  for (const [k, v] of m) h += k.length + v; for (const k in names) h += k.length + names[k];
  out.push('long ' + a.length + ' ' + b.length + ' ' + h + ' ' + a.slice(-12) + ' ' + b.slice(-5));
}
print(out.join('\n'));
