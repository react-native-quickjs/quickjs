// direct eval in functions with parameter expressions: the parameters have a scope of their own, which ends the chain of links
var log = [];
var filler = 'text that makes the file long enough for its packed form to be the smaller one, whatever the names in it are, text text text';
function t(name, f) { var r; try { r = f(); } catch (e) { r = 'threw ' + e.name; } log.push(name + ': ' + r); }
t('default', function () { function b(a = 4) { return eval('a'); } return b() + b(5); });
t('body', function () { function b(a = 4) { var c = 1; return eval('a + c'); } return b(); });
t('shadow', function () { function b(a = 4) { var a; return eval('a') + '' + eval('a = 9; a'); } return b(); });
t('closure', function () { function b(a = 4, g = () => a) { var a = 5; return eval('a') + '' + g() + eval('g()'); } return b(); });
t('in-default', function () { function b(a = eval('var z = 3; z'), c = z) { return a + '' + c + typeof z; } return b(); });
t('pattern', function () { function b({ a, c = a } = { a: 2 }, ...r) { return eval('a + c + r.length'); } return b() + b({ a: 1 }, 7, 8); });
t('arrow', function () { const b = (a = 4) => eval('a'); return b() + b(1); });
t('block', function () { function b(a = 1) { { let a = 2; { const c = 3; return eval('a + c'); } } } return b(); });
t('nested', function () { function b(a = 1) { return function (d = 2) { return eval('a + d'); }; } return b(5)(); });
t('arguments', function () { function b(a = 1) { return eval('arguments.length + a'); } return b(3, 4); });
print(log.join('\n') + filler.length);
