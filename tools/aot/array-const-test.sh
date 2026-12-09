#!/bin/bash
#
# array-const-test.sh -- a literal array of constants is made in the region.
#
# The loop makes `[1, 2, 3]` and `[0.5, 2.5]` literals (in the root and in a called function), reads and changes them: every pass gets a fresh array (a store into one
# is never seen by the next), and an array that outlives the pass (returned, stored, pushed to) is the pass's own. The same program then runs with a prototype setter on
# an index, a changed Array.prototype method and a literal that is stored: each gives the plain run's answers.
#
#   tools/aot/array-const-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/array-const-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.tmpl" <<'JS'
var keep = [];
function mk(i) { var a = [4, 5, 6]; a[0] = i; return a; }
function k_array_const(n) {
  var i, h = 0, a, b, c;
  for (i = 0; i < n; i++) {
    a = [1, 2, 3];
    b = [0.5, 2.5];
    c = mk(i & 7);
    a[1] = a[1] + (i & 3);
    h = (h + a[0] + a[1] + a[2] + b[0] * 2 + b[1] * 2 + c[0] + c[1] + a.length) | 0;
    if ((i & 1023) === 1023) keep.push(a);
@LOOP@
  }
  return h + keep.length;
}
var r = [k_array_const(30000), k_array_const(30000)];
@TAIL@
var text = r.map(String).join(','), hsh = 0, j;
for (j = 0; j < text.length; j++) hsh = (hsh * 31 + text.charCodeAt(j)) | 0;
globalThis.result = hsh;
print(text);
JS
mk() { sed -e "s&@LOOP@&$1&" -e "s&@TAIL@&$2&" "$W/p.tmpl"; }
mk "" "" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
n=$(grep -c 'qjs_aot_array_const_b' "$W/u.c")
[ "$n" -ge 2 ] || { echo "FAIL array_const: $n literals made in a region, want at least 2"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
bad=0
while IFS='|' read -r LP_ TL_; do
  mk "$LP_" "$TL_" > "$W/v.js"
  "$B/qjsc" --aot-input "$W/v.js" "$W/v.bc" > /dev/null || exit 2
  "$W/run-plain" "$W/v.bc" > "$W/plain.txt" 2>&1
  "$W/run-aot" "$W/v.bc" > "$W/aot.txt" 2>&1
  if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL array_const with [$LP_] [$TL_]"; diff "$W/plain.txt" "$W/aot.txt" | head -4; bad=1; fi
done <<'CASES'
|
|Object.defineProperty(Array.prototype, 3, { set: function (v) { globalThis.sink = v; }, configurable: true }); r.push(k_array_const(100));
|Array.prototype.push = function () { return 0; }; r.push(k_array_const(3000));
if (i === 40) a.length = 1;|
if (i === 40) a.x = 1;|r.push(k_array_const(100));
|Array.prototype[1] = 9; r.push(k_array_const(100));
|Object.freeze(Array.prototype); r.push(k_array_const(100));
CASES
[ $bad = 0 ] && echo "ok   array_const: fresh arrays each pass, kept arrays, an indexed setter, replaced push and a changed array equal the plain run"
exit $bad
