#!/bin/bash
#
# callee-dispatch-test.sh -- a method call whose receivers are plain objects of one shape is dispatched on the callee.
#
# A dispatcher object is swapped between two object literals of the same shape (no constructor names them), whose methods are functions the program
# stores once in globals; the loop calls `Disp.f(i)` and `Disp.g(i)`. The same program then runs with a third object, a method replaced by another
# function, a method that is not a function, and a callee that throws: each gives the plain run's answers.
#
#   tools/aot/callee-dispatch-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/callee-dispatch-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.tmpl" <<'JS'
var Disp = null;
function mountF(x) { return x + 1; }
function updateF(x) { return x * 2; }
function mountG(x) { return x - 3; }
function updateG(x) { return x ^ 5; }
function otherF(x) { return x + 100; }
var OnMount = { f: mountF, g: mountG };
var OnUpdate = { f: updateF, g: updateG };
var Third = { f: otherF, g: updateG };
function k_callee_dispatch(n, mode) {
  var i, h = 0;
  for (i = 0; i < n; i++) {
    Disp = (i & 1) === 0 ? OnMount : OnUpdate;
    @SWAP@
    h = (h + Disp.f(i) + Disp.g(i)) | 0;
  }
  return h;
}
var r = [k_callee_dispatch(30000, 0), k_callee_dispatch(30000, 0)];
@TAIL@
var text = r.map(String).join(','), hsh = 0, j;
for (j = 0; j < text.length; j++) hsh = (hsh * 31 + text.charCodeAt(j)) | 0;
globalThis.result = hsh;
print(text);
JS
mk() { sed -e "s&@SWAP@&$1&" -e "s&@TAIL@&$2&" "$W/p.tmpl"; }
mk "" "" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
n=$(grep -c 'rg_tf_[0-9a-f]*_[0-9]*\[1\]' "$W/u.c")
[ "$n" -ge 2 ] || { echo "FAIL callee dispatch: $n callee arms, want at least 2"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
bad=0
while IFS='|' read -r SW_ TL_; do
  mk "$SW_" "$TL_" > "$W/v.js"
  "$B/qjsc" --aot-input "$W/v.js" "$W/v.bc" > /dev/null || exit 2
  "$W/run-plain" "$W/v.bc" > "$W/plain.txt" 2>&1
  "$W/run-aot" "$W/v.bc" > "$W/aot.txt" 2>&1
  if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL callee dispatch with [$SW_] [$TL_]"; diff "$W/plain.txt" "$W/aot.txt" | head -4; bad=1; fi
done <<'CASES'
|
if (i%7===0) Disp = Third;|
|OnMount.f = updateG; r.push(k_callee_dispatch(100, 0));
|OnUpdate.g = function (x) { return x + 7; }; r.push(k_callee_dispatch(100, 0));
|OnMount.f = 5; try { r.push(k_callee_dispatch(100, 0)); } catch (e) { r.push(e.name); }
|OnUpdate.f = function (x) { if (x > 50) throw new RangeError('x'); return x; }; try { r.push(k_callee_dispatch(100, 0)); } catch (e) { r.push(e.name); }
|mountF = function (x) { return 9; }; r.push(k_callee_dispatch(100, 0));
|OnUpdate = { g: updateG, f: updateF }; r.push(k_callee_dispatch(100, 0));
CASES
[ $bad = 0 ] && echo "ok   callee dispatch: swapped objects, a third object, replaced methods, a non-function and a throwing callee equal the plain run"
exit $bad
