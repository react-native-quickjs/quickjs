// Short appends to a string that other places also hold, or that another width, a symbol's description, a map key or a slice is made of.
var out = [], keep = [], m = new Map(), i, s = '', t, u;
function add(p, q) { p += q; return p + '|' + arguments[0] + '|' + arguments.length; }
function two(p) { var a = p, b; a += 'x'; b = a; a += 'y'; b += 'z'; a += b; return a + ',' + b + ',' + p; }
function own(p) { p += 'q'; arguments[0] += 'r'; return p + arguments[0]; }
for (i = 0; i < 300; i++) { s += String.fromCharCode(97 + i % 26); if (i % 37 === 0) { keep.push(s); m.set(s, i); } t = s; t += '!'; if (i % 41 === 0) out.push(t.length + t.slice(-3) + s.slice(-2)); }
out.push(s.length, keep.map(function (k) { return k.length + ':' + m.get(k) + ':' + m.has(k + ''); }).join(), add('ab', 'c'), add(s.slice(3, 40), 'd'), two('p'), two(s.slice(0, 20)), own('w'));
u = s.slice(5, 60); t = u; t += 'k'; out.push(u.length, t.length, s.slice(5, 60) === u);
u = 'a'; for (i = 0; i < 40; i++) { u += i === 20 ? '\u0416' : 'b'; } out.push(u, u.length);
u = '\u0416'; for (i = 0; i < 20; i++) u += 'c'; out.push(u); u = ''; for (i = 0; i < 20; i++) { u += ''; u += i; u += true; u += null; } out.push(u);
var o = { k: 'v' }; for (i = 0; i < 30; i++) { t = o.k; t += 'a'; if (i % 3 === 0) o.k = t; o['n' + t] = i; } out.push(JSON.stringify(o));
u = 'h'; for (i = 0; i < 25; i++) { u += u.length > 16 ? 'z' : u; m.set(u, i); } out.push(u.length, m.get(u), m.get(u.slice(0, -1)));
(function (a) { var f = function () { return a; }; for (var j = 0; j < 20; j++) { var b = a; a += 'e'; if (b.length + 1 !== a.length) out.push('bad ' + j); } out.push(f(), b); })('st');
var tt = (x) => { let r = ''; for (const c of x) { r += c; r += c; } return r; }; out.push(tt('hello'), tt(tt('ab')));
print(out.join('\n'));
