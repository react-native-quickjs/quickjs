#!/bin/bash
#
# chain-typed-test.sh -- a chained field read `a.b.c` whose last result the profile saw
# as one number type, over receivers of several shapes (so no field has one fixed slot).
#
# The compiled chain tests its second result where it arrives. The same program then feeds the
# chain a string, a double, undefined, a missing first link, a null first link, a getter, and
# receivers of new shapes; the compiled run must print what the plain run prints.
#
#   tools/aot/chain-typed-test.sh <qjsaot> <bind-dir> [workdir]
#   bind-dir: the objects tools/aot/shared-bind-test.sh builds.
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/chain-typed-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function mkroot(i) {
  var leaf = i & 1 ? { z: i, w: 1 } : { w: 1, z: i };
  var mid = i & 2 ? { a: 0, b: leaf, c: 2 } : { b: leaf, a: 0 };
  return { top: { m: mid }, k: i };
}
function read(r) { return r.top.m.b.z + r.top.m.b.w; }
function readz(r) { var s = r.top.m.b.z; return s + 1; }
var TRAIN = false;
var out = [], t = 0, i, roots = [];
for (i = 0; i < 8; i++) roots.push(mkroot(i));
for (i = 0; i < 4000; i++) t = (t + read(roots[i & 7]) + readz(roots[(i + 3) & 7])) | 0;
out.push('train ' + t);
if (!TRAIN) {
  function tr(f, r) { try { return String(f(r)); } catch (e) { return e.constructor.name; } }
  var r0 = mkroot(5);
  r0.top.m.b.z = 'str';           out.push(tr(read, r0) + ' ' + tr(readz, r0));
  r0.top.m.b.z = 2.5;             out.push(tr(read, r0) + ' ' + tr(readz, r0));
  r0.top.m.b.z = undefined;       out.push(tr(read, r0) + ' ' + tr(readz, r0));
  r0.top.m.b.z = 1e300 * 1e300;   out.push(tr(read, r0) + ' ' + tr(readz, r0));
  r0.top.m.b.z = 2147483647;      out.push(tr(read, r0) + ' ' + tr(readz, r0));
  var r1 = mkroot(2); r1.top.m.b = null;    out.push(tr(read, r1) + ' ' + tr(readz, r1));
  var r2 = mkroot(3); delete r2.top.m.b;    out.push(tr(read, r2) + ' ' + tr(readz, r2));
  var r3 = mkroot(6); r3.top.m = { x: 1 };  out.push(tr(read, r3) + ' ' + tr(readz, r3));
  var r4 = mkroot(1); r4.top.m.b = { get z() { return 7; }, w: 2 };        out.push(tr(read, r4) + ' ' + tr(readz, r4));
  var r5 = mkroot(4); r5.top.m.b = { get z() { throw new Error('boom'); }, w: 2 }; out.push(tr(read, r5) + ' ' + tr(readz, r5));
  var r6 = mkroot(0); r6.top.m.b = Object.create({ z: 9, w: 1 });          out.push(tr(read, r6) + ' ' + tr(readz, r6));
  var r7 = mkroot(7); r7.top.m.b = [1, 2, 3]; r7.top.m.b.z = 4; r7.top.m.b.w = 5; out.push(tr(read, r7) + ' ' + tr(readz, r7));
  out.push(tr(read, 5) + ' ' + tr(readz, null) + ' ' + tr(read, { top: 1 }) + ' ' + tr(read, { top: { m: undefined } }));
  for (i = 0; i < 8; i++) out.push(tr(read, roots[i]) + ' ' + tr(readz, roots[i]));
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
  --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   typed field chain: result $(cat "$W/plain.txt")"
else
  echo "FAIL compiled output differs"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1
fi
