#!/bin/bash
#
# copy-array-root-test.sh -- an array a copied callee makes is held by the real frame, not by the copy's scratch frame.
#
# `build(stream)` is inlined into `outer`. Its `[]` literal was adopted into the copy's own frame array, which the collector does not scan, so
# the array was an unreferenced object while the loop filled it and `slice` read it: the loop's allocations let a collection free it. The result
# of every helper-made value in a copy is adopted by the real frame.
#
#   tools/aot/copy-array-root-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/copy-array-root-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var MODE = 0;
var P = function () {
  function build(stream, key, skip) {
  var r = key, out = [], s = null;
  var n = stream.length;
  for (var i = 0; i < n; i++) {
    var v = stream[i];
    out[i] = v ^ (r >> 8);
    r = ((v + r) * 52845 + 22719) & 65535;
    s = { a: i, b: [r] };
  }
  return out.slice(skip);
}
  this.outer = function (stream, extra) {
  var e = build(stream, 55665, 4);
  var t = 0;
  for (var i = 0; i < e.length; i += 9) {
    var data = e.slice(i, i + extra);
    var d1 = build(data, 4330, 2);
    t = (t + d1.length * 3 + (d1.length ? d1[0] : 0)) | 0;
  }
  return t + e.length;
  };
};
var pp = new P();
var h = 0, k, j;
for (k = 0; k < 60; k++) {
  var st = [];
  for (j = 0; j < 30000 + (k % 40); j++) st.push(MODE && (j % 997) == 996 ? String((j * 7 + k) & 255) : (j * 7 + k) & 255);
  h = (h * 31 + pp.outer(st, 20 + (k % 50))) | 0;
}
globalThis.result = h;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# the checked run feeds the copy a string where the profile saw only integers, so it leaves mid-loop with the array made
sed 's/^var MODE = 0;/var MODE = 1;/' "$W/p.js" > "$W/p1.js"
"$B/qjsc" --aot-input "$W/p1.js" "$W/p1.bc" > /dev/null || exit 2
# the unit has a copy that makes an array, and the copy's result is adopted by the real frame
awk '/^#define fr ifr_/ { cp = 1 } /^#undef fr/ { cp = 0 }
     cp && /qjs_aot_array_from\(ctx, &AOT_REG\(fr,/ { n++; want = 12 }
     want > 0 { if ($0 ~ /qjs_aot_set_reg_p\(ctx, rfr_/) { ok++; want = 0 } else want-- }
     END { exit !(n > 0 && ok == n) }' "$W/u.c" || { echo "FAIL copy array root: a copy's array is not adopted by the real frame"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p1.bc" > "$W/plain.txt" 2>&1
QJS_DRC_STRESS_EVERY=${QJS_DRC_STRESS_EVERY:-1} "$W/run-aot" "$W/p1.bc" > "$W/aot.txt" 2>&1
(cat "$W/p1.js"; echo 'console.log(globalThis.result);') | node > "$W/node.txt"
if [ "$(head -1 "$W/plain.txt")" = "$(cat "$W/node.txt")" ] && [ "$(head -1 "$W/aot.txt")" = "$(cat "$W/node.txt")" ]; then
  echo "ok   copy array root: $(cat "$W/node.txt")"
else
  echo "FAIL copy array root"; head -3 "$W/plain.txt" "$W/aot.txt" "$W/node.txt"
  exit 1
fi
