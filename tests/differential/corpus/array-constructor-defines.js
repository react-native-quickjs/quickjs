// the Array constructor defines its elements: neither a read-only index nor a setter of Array.prototype is asked
var log = '', sets = 0;
class Sub extends Array {}
function t(n, f) { var r; try { r = f(); } catch (e) { r = e.name; } log += n + ': ' + r + '\n'; }
Object.defineProperty(Array.prototype, 1, { configurable: true });
t('new', function () { return new Array(2, 3)[1]; });
t('call', function () { return Array(2, 3)[1]; });
t('subclass', function () { return new Sub(2, 3)[1]; });
t('of', function () { return Array.of(2, 3)[1]; });
delete Array.prototype[1];
Object.defineProperty(Array.prototype, 0, { configurable: true, set: function () { sets++; }, get: function () { return 'got'; } });
t('setter', function () { var a = new Array('x', 'y'), s = new Sub('p', 'q'); return a[0] + a.length + s[0] + s.length + sets; });
delete Array.prototype[0];
t('plain', function () { var a = new Array(1, 2.5, 'three', undefined, null); a.push(6); return a.length + ':' + a.join(); });
t('attributes', function () { return JSON.stringify(Object.getOwnPropertyDescriptor(new Array(7, 8), 0)); });
print(log);
