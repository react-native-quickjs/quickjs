// Object.assign between plain objects: an empty target, a target with its own properties, setters and read-only names on the prototype chain, accessors and
// non-enumerable properties on the source, integer and symbol keys, and the order of the result.
function show(o) { var k, r = []; for (k in o) r.push(k + '=' + o[k]); return r.join(','); }
function make(i) { var o = { id: i, name: 'n' + i, flag: (i & 1) === 0 }; if (i % 3 === 0) o.extra = i * 2; return o; }
var i, h = 0, o, r, t;
for (i = 0; i < 300; i++) { r = Object.assign({}, make(i), make(i + 1)); h = (h * 31 + r.id + (r.extra || 0)) | 0; }
print('hash', h, show(Object.assign({}, make(3), make(4))));
// the target's own properties: writable, read-only, non-enumerable, accessor
t = { id: 0 }; Object.defineProperty(t, 'name', { value: 'ro', writable: false, enumerable: true, configurable: true });
try { Object.assign(t, make(5)); } catch (e) { print('ro', e.constructor === TypeError, t.id, t.name); }
t = { id: 0 }; Object.defineProperty(t, 'name', { value: 'hid', writable: true, enumerable: false, configurable: true });
Object.assign(t, make(6)); print('hidden', show(t), Object.getOwnPropertyDescriptor(t, 'name').enumerable);
var log = [];
t = { set name(v) { log.push('set ' + v); } }; Object.assign(t, make(7)); print('setter', log.join('|'), show(t));
// prototype chain: a setter, a read-only property, a plain value
function P() {} Object.defineProperty(P.prototype, 'flag', { set: function (v) { log.push('proto set ' + v); }, get: function () { return 'g'; }, configurable: true });
t = new P(); Object.assign(t, make(8)); print('protosetter', log.join('|'), show(t));
function Q() {} Object.defineProperty(Q.prototype, 'id', { value: 'fixed', writable: false, configurable: true });
t = new Q(); try { Object.assign(t, make(9)); } catch (e) { print('protoro', e.constructor === TypeError, t.id, show(t)); }
function R2() {} R2.prototype.id = 'inherited'; t = new R2(); Object.assign(t, make(10)); print('protoval', show(t), t.hasOwnProperty('id'));
// the source: accessors, non-enumerable properties, integer and symbol keys, deleted properties
var src = make(11); Object.defineProperty(src, 'acc', { get: function () { log.push('get acc'); return 5; }, enumerable: true });
log = []; r = Object.assign({}, src); print('getter', log.join('|'), show(r));
src = make(12); Object.defineProperty(src, 'hid', { value: 1, enumerable: false }); print('nonenum', show(Object.assign({}, src)));
src = make(13); src[2] = 'two'; src[1] = 'one'; var sy = Symbol('s'); src[sy] = 'sym'; r = Object.assign({}, src);
print('keys', Object.keys(r).join(','), r[sy], Object.getOwnPropertySymbols(r).length);
src = make(14); delete src.name; src.name = 'again'; print('deleted', show(Object.assign({}, src)));
// frozen and non-extensible targets, the same object, strings and null sources
t = Object.freeze({ id: 1 }); try { Object.assign(t, make(15)); } catch (e) { print('frozen', e.constructor === TypeError); }
t = Object.preventExtensions({ id: 1 }); try { Object.assign(t, make(16)); } catch (e) { print('noext', e.constructor === TypeError, t.id); }
t = make(17); print('self', show(Object.assign(t, t)));
print('mixed', show(Object.assign({ z: 1 }, null, 'ab', undefined, make(18), 7)));
// a result shape that later grows
r = Object.assign({}, make(19)); r.more = 1; delete r.id; print('grown', show(r), show(Object.assign({}, make(19))));
