#!/bin/bash
#
# arrcb-region-test.sh -- every/some/forEach/reduce with a function literal callback, expanded in the region.
#
# The training run calls the four builtins on dense arrays of ints with callbacks that read
# captured ints (and forEach one that stores an int). The same program then runs them on
# arrays the loop must leave for the engine (a double, a string, an object whose valueOf runs
# code, a hole, an array whose length was changed, an array subclass, a replaced builtin, a
# captured variable that holds a string or is in its dead zone, an interrupt-sized array,
# an empty reduce); the generated run must print what the plain run prints.
#
#   tools/aot/arrcb-region-test.sh <qjsaot> <bind-dir> [workdir]
#   bind-dir: the objects tools/aot/shared-bind-test.sh builds.
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/arrcb-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function k(a, lim0) {
  var h = 0, t, limit = lim0;
  var e = a.every(function (x) { return x >= limit; });
  var s = a.some(function (x) { return x === limit * 3 + 1000; });
  t = a.reduce(function (acc, x) { return (acc + x + limit) | 0; }, 0);
  a.forEach(function (x) { h = (h + (x & limit)) | 0; });
  var r1 = a.length ? a.reduce(function (acc, x) { return acc > x ? acc : x; }) : -1;
  return [e, s, t, h, r1].join(',');
}
function kh(a, init) { var h = init, m = 2; a.forEach(function (x) { h = (h + (x & m)) | 0; }); return String(h); }
function kv(a) { var lim = 5, n = 0; return [a.every(function (x) { return x > lim; }), a.some(function (x) { return x > lim + n; })].join(); }
var TRAIN = false;
var out = [], tot = 0, i;
var base = []; for (i = 0; i < 40; i++) base.push(i * 3 + 1);
for (i = 0; i < 3000; i++) tot = (tot + k(base, i & 15).length) | 0;
for (i = 0; i < 3000; i++) tot = (tot + kh(base, i & 7).length) | 0;
out.push('train ' + tot);
if (!TRAIN) {
  out.push(k(base, 3));
  out.push(k([1.5, 2.5, 3.5], 1));
  out.push(k(['1', '2', '3'], 1));
  out.push(k([{ valueOf() { return 7; } }, 2, 3], 1));
  var hole = [1, , 3, 4]; out.push(k(hole, 1));
  var sh = [1, 2, 3, 4]; sh.length = 2; out.push(k(sh, 1));
  class MyArr extends Array {} ; out.push(k(MyArr.from([4, 5, 6]), 2));
  out.push(k(new Int32Array([5, 6, 7]), 2));
  out.push(k({ length: 3, 0: 1, 1: 2, 2: 3, every: Array.prototype.every, some: Array.prototype.some, reduce: Array.prototype.reduce, forEach: Array.prototype.forEach }, 1));
  var big = []; for (i = 0; i < 200000; i++) big.push(i & 31);
  out.push(k(big, 2));
  var thrown = ''; try { [].reduce(function (a, b) { return a + b; }); } catch (e) { thrown = e.name; } out.push('empty reduce ' + thrown);
  out.push(k([], 1));
  out.push(k([7], 1));
  var big2 = []; big2[3] = 1; big2.length = 6; out.push(k(big2, 0));
  out.push(kv([6, 7, 8]) + ' ' + kv(['9', 1]));
  /* a captured variable the loop writes lives in a local while it runs: the engine takes over at the element after earlier stores, from the frame's slot */
  out.push(kh([1, 2, 3, '4', 5], 0));
  out.push(kh([1, 2, 3, 1.5, 5], 0));
  out.push(kh([1, 2, { valueOf() { out.push('valueOf'); return 3; } }, 5], 0));
  out.push(kh(base, '5'));
  out.push(kh(base, 2.5));
  out.push(kh(base, { valueOf() { return 9; } }));
  out.push(kh([], 4));
  out.push(kh([3], 2147483647));
  out.push(k([1, 2, 3, '4', 5], 1));
  var save = Array.prototype.every;
  Array.prototype.every = function () { return 'patched'; };
  out.push(k(base, 3));
  Array.prototype.every = save;
  out.push(k(base, 3));
}
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1000 --min-loop-iters 1000 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
n=$(grep -c 'cbs_[0-9]*:;' "$W/u.c")
grep -q 'cbv_[0-9]*_[0-9]* = ' "$W/u.c" || { echo "FAIL no captured variable was held in a local"; exit 1; }
grep -q 'r[1-9][0-9]*_i[0-9]* = JS_VALUE_GET_INT(ldv' "$W/u.c" || { echo "FAIL no callback argument or captured variable was typed as an int"; exit 1; }
[ "$n" -ge 4 ] || { echo "FAIL $n expanded array loops, want 4"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   array callbacks: $n expanded loops, result $(cat "$W/plain.txt")"
else
  echo "FAIL compiled output differs"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1
fi
