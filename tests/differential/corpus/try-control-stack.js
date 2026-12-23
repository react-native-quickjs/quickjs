// what a drop, a return and a break take off the control stack: handlers of unused exceptions, finally bodies left by a return, loops
var log = [];
function th(v) { throw v; }
function t(name, f) { var r; try { r = f(); } catch (e) { r = 'threw ' + (e instanceof Error ? e.name : String(e)); } log.push(name + ': ' + r); }
t('unused', function () { try { try { th('x'); } catch { } th('A'); } catch (e) { return 'caught ' + e; } });
t('unused-finally', function () { var s = ''; try { try { try { th('x'); } catch { } th('A'); } finally { s += 'fin '; } } catch (e) { return s + e; } });
t('unused-loop', function () { for (var x of [1, 2]) { try { th('x'); } catch { } if (x > 1) return 'r' + x; } });
t('unused-in-loop', function () { try { for (var i = 0; i < 3; i++) { try { JSON.parse('{'); } catch { } } return JSON.parse('['); } catch { } throw 'end'; });
t('unused-twice', function () { var s = ''; try { try { th(1); } catch { s += 'a'; } try { th(2); } catch { s += 'b'; } try { try { th(3); } catch { s += 'c'; } th(4); } catch { s += 'd'; } th(5); } catch (e) { return s + e; } });
t('unused-nested-loops', function () { var s = ''; try { for (var i = 0; i < 2; i++) for (var j of [1, 2]) { try { if (j > i) th(j); s += '.'; } catch { s += i + '' + j; } } th('z'); } catch (e) { return s + e; } });
t('unused-catch-loops', function () { try { try { th('x'); } catch { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) ; } th('A'); } catch (e) { return 'caught ' + e; } });
t('return-in-finally', function () { var s = ''; function f() { try { try { } finally { return 'r'; } } finally { s += 'f '; } } return f() + s; });
t('return-over-return', function () { var s = ''; function f() { try { try { return 'a'; } finally { return 'b'; } } finally { s += 'f '; } } return f() + s; });
t('return-over-throw', function () { var s = ''; function f() { try { try { th('a'); } finally { return 'b'; } } catch (e) { s += 'no'; } finally { s += 'f '; } } return f() + s; });
t('three-finally', function () { var s = ''; function f() { try { try { try { th(1); } finally { s += 1; return 'x'; } } finally { s += 2; return 'y'; } } finally { s += 3; } } return f() + s; });
t('finally-in-finally', function () { var s = ''; function f() { try { } finally { try { s += 1; } finally { try { return 'r'; } finally { s += 2; } } } } return f() + s; });
t('finally-return-loop', function () { var s = ''; function f() { for (var x of [1, 2]) { try { s += x; } finally { return 'r'; } } } return f() + s; });
t('finally-loop-return', function () { var s = ''; function f() { try { try { } finally { for (var x of [1, 2]) return 'r' + x; } } finally { s += 'f'; } } return f() + s; });
t('finally-continue', function () { var s = ''; for (var i = 0; i < 300; i++) { try { try { if (i & 1) return s; } finally { s += '.'; continue; } } finally { if (i == 299) s = s.length; } } return s; });
t('closes', function () { var s = ''; function it() { return { [Symbol.iterator]() { return this; }, next() { return { value: 1, done: false }; }, return() { s += 'close '; return {}; } }; }
  function f() { for (var x of it()) { try { for (var y of it()) { try { return 'r'; } finally { s += 'in '; } } } finally { s += 'out '; return 'q'; } } } return f() + s; });
t('after', function () { var n = 0; function f() { try { try { } finally { return; } } catch (e) { n++; } } f(); f(); try { f(); th('late'); } catch (e) { return e + n; } });
function* g(s) { try { try { yield 1; } finally { return yield 2; } } finally { s.push('f'); } }
t('generator', function () { var s = [], i = g(s), r = []; r.push(i.next().value, i.return('z').value, i.next('w').value, i.next().done); return r.join() + s; });
async function rows() {
  var s = '', n = 0;
  function it() { return { [Symbol.asyncIterator]() { return this; }, next() { return Promise.resolve({ value: ++n, done: n > 5 }); }, return() { s += 'close '; return Promise.resolve({}); } }; }
  async function a() { try { for await (var x of it()) return 'r' + x; } finally { s += 'f1 '; } }
  async function b() { try { for await (var x of it()) { try { return 'r'; } finally { return 'q' + x; } } } finally { s += 'f2 '; } }
  async function c() { try { for await (var x of it()) { try { th('x'); } catch { } if (x > 3) return 'r' + x; } } finally { s += 'f3 '; } }
  async function d() { for await (var x of { [Symbol.asyncIterator]() { return this; }, next() { return { value: 1 }; }, return() { s += 'once '; throw 'bad'; } }) return 1; }
  log.push('await: ' + await a() + ' ' + await b() + ' ' + await c());
  try { await d(); } catch (e) { s += e; }
  log.push(s);
}
rows().then(function () { print(log.join('\n')); }, function (e) { print('failed ' + e); });
