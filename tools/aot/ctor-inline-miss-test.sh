#!/bin/bash
#
# ctor-inline-miss-test.sh -- a constructor body compiled into its caller, run with arguments that take a branch the profile never took.
#
# `x || 0` is never falsy in the training run. When the inline body leaves on a falsy argument, the construct starts again with the constructor's own entry,
# which takes the branch; the objects and the sums must be what the plain run makes.
#
#   tools/aot/cold-return-frameless-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/ctor-inline-miss-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function V3(x, y, z) { this.x = x || 0; this.y = y || 0; this.z = z || 0; }
function drive(n, mod) {
  var i, h = 0, v;
  for (i = 0; i < n; i++) {
    v = new V3(1 + (i % mod), 2, 3);
    h = (h * 31 + v.x + v.y + v.z) | 0;
  }
  return h;
}
var out = [], i;
out.push('train ' + drive(6000, 5));
if (!TRAIN) {
  out.push(drive(6000, 5));
  out.push('zero ' + drive(6000, 1) + ' ' + (function () { var s = 0, k; for (k = 0; k < 4000; k++) { var v = new V3(k & 3, k & 1, 0); s = (s * 7 + v.x + v.y + v.z) | 0; } return s; })());
  out.push(JSON.stringify(new V3(0, undefined, null)) + JSON.stringify(new V3('', NaN, false)));
  out.push(drive(500, 3));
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
# the retry site is emitted, and every preprocessor directive of the unit starts its line (the unit splitter reads no other)
grep -q '_inl_off) {' "$W/u.c" || { echo "FAIL ctor inline miss: no retry site in the unit"; exit 1; }
if grep -nE '^[[:space:]]+#' "$W/u.c" | head -3 | grep .; then echo "FAIL ctor inline miss: an indented preprocessor directive"; exit 1; fi
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   ctor inline miss: result $(cat "$W/plain.txt")"
else
  echo "FAIL ctor inline miss"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
