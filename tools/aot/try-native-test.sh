#!/bin/bash
#
# try-native-test.sh -- try/catch in a compiled body pushes and drops its control records itself, and a bit-test branch on a variable slot is compiled.
#
# The training run enters try bodies that never throw and tests `flags & 4` on int variables.
# The same program then throws inside the try (a callee, a property read of null), breaks
# out of a for-of inside a try, nests try/catch/finally, and tests bits of a double, a
# string, an object whose valueOf runs code and undefined; the compiled run must print
# what the plain run prints.
#
#   tools/aot/arrcb-region-test.sh <qjsaot> <bind-dir> [workdir]
#   bind-dir: the objects tools/aot/shared-bind-test.sh builds.
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/try-native-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var log = [];
function boom(x) { if (x === 13) throw new Error('b' + x); return x; }
function t1(o, flags) {
  var a = 0, c = 0, props = o;
  try {
    if (flags & 4) a = props.id;
    if (flags & 2) c = boom(props.id);
    a = (a + c) | 0;
  } catch (e) { a = -1; }
  return a;
}
function t2(arr) {
  var n = 0;
  try {
    for (var x of arr) { n = (n + x) | 0; if (x > 3) break; }
  } catch (e) { n = -2; }
  return n;
}
function t3(v) {
  var r = 0;
  try {
    try { if (v & 1) r = boom(v); else r = 1; } finally { r = (r + 100) | 0; }
  } catch (e) { r = (r - 1000) | 0; }
  return r;
}
var TRAIN = false;
var out = [], tot = 0, i;
for (i = 0; i < 3000; i++) tot = (tot + t1({ id: i & 7 }, 6) + t2([1, 2, 3]) + t3(i & 6)) | 0;
out.push('train ' + tot);
if (!TRAIN) {
  out.push(t1({ id: 13 }, 2), t1(null, 4), t1({ id: 5 }, 6), t1({ id: 1 }, 0));
  out.push(t1({ id: 3 }, 4.5), t1({ id: 3 }, '4'), t1({ id: 3 }, { valueOf() { log.push('v'); return 4; } }), t1({ id: 3 }, undefined), t1({ id: 3 }, null));
  out.push(t2([5, 1]), t2([]), t2({ [Symbol.iterator]() { throw new Error('it'); } }), t2([1, 2, 3, 4, 5]));
  out.push(t3(13), t3(2), t3(1), t3(3), t3(4));
  out.push(log.join());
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
n=$(grep -c 'qjs_aot_ctl_push_catch(f' "$W/u.c")
[ "$n" -ge 3 ] || { echo "FAIL $n native catch pushes, want 3"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if [ -s "$W/plain.txt" ] && cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   native try records: $n catch pushes, result $(cat "$W/plain.txt")"
else
  echo "FAIL compiled output differs or empty"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1
fi
