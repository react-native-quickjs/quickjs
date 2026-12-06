#!/bin/bash
#
# array-hoist-store-test.sh -- element reads of arrays that the same loop stores into, compiled.
#
# The profile sees a matrix product over distinct plain arrays (the reads' storage and count are kept across the loop). The same program then runs it with
# the output array being an input, with an output that grows by appending inside the loop, with holes, typed arrays, shorter arrays and a changed array
# length: the compiled run must print what the plain run prints.
#
#   tools/aot/array-hoist-store-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/array-hoist-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function M() { this.te = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]; }
M.prototype.mul = function (a, b) {
  var ae = a.te, be = b.te, te = this.te, i, j;
  for (i = 0; i < 4; i++) for (j = 0; j < 4; j++)
    te[j * 4 + i] = ae[i] * be[j * 4] + ae[4 + i] * be[j * 4 + 1] + ae[8 + i] * be[j * 4 + 2] + ae[12 + i] * be[j * 4 + 3];
  return this;
};
var out = [], t = 0, i, a = new M(), b = new M(), c = new M();
a.te[12] = 0.5; b.te[0] = 0.99; b.te[5] = 1.01;
for (i = 0; i < 4000; i++) { c.mul(a, b); t = (t + (c.te[0] * 1000 | 0) + (c.te[12] * 1000 | 0)) | 0; }
out.push('train ' + t);
if (!TRAIN) {
  function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name; } }
  function dump(m) { return m.te.map(function (x) { return Math.round(x * 1e6) / 1e6; }).join(','); }
  out.push(show(function () { var x = new M(), y = new M(); x.te[3] = 2; y.te[7] = 3; x.mul(x, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); x.te[3] = 2; y.te[7] = 3; y.mul(x, y); return dump(y); }));
  out.push(show(function () { var x = new M(); x.te[1] = 2; x.mul(x, x); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); x.te = []; x.mul(y, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); x.te = [1, 2]; x.mul(y, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); y.te = y.te.slice(0, 9); x.mul(x, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); y.te = new Float64Array(16).fill(2); x.mul(x, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); x.te = new Float64Array(16); x.mul(y, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); var h = y.te.slice(); delete h[5]; y.te = h; x.mul(x, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); x.te[2] = 'a'; x.mul(x, y); return dump(x); }));
  out.push(show(function () { var x = new M(), y = new M(); y.te[1] = 1e300; x.te[1] = 1e300; x.mul(x, y); return dump(x); }));
  function grow(a, n) {
    var r = [], s = 0, i;
    for (i = 0; i < n; i++) { r[i] = a[i % a.length] * 2 + (i > 0 ? r[i - 1] : 0); s = (s + r[i]) | 0; }
    return s + ':' + r.length;
  }
  for (i = 0; i < 3000; i++) grow([1, 2, 3], 20);
  out.push(show(function () { return grow([1, 2, 3], 50) + '|' + grow([1.5, 2.5], 7) + '|' + grow([], 3) + '|' + grow(new Float64Array([1, 2]), 5); }));
  function self(a, n) {
    var i, s = 0;
    for (i = 0; i < n; i++) { a[i + 1] = a[i] + a[0] + 1; s = (s + a[i + 1]) | 0; }
    return s + ':' + a.length;
  }
  for (i = 0; i < 3000; i++) self([1, 2, 3, 4, 5, 6], 5);
  out.push(show(function () { return self([1], 10) + '|' + self([1, 2, 3], 2) + '|' + self([0.5, 1, 2, 3, 4, 5], 5); }));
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
  echo "ok   array stores with hoisted reads: result $(cat "$W/plain.txt")"
else
  echo "FAIL array stores with hoisted reads"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
