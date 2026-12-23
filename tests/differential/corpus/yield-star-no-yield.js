// `yield*` of a generator whose body never yields: its value, order of effects,
// exceptions, captured variables and changed iteration protocols are those of a
// generator that is made, stepped once and finished.
var out = [];
function p(x) { out.push(String(x)); return x; }
function all(g) { var r = []; for (var v of g) r.push(v); return r.join(','); }
var o = {
  n: 1, fs: [],
  *ret(a, b) { this.n += a; return b === undefined ? this.n : b; },
  *none() { this.n++; },
  *fail(x) { p('fail ' + x); throw new RangeError('no ' + x); },
  *defs(a = p('a'), { b } = { b: p('b') }) { p('body ' + a + b); return a + b; },
  *badDef(a = (() => { throw new TypeError('def'); })()) { p('never'); },
  *close(x) { let v = x; this.fs.push(() => ++v); for (let i = 0; i < 2; i++) this.fs.push(() => v + i); return v; },
  *args() { arguments[0] = 5; return arguments.length + ':' + arguments[0]; },
  *loop(a) { for (const x of a) { if (x > 2) return x; } return -1; },
  *tryer(f) { try { return f(); } catch (e) { return 'caught ' + e.message; } finally { p('finally'); } },
  *rec(k) { return k === 0 ? 0 : k + (yield* o.rec(k - 1)); },
  *plainRec(k) { if (k > 0) { var g = o.plainRec(k - 1), r = g.next(); return r.value + 1; } return 0; },
  *yielding(a) { yield a; return a + 1; },
};
function* run(i) {
  p(yield* o.ret(i, undefined)); p(yield* o.ret(1, 'v' + i)); p(yield* o.none());
  try { yield* o.fail(i); } catch (e) { p(e.name + e.message); }
  p(yield* o.defs()); p(yield* o.defs(1, { b: 2 }));
  try { yield* o.badDef(); } catch (e) { p(e.message); }
  p(yield* o.close(i)); p(yield* o.args(1, 2)); p(yield* o.loop([1, 2, 3, 4])); p(yield* o.loop([]));
  p(yield* o.tryer(() => i)); p(yield* o.tryer(() => { throw new Error('t' + i); }));
  p(yield* o.rec(3)); p(yield* o.plainRec(3));
  var a = [yield* o.ret(1, 7), i, yield* o.yielding(i), (yield* o.ret(0, 2)) + (yield* o.ret(0, 3))];
  p(a.join('|'));
  x: for (var k = 0; k < 3; k++) { if (yield* o.ret(0, k === 1)) break x; yield 'k' + k; }
  return yield* o.ret(0, 'end');
}
for (var i = 0; i < 30; i++) { p(all(run(i))); p(o.fs.map(f => f()).join(',')); o.fs = []; }
// a generator that is running, one that is kept, and sloppy receivers
function* self() { return typeof this; }
function* strictSelf() { 'use strict'; return typeof this; }
var h = { self, strictSelf };
Number.prototype.self = self; Number.prototype.strictSelf = strictSelf;
function* recv(n) { return [yield* h.self(), yield* n.self(), yield* n.strictSelf()].join(); }
for (var i = 0; i < 5; i++) p(recv(5).next().value);
// finished, returned and thrown into around such a delegation
function* outer() { try { p(yield* o.ret(1, 'x')); yield 1; p('not here'); } finally { p(yield* o.ret(1, 'cleanup')); } }
var g = outer(); g.next(); p(JSON.stringify(g.return(9))); g = outer(); g.next(); try { g.throw(new Error('in')); } catch (e) { p(e.message); }
// the protocol changed: every step is seen
function log(g) { try { p(all(g)); } catch (e) { p(e.name + ': ' + e.message.slice(0, 3)); } }
function* one() { return yield* o.ret(1, 'r'); }
log(one());
o.ret.prototype.next = function (v) { p('own next'); return { done: true, value: 'changed' }; }; p(one().next().value);
delete o.ret.prototype.next; p(one().next().value);
o.ret.prototype = null; p(one().next().value);
o.ret.prototype = { [Symbol.iterator]() { p('iter'); return [4, 5][Symbol.iterator](); } }; log(one());
var GP = Object.getPrototypeOf(function* () {}).prototype, next = GP.next;
o.ret.prototype = Object.create(GP); p(one().next().value);
GP.next = function (v) { p('patched'); return next.call(this, v); }; var r = one(); p(next.call(r).value); GP.next = next; p(one().next().value);
var IP = Object.getPrototypeOf(GP), it = IP[Symbol.iterator];
Object.defineProperty(IP, Symbol.iterator, { value: function () { p('it'); return it.call(this); }, configurable: true, writable: true });
p(one().next().value); Object.defineProperty(IP, Symbol.iterator, { value: it }); p(one().next().value);
print(out.join('\n'));
