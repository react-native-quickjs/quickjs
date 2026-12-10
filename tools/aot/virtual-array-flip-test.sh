#!/bin/bash
#
# virtual-array-flip-test.sh -- a never-run arm of a loop that makes an array leaves the compiled body, and the loop goes on without running any
# iteration twice.
#
# The training run takes `[i, i + 1, i + 2]` on every iteration; the checked run takes `[i * 0.5, 'x', i]` from the sixth iteration on. The
# compiled body leaves at the first instruction of the arm, the interpreter runs to the join where the body could be entered again, and the
# entry cannot load the array's elements (they are not in the frame): it must hand the function to the interpreter at the join, not at the start of
# the function, or the iterations already run (their global stores) run again.
#
#   tools/aot/virtual-array-flip-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/virtual-array-flip-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var h = 0;
function mix(x) { h = (h * 31 + (x | 0) + 7) | 0; }
var T = 5;
function work(n) {
  var s = 0, i;
  for (i = 0; i < n; i++) {
    var o = i < T ? [i, i + 1, i + 2] : [i * 0.5, 'x', i];
    s += typeof o[1] === 'string' ? 7 : o[1] | 0;
    mix(s);
  }
  return s;
}
var out = [];
for (var k = 0; k < 3000; k += (k < 14 ? 1 : 97)) { h = 0; out.push(k + ':' + work(k) + ':' + h); }
var text = out.join(' '), hsh = 0, i;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
print(text);
JS
sed 's/^var T = 5;$/var T = Infinity;/' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q 'qjs_aot_array_from(ctx, vv_, 3, &t_)' "$W/u.c" || { echo "FAIL virtual array flip: the array is not virtual (the test checks nothing)"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
node -e '
let h = 0; function mix(x) { h = (h * 31 + (x | 0) + 7) | 0; }
function work(n) { var s = 0, i; for (i = 0; i < n; i++) { var o = i < 5 ? [i, i + 1, i + 2] : [i * 0.5, "x", i]; s += typeof o[1] === "string" ? 7 : o[1] | 0; mix(s); } return s; }
const out = []; for (let k = 0; k < 3000; k += (k < 14 ? 1 : 97)) { h = 0; out.push(k + ":" + work(k) + ":" + h); } console.log(out.join(" "));' > "$W/node.txt"
if cmp -s "$W/plain.txt" "$W/aot.txt" && [ "$(head -1 "$W/plain.txt")" = "$(cat "$W/node.txt")" ]; then
  echo "ok   virtual array flip: $(tr ' ' '\n' < "$W/plain.txt" | sed -n 7p)"
else
  echo "FAIL virtual array flip"; diff <(tr ' ' '\n' < "$W/plain.txt") <(tr ' ' '\n' < "$W/aot.txt") | head -5
  exit 1
fi
