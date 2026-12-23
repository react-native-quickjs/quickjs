#!/bin/bash
#
# wrapped-int-arith-test.sh -- an int32 sum/product chain converted with `| 0` in a compiled function.
#
# The chain is computed modulo 2^32 when every term is an int32 and the exact value stays below 2^53; results, including int32 extremes,
# must equal the plain run. A constant past the int32 range is a term too, in a function's own code and in a copy of it inside its caller; a
# product that can pass 2^53 and a fraction are computed as doubles.
#
#   tools/aot/wrapped-int-arith-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/wrapped-int-arith-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function mix(a, b, c, k) { return (a * 31 + b - c * 7 + k - 12345 + a * -3) | 0; }
function mix2(a, b, c) { return ((a + b + c) * 65599 + (a - b)) | 0; }
function hash(s) {
  s = ((s + 0x7ed55d16) + (s << 12)) & 0xffffffff; s = ((s ^ 0xc761c23c) ^ (s >>> 19)) & 0xffffffff;
  s = ((s + 0xd3a2646c) ^ (s << 9)) & 0xffffffff; s = ((s + 0xfd7046c5) + (s << 3)) & 0xffffffff;
  return ((s - 0xb55a4f09) ^ (s >>> 16)) & 0xffffffff;
}
function scale(s) { return (s * 4194303 + 0xc761c23c) | 0; }
function far(s) { return (s * 0x9e3779b1 + 1) | 0; }
function frac(s) { return (s * 3 + 4294967295.5) | 0; }
function neg(s) { return (s - 0xffffffff - 0xfffffffe) ^ (s * -0) ^ (s + 9007199254740991); }
function hashes(n, big) {
  var i, h = 0, s;
  for (i = 0; i < n; i++) { s = big ? (i & 1 ? 2147483647 - i : -2147483648 + i) : i - 3000; h = (h * 31 + hash(s) + scale(s)) | 0; h ^= far(s) ^ frac(s) ^ neg(s); }
  return h;
}
function drive(n, big) {
  var i, h = 0, a, b, c;
  for (i = 0; i < n; i++) {
    a = big ? (i * 2654435761) | 0 : i; b = big ? 2147483647 - i : i * 3; c = big ? -2147483648 + i : 5 - i;
    h = (h * 31 + mix(a, b, c, i) + mix2(a, b, c)) | 0;
  }
  return h;
}
var out = [];
out.push('train ' + drive(6000, false) + ' ' + hashes(6000, false));
if (!TRAIN) { out.push(hashes(6000, false), hashes(6000, true)); [0, -1, 1, 2147483647, -2147483648].forEach(function (v) { out.push(hash(v), scale(v), far(v), frac(v), neg(v)); });
  out.push(drive(6000, false)); out.push(drive(6000, true)); out.push(mix(2147483647, 2147483647, -2147483648, 2147483647)); out.push(mix2(-2147483648, -2147483648, -2147483648)); }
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
grep -q '4251993797u' "$W/u.c" || { echo "FAIL wrapped int arith: a constant past the int32 range is not a wrapped term"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   wrapped int arith: result $(cat "$W/plain.txt")"
else
  echo "FAIL wrapped int arith"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
