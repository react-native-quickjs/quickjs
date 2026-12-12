/* A prototype accessor redefined with `{writable: true}` alone becomes a data property holding undefined. A cached read of the
 * accessor through the prototype, and RegExp.prototype.flags reading the flag accessors, must see the data property after the
 * change, never the old getter.
 */
var proto = { get x() { return 1; } };
var o = Object.create(proto);
function readX(v) { return v.x; }
var sum = 0;
for (var i = 0; i < 2000; i++) sum += readX(o);
Object.defineProperty(proto, 'x', { writable: true });
console.log(sum, readX(o), Object.getOwnPropertyDescriptor(proto, 'x').writable);

var r = /a/g;
var before = '';
for (var j = 0; j < 2000; j++) before = r.flags + ':' + 'aaa'.match(r).length;
Object.defineProperty(RegExp.prototype, 'global', { writable: true });
console.log(before, JSON.stringify(r.flags), 'aaa'.match(r).length);
