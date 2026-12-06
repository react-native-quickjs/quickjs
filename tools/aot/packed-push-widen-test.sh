#!/bin/bash
#
# packed-push-widen-test.sh -- Array.prototype.push of a value a packed array cannot hold, in compiled code.
#
# An empty array literal, or an array of numbers, is stored as int32 or double elements when the engine is built with
# QJS_PACKED_ARRAYS=1. A compiled push of an object, a string or (onto an int32 array) a double widens the storage; the
# compiled body must do it through the builtin and keep reading the right elements afterwards. The result must equal
# the plain run. Build the engine objects in <bind-dir> with -DQJS_PACKED_ARRAYS=1 (without it the test still passes and only checks push).
#
#   tools/aot/packed-push-widen-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/packed-push-widen-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w ${PACKED:+-DQJS_PACKED_ARRAYS=1}"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function collect(n, k) {
  var a = [], i, s = 0;
  for (i = 0; i < n; i++) {
    a.push(i);
    if (k > 0 && i === k) a.push({ v: i });
    if (k > 0 && i === k + 1) a.push(i + 0.5);
    if (k > 0 && i === k + 2) a.push("s" + i);
  }
  for (i = 0; i < a.length; i++) {
    var e = a[i];
    s = (s * 31 + (typeof e === "number" ? e * 2 : typeof e === "object" ? e.v : e.length)) | 0;
  }
  return s * 1000 + a.length;
}
function dbl(n, k) {
  var a = [0.5], i, s = 0;
  for (i = 1; i < n; i++) { a.push(i * 0.25); if (k > 0 && i === k) a.push(null); }
  for (i = 0; i < a.length; i++) s = (s + (a[i] === null ? 7 : a[i])) | 0;
  return s + a.length;
}
function cbs(kind, n) {
  var a = [], i, h = 0;
  for (i = 0; i < n; i++) a.push(kind === 0 ? i : kind === 1 ? i + 0.5 : i % 3 === 0 ? "s" : i);
  var big = a.every(function (x) { return typeof x !== "number" || x >= 0; });
  a.forEach(function (x, j) { h = (h + (typeof x === "number" ? x * 2 : 5) + j) | 0; });
  var r = a.reduce(function (s, x) { return (s + (typeof x === "number" ? x : 1)) | 0; }, 0);
  var s2 = a.some(function (x) { return x === 7; });
  return h * 7 + r + (big ? 1 : 0) + (s2 ? 2 : 0);
}
function app(n, k) {
  var a = [], i, s = 0;
  for (i = 0; i < n; i++) a[i] = i * 3;
  if (k > 0) a[n] = { v: k };
  for (i = 0; i < n; i++) s = (s + a[i]) | 0;
  var b = Array(3);
  for (i = 0; i < 3; i++) b[i] = i + k;
  return s + a.length + b[2];
}
function drive(m) { var i, h = 0; for (i = 0; i < m; i++) h = (h * 31 + collect(40, TRAIN ? 0 : i % 5 === 0 ? 20 : 0) + dbl(30, TRAIN ? 0 : i % 7 === 0 ? 10 : 0) + cbs(i % 3, 24) + app(6, TRAIN ? 0 : i % 4)) | 0; return h; }
var out = ['train ' + drive(600)];
if (!TRAIN) out.push(drive(600), collect(10, 3), dbl(12, 4));
var text = out.join(','), hsh = 0, ti;
for (ti = 0; ti < text.length; ti++) hsh = (hsh * 31 + text.charCodeAt(ti)) | 0;
globalThis.result = hsh;
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 50 --min-loop-iters 50 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   packed push widen: result $(cat "$W/plain.txt")"
else
  echo "FAIL packed push widen"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
