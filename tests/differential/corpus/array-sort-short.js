// Short arrays: the order, the comparator's calls, and an array or a comparator that changes under the sort.
const fmt = (v) => Array.isArray(v) ? '[' + Array.from({ length: v.length }, (_, i) => (i in v ? fmt(v[i]) : 'hole')).join() + ']' : typeof v === 'string' ? v : typeof v === 'object' && v !== null ? JSON.stringify(v) : String(v);
const say = (...v) => print(v.map(fmt).join(' '));
function rnd(seed) { let s = seed; return () => (s = (s * 1103515245 + 12345) & 0x7fffffff) >>> 8; }
const r = rnd(7);
for (const n of [0, 1, 2, 3, 4, 5, 6, 7, 9, 16, 31, 32]) {
  for (let k = 0; k < 6; k++) {
    const a = Array.from({ length: n }, (_, i) => ({ v: r() % (k + 2) * (k & 1 ? 1 : 7), i }));
    const log = [];
    a.sort((x, y) => { log.push(x.i + ':' + y.i); return x.v - y.v; });
    let ok = true;
    for (let i = 1; i < n; i++) if (a[i - 1].v > a[i].v || (a[i - 1].v === a[i].v && a[i - 1].i > a[i].i)) ok = false;
    say(n, k, ok, a.map((x) => x.v + '.' + x.i).join(' '), log.length <= 40 ? log.join(' ') : log.length);
  }
}
for (const n of [33, 40, 100]) { const a = Array.from({ length: n }, (_, i) => ({ v: r() % 10, i })); a.sort((x, y) => y.v - x.v); say(a.map((x) => x.v + '.' + x.i).join(' ')); }
say([3, undefined, 1, , 'b', 10, null, undefined, 'a'].sort(), [3, undefined, 1, , 2].sort((a, b) => b - a));
say([5, 1, 4].sort(() => 0), [5, 1, 4].sort(() => NaN), [5, 1, 4].sort(() => undefined), [5, 1, 4].sort((a, b) => a > b), ['b', 'a', 'B'].sort((a, b) => (a < b ? -1 : 1)));
say([1, 2, 3, 4].sort((a, b) => ({ valueOf: () => b - a })), [1n, 3n, 2n].map(String).sort((a, b) => b - a));
for (const [name, change] of Object.entries({
  shorter: (a) => { a.length = 1; }, longer: (a) => { a.push(99); }, hole: (a) => { delete a[1]; }, over: (a) => { a[0] = 'x'; a[2] = 'y'; }, named: (a) => { a.tag = 1; },
  odd: (a) => { Object.defineProperty(a, 1, { get() { return 'got'; }, set(v) { this.seen = v.n; }, configurable: true }); }, far: (a) => { a[50] = 1; delete a[50]; a.length = 4; }
})) {
  const a = [{ n: 4 }, { n: 2 }, { n: 3 }, { n: 1 }];
  let once = false;
  try { a.sort((x, y) => { if (!once) { once = true; change(a); } return x.n - y.n; }); } catch (e) { say(name, e.name); }
  say(name, a.length, JSON.stringify(a), a.seen, a.tag);
}
for (const at of [1, 2, 3, 5]) {
  const a = [{ n: 4 }, { n: 2 }, { n: 3 }, { n: 1 }, { n: 0 }];
  let c = 0;
  try { a.sort((x, y) => { if (++c === at) throw new RangeError('stop ' + at); return x.n - y.n; }); } catch (e) { say(e.message); }
  say(JSON.stringify(a));
}
const nested = [[3, 1, 2], [9, 7, 8], [6, 5, 4]];
say(JSON.stringify(nested.sort((a, b) => a.sort((x, y) => x - y)[0] - b.sort((x, y) => x - y)[0])));
for (const a of [Object.freeze([2, 1]), Object.freeze(['b', 'a', 'c'])]) try { a.sort((x, y) => (x < y ? -1 : 1)); say('sorted'); } catch (e) { say(e.name, a.join()); }
say(Array.prototype.sort.call({ length: 3, 0: 'c', 1: 'a', 2: 'b' }), [...'hello'].sort().join(''), Array.from(new Set([3, 1, 2])).sort((a, b) => a - b));
