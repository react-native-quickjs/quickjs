#!/bin/bash
#
# toint32-double-test.sh -- ToInt32 of doubles around 2^31, 2^32, 2^53 and 2^63 in a compiled function.
#
# Values inside +-9e18 truncate to int64 and keep the low 32 bits; the rest reduce by modulo. Results must equal the plain run.
#
#   tools/aot/toint32-double-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/toint32-double-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function f(x, y) { return ((x * y) | 0) + ((x / y) | 0) + ((x * 0.5 + y) >> 1) + ((x * y) >>> 0 | 0); }
function drive(n, s) {
  var i, h = 0, x, y;
  for (i = 0; i < n; i++) { x = (i * 2654435761) % 4294967296 + s; y = (i & 7) + 1.5; h = (h * 31 + f(x, y)) | 0; }
  return h;
}
var out = [], vals = [2147483648.5, -2147483649.5, 4294967296.7, 1e15 + 0.5, -1e15, 1e19, -1e19, 9.1e18, 8.9e18, NaN, Infinity, -Infinity, -0.5, 2147483647.9, -2147483648.9, 1e300], k;
out.push('train ' + drive(6000, 0));
if (!TRAIN) { out.push(drive(6000, 0)); out.push(drive(6000, 0.25)); out.push(drive(6000, -3e9)); for (k = 0; k < vals.length; k++) out.push(f(vals[k], 1.5) + ' ' + f(1.5, vals[k]) + ' ' + f(vals[k], 1)); }
var text = out.join('\n'), hsh = 0, i;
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
  echo "ok   toint32 double: result $(cat "$W/plain.txt")"
else
  echo "FAIL toint32 double"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
