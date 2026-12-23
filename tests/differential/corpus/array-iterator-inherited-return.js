// a `return` method every iterator inherits, reached before the array iterator's `next` has been looked up
var log = [], returns = 0;
Object.prototype.return = function () { returns++; return {}; };
function t(n, f) { returns = 0; try { log.push(n + ':' + f() + ':' + returns); } catch (e) { log.push(n + '!' + e.name + ':' + returns); } }
t('break', function () { for (var x of [1, 2, 3]) break; return x; });
t('return', function () { for (let x of [1, 2, 3]) return x; });
t('throw', function () { try { for (var x of [1, 2, 3]) throw 7; } catch (e) { return e; } });
t('end', function () { var s = 0; for (var x of [1, 2, 3]) s += x; return s; });
t('pattern', function () { var [a, b] = [1, 2]; return a + b; });
t('longer', function () { let [a, b] = [1, 2, 3]; return a + b; });
t('default', function () { const [a = 0, b] = [1, 2]; return a + b; });
t('string', function () { for (var x of 'abc') break; return x; });
t('set', function () { for (var x of new Set([4, 5])) break; return x; });
delete Object.prototype.return;
print(log.join('\n'));
