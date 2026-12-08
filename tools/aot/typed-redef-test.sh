#!/bin/bash
#
# typed-redef-test.sh -- values that live across a store to a global, and the arguments of inlined calls, keep their int type.
#
# A chain of five functions, each storing to and reading module-level variables, called with an int argument from a loop that also stores to a global. Trained
# with ints, the same program then runs with an argument that is a double, a string or an object whose valueOf runs code, a module variable that holds a double
# or a string, and values that overflow an int: each gives the plain run's answers (a guard that fails leaves for the generic code).
#
#   tools/aot/typed-redef-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/typed-redef-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.tmpl" <<'JS'
var wipRoot = 0, wipLanes = 0, wipPhase = 0, ctxDepth = 0, renderStart = 0, didSchedule = 0, rootExit = 0, pendingCount = 0;
function ms5(x) { return wipRoot + x + ctxDepth; }
function ms4(x) { ctxDepth++; var r = ms5(x) + renderStart; ctxDepth--; return r; }
function ms3(x) { if (wipPhase === 2) didSchedule = (didSchedule + 1) | 0; return ms4(x) + wipLanes; }
function ms2(x) { var prev = rootExit; rootExit = x & 3; var r = ms3(x) ^ rootExit; rootExit = prev; return r; }
function ms1(x) { pendingCount = (pendingCount + 1) | 0; return ms2(x) + pendingCount; }
function k_var_module_state(n) {
  var i, h = 0;
  wipRoot = @R@; wipLanes = @L@; wipPhase = 0; ctxDepth = 0; renderStart = 11; didSchedule = 0; rootExit = 0; pendingCount = 0;
  for (i = 0; i < n; i++) {
    wipPhase = i & 3;
    h = (h * 31 + ms1(@A@)) | 0;
  }
  return (h + didSchedule + pendingCount) | 0;
}
var r = [k_var_module_state(30000), k_var_module_state(30000), k_var_module_state(5)];
var text = r.map(String).join(','), hsh = 0, j;
for (j = 0; j < text.length; j++) hsh = (hsh * 31 + text.charCodeAt(j)) | 0;
globalThis.result = hsh;
print(text);
JS
mk() { local a=${3//&/\\&}; sed -e "s/@R@/$1/g" -e "s/@L@/$2/" -e "s/@A@/$a/" "$W/p.tmpl"; }
mk 7 3 'i & 255' > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# the redefinitions of a register across a global store and the arguments of inlined calls are int locals copied from one another (2 without, many with)
n=$(grep -cE '^ +r[0-9]+_i[0-9]+ = r[0-9]+_i[0-9]+;' "$W/u.c")
[ "$n" -ge 10 ] || { echo "FAIL typed redef: $n int-to-int copies, want at least 10"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
bad=0
while read -r R_ L_ A_; do
  mk "$R_" "$L_" "$A_" > "$W/v.js"
  "$B/qjsc" --aot-input "$W/v.js" "$W/v.bc" > /dev/null || exit 2
  "$W/run-plain" "$W/v.bc" > "$W/plain.txt" 2>&1
  "$W/run-aot" "$W/v.bc" > "$W/aot.txt" 2>&1
  if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL typed redef with R=$R_ L=$L_ A=$A_"; diff "$W/plain.txt" "$W/aot.txt" | head -4; bad=1; fi
done <<'CASES'
7 3 i&255
7 3 (i&255)+0.5
7 3 (i&1)?'4':i
7 3 (i&255)*2147483
7 3 {valueOf(){return i&255}}
1.5 3 i&255
'7' 3 i&255
7 1.5 i&255
7 '3' i&255
2147483647 2147483647 i&255
7 3 i<20000?i&255:i*100000
CASES
[ $bad = 0 ] && echo "ok   typed redef: ints, doubles, strings, objects and overflowing sums equal the plain run"
exit $bad
