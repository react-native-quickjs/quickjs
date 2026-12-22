#!/bin/bash
#
# absent-element-test.sh -- reads of an index an array has no element at, and `new Array(n)` filled in order.
#
# Compiled code answers undefined for such a read, and stores at the end of the elements of an array whose length is larger, without the engine. Both must give the plain run's answer once an
# element is defined on Array.prototype or Object.prototype (a value or a getter), and for a holey, frozen, sealed, subclassed or re-prototyped array. Each guard of the two helpers is then taken
# out of the generated code in turn, and the output must change: the cases reach every one of them.
#
#   tools/aot/absent-element-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/absent-element-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function Table(n) { this.data = new Array(n); this.size = 0; }
Table.prototype = {
  find: function (i) { var e = this.data[i]; while (e && e.key !== i) e = e.next; return e; },
  put: function (i, v) {
    var e = this.find(i);
    if (!e) { e = { key: i, value: v, next: null }; this.data[i] = e; this.size++; }
    e.value = v;
    return e;
  },
  sum: function () { var s = 0, i; for (i = 0; i < this.data.length; i++) { var e = this.data[i]; if (e) s = (s + e.value) | 0; else s = (s + 1) | 0; } return s; }
};
function fill(n, k) { var t = new Table(n), i; for (i = 0; i < k; i++) t.put(i, i * 3); return t; }
function read(a, i) { var v = a[i]; return v === undefined ? 'u' : typeof v === 'object' ? 'o' + v.value : String(v); }
function store(a, i, v) { a[i] = v; return a.length; }
function show(a) { var s = a.length + ':', i; for (i = -1; i < 6; i++) s += read(a, i) + ','; return s; }
function attempt(f) { try { return f(); } catch (e) { return e.name; } }
function strictStore(a, i, v) { 'use strict'; a[i] = v; return a.length; }
var out = [], i, a;
for (i = 0; i < 400; i++) { var t = fill(40, 25); if (i % 100 === 0) out.push(t.sum() + ' ' + t.size + ' ' + t.data.length); }
for (i = 0; i < 4000; i++) { a = new Array(6); store(a, 0, 1); store(a, 1, 2); strictStore(a, 2, 3); read(a, i % 6); }
out.push(show(a));
if (!TRAIN) {
  var holes = [1, , 3]; out.push(show(holes));
  delete a[1]; out.push(show(a));
  out.push(read(a, '7') + read(a, 'length') + read(a, 1.5) + read(a, 4294967295));
  class Sub extends Array { get 4() { return 'sub'; } }
  var sub = new Sub(6); sub[0] = 1; out.push(show(sub));
  var np = [1]; Object.setPrototypeOf(np, { 3: 'np' }); out.push(show(np));
  var nul = [1]; Object.setPrototypeOf(nul, null); out.push(show(nul));
  var own = [1]; own.x = 1; out.push(show(own));
  var fz = new Array(4); fz[0] = 1; Object.freeze(fz);
  out.push(attempt(function () { return strictStore(fz, 1, 9); }) + show(fz));
  var ne = new Array(4); ne[0] = 1; Object.preventExtensions(ne);
  out.push(attempt(function () { return strictStore(ne, 1, 9); }) + show(ne));
  for (n = 1; n < 12; n++) {   /* some of these have room for one more element, so the store is refused for the array alone */
    var room = new Array(20); for (i = 0; i < n; i++) room[i] = i;
    Object.preventExtensions(room); out.push(attempt(function () { return strictStore(room, n, 9); }) + read(room, n));
  }
  var ap = []; Object.defineProperty(ap, 3, { get: function () { return 'slow'; }, configurable: true });
  var viaArray = [1]; Object.setPrototypeOf(viaArray, ap); out.push(show(viaArray));
  for (n = 1; n < 12; n++) {   /* appends at the length: with room and without, then with a length that may not grow */
    var end = [], j; for (j = 0; j < n; j++) out.push(store(end, j, j) + read(end, j));
    Object.defineProperty(end, 'length', { writable: false }); out.push(attempt(function () { return strictStore(end, n, 9); }) + store(end, n, 9) + read(end, n));
  }
  var ro = new Array(2); ro[0] = 1; Object.defineProperty(ro, 'length', { writable: false });
  out.push(attempt(function () { return strictStore(ro, 1, 9); }) + attempt(function () { return strictStore(ro, 2, 9); }) + show(ro));
  var big = new Array(5000), n = 0; for (i = 0; i < 5000; i++) n += store(big, i, { value: i }); out.push(n + ' ' + read(big, 4999) + ' ' + read(big, 5000));
  Array.prototype[3] = 'ap'; out.push(show([1]) + show(new Array(6)) + show(holes)); Array.prototype.length = 0; out.push(show([1]));
  out.push(fill(9, 4).sum());
  Object.prototype[4] = 'op'; out.push(show([1]) + show(new Array(6))); delete Object.prototype[4]; out.push(show([1]));
  var log = '';
  Object.defineProperty(Array.prototype, '2', { configurable: true, get: function () { return 'get'; }, set: function (v) { log += 'set' + v; } });
  var g = new Array(6); store(g, 0, 1); store(g, 1, 1); store(g, 2, 7); out.push(show(g) + log);
}
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
print(text);
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
build() {
  clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/$1.c" -o "$W/$1.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/$1.o" $L -o "$W/run-$1" || exit 2
  "$W/run-$1" "$W/p.bc" > "$W/$1.txt" 2>&1
}
fail=0
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q "if (q2_elem_absent(ctx, r[0-9]*_v" "$W/u.c" || { echo "FAIL no region reads an absent element"; fail=1; }
grep -q "q2_step_get_el(code" "$W/u.c" || { echo "FAIL no ordinary body reads an absent element"; fail=1; }
build u
if cmp -s "$W/plain.txt" "$W/u.txt"; then echo "ok   absent elements ($(wc -l < "$W/plain.txt") lines)"; else echo "FAIL absent elements"; diff "$W/plain.txt" "$W/u.txt" | head; fail=1; fi
# knock NAME SED: the same unit with one guard gone must print something else
knock() {
  sed -e "$2" "$W/u.c" > "$W/k-$1.c"
  cmp -s "$W/u.c" "$W/k-$1.c" && { echo "FAIL $1: the guard is not in the unit"; return; }
  build "k-$1"
  if cmp -s "$W/plain.txt" "$W/k-$1.txt"; then echo "FAIL $1: no case needs the guard"; else echo "ok   without the $1 guard the output differs"; fi
}
{
knock proto-elements 's/if (pr == NULL || .* != 0) return 0;/if (pr == NULL) return 0;/' &
knock shape 's/^  if (sh != .*CTX_ARRAY_SHAPE) || /  if (/' &
wait
knock std-flag '/^static .* q2_elem_absent(/,/^}/s/ || !(c\[QJS_AOT_OFF_CTX_STD_ARRAY_PROTO_BYTE\] & QJS_AOT_CTX_STD_ARRAY_PROTO_MASK)//' &
knock extensible '/^static .* q2_elem_fill(/,/^}/s/!(p\[QJS_AOT_OFF_JSOBJECT_EXT_BYTE\] & QJS_AOT_JSOBJECT_EXT_MASK) || //' &
wait
} > "$W/knock.txt"
cat "$W/knock.txt"
[ "$(grep -c '^ok ' "$W/knock.txt")" = 4 ] || fail=1
[ $fail = 0 ] && echo "PASS absent-element-test"
exit $fail
