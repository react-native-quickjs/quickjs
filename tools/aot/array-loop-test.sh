#!/bin/bash
#
# array-loop-test.sh -- every/some/forEach/map/filter/reduce/reduceRight compiled into the caller.
#
# The profile sees each site called on plain arrays with a callback the
# caller makes, so the unit runs the loop itself and calls the compiled
# callback directly (q2_arr_cb). The same program then gives those sites
# arrays the callback changes (push, shrink, holes, an accessor, a packed or
# slow array), array-likes, a species constructor, a thisArg, a throwing
# callback and an interrupt-sized loop; the compiled run must print exactly
# what the plain run prints (the runner prints `result`, a hash of every
# line the program builds).
#
#   tools/aot/array-loop-test.sh <qjsaot> <bind-dir> [workdir]
#   bind-dir: the objects tools/aot/shared-bind-test.sh builds.
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/array-loop-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function show(v) { return JSON.stringify(v); }
function run(a, hook, thisArg) {
  var log = [];
  var m = a.map(function (x, i, arr) { if (hook) hook(arr, i); log.push(i); return typeof x === 'number' ? x * 2 : String(x); });
  var f = a.filter(function (x, i, arr) { if (hook) hook(arr, i); return (i & 1) === 0; });
  var e = a.every(function (x, i, arr) { if (hook) hook(arr, i); return x !== 99; });
  var s = a.some(function (x, i, arr) { if (hook) hook(arr, i); return x === 3; });
  var sum = 0;
  a.forEach(function (x, i) { if (hook) hook(a, i); sum += typeof x === 'number' ? x : 0; if (this && this.t) sum += this.t; }, thisArg);
  var r = a.reduce(function (acc, x, i, arr) { if (hook) hook(arr, i); return acc + (typeof x === 'number' ? x : 0) + i; }, 0);
  var rr = a.reduceRight(function (acc, x, i) { return acc + String(x) + i; }, '');
  var r0;
  try { r0 = a.reduce(function (p, c) { return p + c; }); } catch (e) { r0 = e.name; }
  return show(m) + ' ' + show(f) + ' ' + e + ' ' + s + ' ' + sum + ' ' + show(log) + ' ' + r + ' ' + rr + ' ' + r0;
}
var TRAIN = false;
var out = [], t = 0, i;
for (i = 0; i < 2000; i++) t = (t + run([i, i + 1, 3, 4]).length) | 0;
out.push('train ' + t);
if (!TRAIN) {
  out.push(run([1, 2, 3, 4, 5]));
  out.push(run([]));
  out.push(run([1, 2, 3], function (arr, i) { if (i === 0 && arr.length < 6) arr.push(7); }));
  out.push(run([1, 2, 3, 4], function (arr, i) { if (i === 1) arr.length = 2; }));
  out.push(run([1, , 3, 4]));
  out.push(run([1, 2, 3], function (arr, i) { if (i === 0) Object.defineProperty(arr, 2, { get() { return 99; }, configurable: true }); }));
  out.push(run([1.5, 2.5, 3.5]));
  var big = []; big[5] = 1; big.length = 8;
  out.push(run(big));
  out.push(run([1, 2, 3], null, { t: 10 }));
  var like = { length: 3, 0: 'a', 1: 'b', 2: 'c' };
  out.push(show(Array.prototype.map.call(like, function (x) { return x + x; })));
  class MyArray extends Array {}
  var ma = MyArray.from([1, 2, 3]);
  out.push(run(ma) + ' ' + (ma.map(function (x) { return x; }) instanceof MyArray));
  var thrown = '';
  try { [1, 2, 3].map(function (x) { if (x === 2) throw new Error('boom ' + x); return x; }); } catch (e) { thrown = e.message; }
  out.push('thrown ' + thrown);
  var long = [];
  for (i = 0; i < 5000; i++) long.push(i);
  out.push(run(long).length);
  var objs = [];
  for (i = 0; i < 300; i++) objs.push({ i: i });
  var copies = objs.map(function (o) { return { i: o.i, k: o.i * 2 }; });
  out.push(copies.length + ' ' + copies[299].k + ' ' + copies.filter(function (o) { return o.i % 3 === 0; }).length);
}
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
JS
# the profile comes from the training part alone (the switch sits after the functions)
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1000 --min-loop-iters 1000 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
n=$(grep -cE -e 'e_acb_[0-9]+_[0-9]+\(ctx, f, ' -e 'q2_arr_(cb|reduce)_i\(ctx, f, ' "$W/u.c")
[ "$n" -ge 8 ] || { echo "FAIL $n compiled array loops, want 8"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   array loops: $n compiled sites, result $(cat "$W/plain.txt")"
else
  echo "FAIL compiled output differs"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1
fi
