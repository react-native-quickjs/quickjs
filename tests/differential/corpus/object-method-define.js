// Methods of object literals: names that repeat, accessors, computed names and __proto__ next to methods, enumeration order, attributes, names and home objects.
var out = [];
function show(o) { out.push(Reflect.ownKeys(o).map(function (k) { var d = Object.getOwnPropertyDescriptor(o, k); return String(k) + (d.writable ? 'w' : '') + (d.enumerable ? 'e' : '') + (d.configurable ? 'c' : '') + (typeof d.value === 'function' ? ':' + d.value.name + d.value.length : d.get ? ':get' : ':' + typeof d.value); }).join(' ')); }
function mk(x) { return { a() { return x; }, b(p, q) { return p + q + x; }, a(z) { return 'second' + x; }, 3() { return 3; }, get c() { return x; }, c() { return 'c'; }, d: 1, d() { return super.toString === Object.prototype.toString; }, ['e' + x](y) { return y; }, *g() { yield x; }, async h() {}, '__proto__'() { return 'own'; }, constructor() {}, 'with space'() {} }; }
for (var i = 0; i < 40; i++) { var o = mk(i % 3); if (i > 36) { show(o); out.push(o.a(), o.b(1, 2), o.c(), o.d(), o['e' + i % 3](5), o.g().next().value, o.__proto__(), Object.keys(o).join()); } }
var p = { __proto__: { m() { return 'base'; } }, m() { return 'over ' + super.m(); }, n() { return super.m; } };
show(p); out.push(p.m(), typeof p.n());
var q = { x() {}, ...{ y() {}, x: 2 }, y() { return 'last'; } }; show(q); out.push(q.y());
var many = []; for (i = 0; i < 60; i++) many.push('m' + i + '() { return ' + i + '; }');
var f = new Function('return {' + many.join(',') + '}'); for (i = 0; i < 5; i++) o = f(); show(o); out.push(o.m59() + o.m0());
class A { static s() { return 1; } t() { return this.s; } s = 4; } show(A); show(A.prototype); out.push(new A().t());
print(out.join('\n'));
