// loops nested in a try, a catch or a finally: a handler ends with its try, and an exception held across loops stays a value
var log = [];
function t(name, f) { var r; try { r = f(); } catch (e) { r = 'threw ' + (e instanceof Error ? e.message : String(e)); } log.push(name + ': ' + r); }
t('for-for', function () { var n = 0, k = 0; try { for (var q = 0; q < 2; q++) { for (var j = 0; j < 2; j++) k++; } } catch (e) { n++; } if (n < 3) throw new Error('n' + n); return 'returned'; });
t('three', function () { var n = 0, k = 0; try { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) for (var c = 0; c < 2; c++) k++; } catch (e) { n++; } if (n < 3) throw new Error('n' + n + k); return 'returned'; });
t('of-for', function () { var n = 0, k = 0; try { for (var x of [1, 2]) { for (var j = 0; j < 2; j++) k++; } } catch (e) { n++; } if (n < 3) throw new Error('n' + n + k); });
t('of-of', function () { var n = 0, k = 0; try { for (var x of [1, 2]) for (var y of new Set([3, 4])) k += x * y; } catch (e) { n++; } if (n < 3) throw new Error('n' + n + k); });
t('in-while', function () { var n = 0, k = 0; try { for (var x in { p: 1, q: 2 }) { var j = 0; while (j < 2) { j++; k++; } } } catch (e) { n++; } if (n < 3) throw new Error('n' + n + k); });
t('twice', function () { var n = 0; for (var r = 0; r < 3; r++) { try { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) ; } catch (e) { n++; } } if (n < 3) throw new Error('n' + n); });
t('inner-throws', function () { var s = ''; for (var r = 0; r < 3; r++) { try { for (var a = 0; a < 3; a++) for (var b = 0; b < 3; b++) if (a * b == r) throw a + '' + b; } catch (e) { s += e + ','; } } return s; });
t('continue-label', function () { var s = ''; try { o: for (var a = 0; a < 3; a++) for (var b = 0; b < 3; b++) { if (b == 1) continue o; s += a + '' + b; } } catch (e) { s += 'c'; } if (s) throw s; });
t('break-label', function () { var s = ''; try { o: for (var a = 0; a < 3; a++) for (var b = 0; b < 3; b++) { if (a == 1) break o; s += a + '' + b; } } catch (e) { s += 'c'; } if (s) throw s; });
t('return-out', function () { try { for (var a = 0; a < 3; a++) for (var b = 0; b < 3; b++) if (a + b == 3) return a + '' + b; } catch (e) { return 'c'; } });
t('finally-loops', function () { var s = ''; try { try { throw 'x'; } finally { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) s += a + '' + b; } } catch (e) { return s + e; } });
t('finally-break', function () { var s = ''; l: { try { throw 'x'; } finally { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) s += a; break l; } } throw s; });
t('finally-return', function () { var s = 0; try { return 'v'; } finally { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) s++; if (s != 4) throw s; } });
t('finally-in-loops', function () { var s = ''; for (var r = 0; r < 2; r++) for (var q = 0; q < 2; q++) { try { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) if (a & b) continue; } finally { s += r + '' + q; } } throw s; });
t('catch-loops', function () { var s = ''; try { throw 'x'; } catch (e) { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) s += e + a + b; } throw s; });
t('nested-try', function () { var s = ''; try { for (var a = 0; a < 2; a++) { try { for (var b = 0; b < 2; b++) for (var c = 0; c < 2; c++) s += c; } catch (e) { s += 'i'; } if (a) throw 'late'; } } catch (e) { s += 'o' + e; } if (s.length < 60) throw s; });
t('of-in-finally', function () { var s = ''; try { for (var x of [1, 2]) { try { for (var y of [3, 4]) for (var z = 0; z < 2; z++) s += y; } finally { s += '|'; } } } catch (e) { s += 'c'; } throw s; });
function* g() { try { for (var a = 0; a < 2; a++) for (var b = 0; b < 2; b++) yield a + '' + b; } catch (e) { yield 'caught ' + e; } yield 'after'; }
t('generator', function () { var s = '', i = g(), r; while (!(r = i.next()).done) s += r.value + ','; i = g(); i.next(); s += i.throw('t').value; i = g(); for (r = 0; r < 5; r++) i.next(); try { i.throw('end'); } catch (e) { s += e; } return s; });
print(log.join('\n'));
