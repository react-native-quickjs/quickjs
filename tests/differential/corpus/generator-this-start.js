// A generator that uses `this` copies it before its first yield; creating one
// does that without running the body. Sloppy, strict, primitive and absent
// receivers, captured `this`, and generators that never run or run twice.
var out = [];
function p(x) { out.push(String(x)); }
var o = {
  n: 7,
  *plain() { p('in ' + this.n); yield this.n; return this.n + 1; },
  *none() { p('none ' + this.n); },
  *arrow() { var f = () => this.n; yield f(); this.n++; yield f(); },
  *many(a, b) { var x = a + b, y = x * 2, z = y + this.n; yield x; yield y; yield z; },
  *strict() { 'use strict'; yield typeof this; yield this === undefined; },
  *params(a = this.n) { yield a; },
};
function all(g) { var r = []; for (var v of g) r.push(v); return r.join(','); }
for (var i = 0; i < 50; i++) { p(all(o.plain())); p(all(o.none())); p(all(o.arrow())); p(all(o.many(i, 2))); p(all(o.params())); }
var s = o.strict, l = o.plain;
p(all(s())); p(all(s.call(5))); p(all(s.call('q'))); p(all(s.call(null)));
function* sloppy() { yield typeof this; yield this == null; yield Object.prototype.toString.call(this); }
p(all(sloppy.call(5))); p(all(sloppy.call('q'))); p(all(sloppy.call(o))); p(all(sloppy.call(true)));
var g = o.plain(); g = null;
var h = o.plain(); p(h.return(3).value); p(h.next().done);
var k = o.arrow(); k.next(); o = null; p(k.next().value); p(k.next().done);
function* outer(x) { yield* x.plain(); var r = yield* x.plain(); yield r; }
var q = { n: 1, plain: l }; p(all(outer(q)));
class C { #v = 4; *g() { yield this.#v; this.#v++; yield this.#v; } static *s() { yield this.name; } }
p(all(new C().g())); p(all(C.s()));
print(out.join('\n'));
