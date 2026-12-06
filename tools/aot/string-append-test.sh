#!/bin/bash
#
# string-append-test.sh -- `s += x` for numbers, booleans, null and undefined, and `s + 'text'` of an accumulator, compiled.
#
# The profile sees strings extended by ints, doubles, booleans, null and undefined, and an accumulator read by `s + ':'`. The same program then
# appends doubles the short form does not take (NaN, huge, tiny, -0), wide strings, symbols (a throw) and objects with a toString, and keeps the
# accumulator alive in a second variable, an array and a closure around the appends: the compiled run must print what the plain run prints.
#
#   tools/aot/string-append-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/string-append-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var parts = ["a", 1, "bc", 2.5, true, null, "d", undefined, -7, 0.1];
function build(n) {
  var h = 0, i, j, s, t;
  for (i = 0; i < n; i++) {
    s = "";
    for (j = 0; j < 4; j++) s += parts[(i + j) % parts.length];
    t = s + ":" + (i & 63);
    h = (h * 31 + s.length + t.length + t.charCodeAt(t.length - 1)) | 0;
  }
  return h;
}
function keep(vals) {
  var s = "", held = [], other, k, f;
  for (k = 0; k < vals.length; k++) {
    s += vals[k];
    if (k === 1) other = s;
    if (k === 2) held.push(s);
    if (k === 3) f = function () { return s; };
  }
  return s + '|' + other + '|' + held[0] + '|' + f() + '|' + (s + '!') + '|' + s;
}
function twice(vals) {
  var s = "x", u;
  for (var k = 0; k < vals.length; k++) { u = s; s += vals[k]; s += vals[k]; }
  return s + '/' + u;
}
var out = [], t = 0, i;
for (i = 0; i < 3000; i++) t = (t + build(40)) | 0;
for (i = 0; i < 3000; i++) t = (t + keep(["a", 1, 2.5, true]).length + twice([1, "b"]).length) | 0;
out.push('train ' + t);
if (!TRAIN) {
  function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name; } }
  out.push(show(function () { return build(1000); }));
  out.push(show(function () { return keep([NaN, Infinity, -0, 1e21]); }));
  out.push(show(function () { return keep([1e-7, 123456789012345680000, 0.000001, -1.5e300]); }));
  out.push(show(function () { return keep(["中", 1, "é", 2.5]); }));
  out.push(show(function () { return keep([1, "中", true, null]); }));
  out.push(show(function () { return keep([{ toString: function () { return 'T'; } }, 1, [1, 2], {}]); }));
  out.push(show(function () { return keep([Symbol('q'), 1, 2, 3]); }));
  out.push(show(function () { return keep([10n, 1, 2, 3]); }));
  out.push(show(function () { return keep([undefined, null, false, 0]); }));
  out.push(show(function () { return twice([1.5, true, "z", null]); }));
  out.push(show(function () { var s = ''; for (var k = 0; k < 300; k++) s += k % 3 === 0 ? k : k % 3 === 1 ? 0.5 : false; return s.length + ':' + s.slice(-20); }));
  out.push(show(function () { var s = 'é'; s += 1; s += 2.5; s += true; s += '中'; s += null; return s + s.length; }));
  out.push(show(function () { var a = 'q', b; for (var k = 0; k < 5; k++) { b = a; a += k; } return a + ',' + b; }));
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
  echo "ok   string appends: result $(cat "$W/plain.txt")"
else
  echo "FAIL string appends"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
