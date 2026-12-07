#!/bin/bash
#

#
# A register read after a suspension (a generator's parameter default run before its initial yield, a temporary held across a yield) is in the
# frame when the generator is resumed: the compiled run must give the plain run's answers.
#
#   tools/aot/generator-live-suspend-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/string-cursor-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
function* objDefault(a, { c } = { c: 7 }) { yield a + c; }
function* arrObjDefault([a, b], { c } = { c: 7 }) { yield a + b + c; }
function* twoDefaults(a, { c } = { c: 1 }, [d] = [2]) { yield a * 100 + c * 10 + d; }
function* usedAfter(a, { c, e = 5 } = {}) { var s = a + c; yield s; yield s + e; }
function* liveTemp(a, b) { var r = a * 3 + b * 5 + (yield a) + a + b; yield r; return r; }
function* liveTwoYields(a) { var t = a + 1, u = a * 2; var x = t + (yield t) + u; var y = x + (yield u) + t; yield y; }
function run(n) {
  var h = 0, i, it, x;
  for (i = 0; i < n; i++) {
    for (x of objDefault(i & 3)) h = (h * 31 + x) | 0;
    for (x of arrObjDefault([i & 3, 2])) h = (h * 31 + x) | 0;
    for (x of twoDefaults(i & 3)) h = (h * 31 + x) | 0;
    for (x of usedAfter(i & 3, { c: 2 })) h = (h * 31 + x) | 0;
    it = liveTemp(i & 3, 2); h = (h * 31 + it.next().value + it.next(i & 7).value) | 0;
    it = liveTwoYields(i & 3); h = (h * 31 + it.next().value + it.next(i & 5).value + it.next(3).value) | 0;
  }
  return h;
}
var out = ['train ' + run(3000)];
if (!TRAIN) {
  out.push(run(3000));
  var g = objDefault(1, { c: 4 }); out.push(JSON.stringify([g.next(), g.next()]));
  g = twoDefaults(1, undefined, undefined); out.push(JSON.stringify([g.next(), g.next()]));
  g = liveTemp(1, 2); out.push(JSON.stringify([g.next(), g.next(10), g.next()]));
}
var text = out.join(NL), hsh = 0, i;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
print(text);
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
  echo "ok   generator live across suspend: result $(cat "$W/plain.txt")"
else
  echo "FAIL generator live across suspend"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
