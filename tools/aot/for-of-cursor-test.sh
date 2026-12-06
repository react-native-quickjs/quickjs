#!/bin/bash
#
# for-of-cursor-test.sh -- for-of and array destructuring over an Array keep a cursor, not an iterator object.
#
# The loops run over pristine arrays long enough to be compiled; the same program then changes the array during the loop, adds `return` to the iterator
# prototypes, replaces Array.prototype[Symbol.iterator] and %ArrayIteratorPrototype%.next, and iterates holey arrays, array subclasses, proxies and
# non-arrays: the compiled run must print what the plain run prints.
#
#   tools/aot/for-of-cursor-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/for-of-cursor-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var out = [];
function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name + ':' + e.message; } }
function sumOf(a) { var s = 0, x; for (x of a) s += x; return s; }
function destr(a) { var [p, q, r] = a; return [p, q, r].join(','); }
function destrRest(a) { var [p, ...rest] = a; return p + ':' + rest.join('|'); }
function swap(a, b) { var t; [a, b] = [b, a]; return a + ',' + b; }
var LOG = [];
function run() {
  out.push(show(function () { return sumOf([1, 2, 3, 4]); }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { s += x; if (x === 2) break; } return s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { if (x === 2) continue; s += x; } return s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { s += x; if (x === 1) a.push(9); } return s; }));
  out.push(show(function () { var a = [1, 2, 3, 4], s = ''; for (var x of a) { s += x; if (x === 2) a.length = 2; } return s; }));
  out.push(show(function () { var a = [1, 2, 3, 4], s = ''; for (var x of a) { s += x; a.pop(); } return s; }));
  out.push(show(function () { var a = [1, , 3], s = ''; for (var x of a) s += String(x); return s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { s += x; if (x === 1) delete a[1]; } return s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; Object.defineProperty(a, 1, { get: function () { return 'g'; } }); for (var x of a) s += x; return s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { s += x; if (x === 1) Object.defineProperty(a, 2, { get: function () { return 'G'; }, configurable: true }); } return s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { s += x; if (x === 2) throw new Error('boom'); } return s; }));
  out.push(show(function () { var s = ''; try { for (var x of [1, 2, 3]) { s += x; if (x === 2) throw new Error('b'); } } catch (e) { s += 'c'; } finally { s += 'f'; } return s; }));
  out.push(show(function () { var s = ''; outer: for (var x of [1, 2]) for (var y of [3, 4]) { s += x + '' + y; if (y === 3 && x === 2) break outer; } return s; }));
  out.push(show(function () { var s = ''; for (var x of [1, 2]) { for (var y of [3, 4]) { s += x + '' + y; if (y === 3) break; } } return s; }));
  out.push(show(function () { function f() { for (var x of [1, 2, 3]) if (x === 2) return x * 10; } return f(); }));
  out.push(show(function () { var a = [1, 2]; var s = ''; for (var x of a) for (var y of a) s += x + '' + y; return s; }));
  out.push(show(function () { var s = ''; for (var x of [[1, 2], [3, 4]]) { var [p, q] = x; s += p + q; } return s; }));
  out.push(show(function () { return destr([1, 2]) + '|' + destr([1, 2, 3, 4]) + '|' + destr([]) + '|' + destr([, 5]); }));
  out.push(show(function () { return destrRest([1, 2, 3]) + '|' + destrRest([1]) + '|' + destrRest([]); }));
  out.push(show(function () { return swap(1, 2); }));
  out.push(show(function () { return destr(null); }));
  out.push(show(function () { return destr(5); }));
  out.push(show(function () { return destr('xyz') + '|' + destr(new Set([7, 8])) + '|' + destr({ [Symbol.iterator]: function* () { yield 1; yield 2; } }); }));
  out.push(show(function () { class A extends Array {} var a = A.from([1, 2, 3]); return sumOf(a) + ':' + destr(a); }));
  out.push(show(function () { var a = [1, 2, 3]; a.x = 1; return sumOf(a); }));
  out.push(show(function () { var a = [1, 2, 3]; Object.setPrototypeOf(a, { __proto__: Array.prototype }); return sumOf(a); }));
  out.push(show(function () { var a = [1, 2, 3]; a[Symbol.iterator] = function () { return [7, 8][Symbol.iterator](); }; return sumOf(a) + ':' + destr(a); }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; var o = Array.prototype[Symbol.iterator]; for (var x of a) { s += x; if (x === 1) Array.prototype[Symbol.iterator] = function () { return [9][Symbol.iterator](); }; } Array.prototype[Symbol.iterator] = o; return s + ':' + sumOf(a); }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; var AIP = Object.getPrototypeOf([][Symbol.iterator]()); var on = AIP.next; for (var x of a) { s += x; if (x === 1) AIP.next = function () { return { done: true }; }; } AIP.next = on; return s; }));
  out.push(show(function () {
    var AIP = Object.getPrototypeOf([][Symbol.iterator]()); var s = '';
    AIP.return = function () { s += 'R'; return {}; };
    for (var x of [1, 2, 3]) { s += x; if (x === 2) break; }
    try { for (var y of [1, 2]) { throw new Error('t'); } } catch (e) { s += 'c'; }
    delete AIP.return;
    return s;
  }));
  out.push(show(function () {
    var AIP = Object.getPrototypeOf([][Symbol.iterator]()); var s = '';
    for (var x of [1, 2, 3]) { s += x; if (x === 1) AIP.return = function () { s += 'R' + (typeof this.next) + Object.prototype.toString.call(this); return {}; }; if (x === 2) break; }
    delete AIP.return;
    return s;
  }));
  out.push(show(function () {
    var IP = Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]())); var s = '';
    for (var x of [1, 2, 3]) { s += x; if (x === 1) IP.return = function () { s += 'I'; return {}; }; if (x === 2) break; }
    delete IP.return;
    return s;
  }));
  out.push(show(function () {
    Object.prototype.return = function () { LOG.push('OR'); return {}; };
    var s = ''; for (var x of [1, 2]) { s += x; break; } delete Object.prototype.return; return s + LOG.join();
  }));
  out.push(show(function () { function* g() { for (var x of [1, 2, 3]) { var r = yield x; } return 'end'; } var it = g(), s = ''; var r = it.next(); while (!r.done) { s += r.value; r = it.next(); } return s + r.value; }));
  out.push(show(function () { function* g() { for (var x of [1, 2, 3]) yield x; } var it = g(); var a = it.next().value; it.return(); return a + ':' + JSON.stringify(it.next()); }));
  out.push(show(function () { function* g() { try { for (var x of [1, 2, 3]) yield x; } finally { LOG.push('fin'); } } var it = g(); it.next(); it.return(); return LOG.join(); }));
  out.push(show(function () { var s = ''; async function f() { for (var x of [1, 2]) { await null; s += x; } } f(); return s; }));
  out.push(show(function () { var a = []; for (var i = 0; i < 40; i++) a.push(i); var s = 0; for (var x of a) s += x; for (var y of a) { for (var z of [1, 2]) s += z; } return s; }));
  out.push(show(function () { var a = [1.5, 'a', null, undefined, {}, [1]], s = ''; for (var x of a) s += typeof x + ','; return s; }));
  out.push(show(function () { var s = ''; function f(a) { for (var x of a) { try { return x; } finally { s += 'F'; } } } return f([5, 6]) + s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { a = [9]; s += x; } return s; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (let x of a) { s += (function () { return x; })(); } return s; }));
  out.push(show(function () { var a = [3, 4], fs = []; for (let x of a) fs.push(function () { return x; }); return fs.map(function (f) { return f(); }).join(); }));
  out.push(show(function () { var s = ''; for (var i = 0; i < 3; i++) { var [a, b] = [i, i * 2]; s += a + b; } return s; }));
  out.push(show(function () { var m = new Map([[1, 2], [3, 4]]), s = ''; for (var [k, v] of m) s += k + v; return s; }));
  out.push(show(function () { var s = ''; for (var [k, v] of Object.entries({ a: 1, b: 2 })) s += k + v; return s; }));
  out.push(show(function () { var a = [1, 2, 3]; var [x, y] = a; a.length = 0; return x + ':' + y; }));
  out.push(show(function () { var [a = 5, b = 6] = [undefined, 7]; return a + ',' + b; }));
  out.push(show(function () { var o = { f: function () { return 1; } }; var [a, b] = [o.f(), o.f()]; return a + b; }));
  out.push(show(function () { var a = [1, 2, 3], s = ''; for (var x of a) { s += x; if (x === 3) { a.push(4); a.push(5); } } return s; }));
  out.push(show(function () { var a = new Array(5), s = 0; for (var x of a) s++; return s; }));
  out.push(show(function () { var a = [1, 2, 3]; Object.freeze(a); return sumOf(a); }));
  out.push(show(function () { var a = [1, 2, 3]; return [...a, ...a].length; }));
  out.push(show(function () { var p = new Proxy([1, 2, 3], {}); return sumOf(p); }));
}
for (var rep = 0; rep < 3; rep++) { out = []; run(); }
for (var i = 0; i < 2000; i++) { sumOf([1, 2, 3]); destr([1, 2]); swap(1, 2); }
out = []; run();
var text = out.join('\n'), hsh = 0, i2;
for (i2 = 0; i2 < text.length; i2++) hsh = (hsh * 31 + text.charCodeAt(i2)) | 0;
globalThis.result = hsh;
globalThis.dump = text;

JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   for-of cursor: result $(cat "$W/plain.txt")"
else
  echo "FAIL for-of cursor"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
