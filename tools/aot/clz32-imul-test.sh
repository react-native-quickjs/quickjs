#!/bin/bash
#
# clz32-imul-test.sh -- `f.apply(thisArg, array)` and spread calls compiled without the builtin's argument list.
#
# The profile sees `apply` on short packed arrays and bytecode functions. The same program then applies long arrays, holey arrays, array-likes, a
# function that changes the array it is applied with, a throwing callee, a native function and a replaced `apply`: the compiled run must print
# what the plain run prints.
#
#   tools/aot/clz32-imul-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/clz32-imul-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function pick(x) { return 31 - Math.clz32(x); }
function mix(a, b) { return Math.imul(a, b) + Math.clz32(a | 1); }
function loop(n, v) { var i, h = 0; for (i = 0; i < n; i++) h = (h * 31 + pick(v + i) + mix(i, v)) | 0; return h; }
var out = [], i;
out.push('train ' + loop(5000, 7));
if (!TRAIN) {
  function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name + ':' + e.message; } }
  var vals = [0, 1, -1, 2147483647, -2147483648, 4294967295, 4294967296, 4294967297, 1.5, -1.5, 0.5, NaN, Infinity, -Infinity, '12', 'x', null, undefined, true, { valueOf: function () { return 9; } }, 2 ** 53, -(2 ** 31) - 1];
  var k, j;
  for (k = 0; k < vals.length; k++) {
    out.push(show(function () { return pick(vals[k]); }));
    for (j = 0; j < vals.length; j++) out.push(show(function () { return mix(vals[k], vals[j]); }));
  }
  out.push(loop(3000, 11) + ':' + loop(3000, -5) + ':' + loop(3000, 3000000000));
  var oc = Math.clz32, oi = Math.imul;
  Math.clz32 = function (x) { return 'c' + x; };
  Math.imul = function (a, b) { return 'm' + a + b; };
  out.push(show(function () { return pick(5) + '|' + mix(3, 4); }));
  Math.clz32 = oc; Math.imul = oi;
  out.push(show(function () { return pick(5) + '|' + mix(3, 4); }));
}
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   clz32 and imul: result $(cat "$W/plain.txt")"
else
  echo "FAIL clz32 and imul"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
