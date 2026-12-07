#!/bin/bash
#

#
# A yield* over an Array or a string calls the iterator's next itself: the start must hand it a real iterator and next method, not the for-of
# cursor. Replaced iteration methods, a return on the iterator chain and holey arrays must give the plain run's answers.
#
#   tools/aot/yield-star-cursor-test.sh <qjsaot> <bind-dir> [workdir]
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
var AI = Object.getPrototypeOf([][Symbol.iterator]());
function* overArray(a) { yield* a; }
function* overString(s) { yield* s; }
function* overPair(a) { var r = yield* a; return r; }
function* nestedStar(a) { yield 0; yield* overArray(a); yield* [9, 8]; }
function collect(g) { var r = [], x; for (x of g) r.push(x); return r.join(); }
function run(n) {
  var h = 0, i;
  for (i = 0; i < n; i++) {
    h = (h * 31 + collect(overArray([1, 2, i & 3])).length + collect(overString("ab" + (i & 1))).length + collect(nestedStar([i & 7])).length) | 0;
  }
  return h;
}
var out = ['train ' + run(3000)];
if (!TRAIN) {
  out.push(run(3000));
  out.push(collect(overArray([1, 2, 3])) + ' ' + collect(overString("xyz")) + ' ' + collect(nestedStar([5, 6])));
  var g = overArray([1, 2, 3]); g.next(); out.push(JSON.stringify([g.return(7), g.next()]));
  var logRet = []; AI.return = function () { logRet.push("r"); return {}; };
  g = overArray([1, 2, 3]); g.next(); g.return(1); out.push(logRet.length);
  delete AI.return;
  out.push(collect(overArray(new Set([4, 5]))) + ' ' + collect(overArray(new Map([[1, 2]]).keys())));
  var holey = [1, , 3]; out.push(collect(overArray(holey)));
  var shadow = 0, orig = Array.prototype[Symbol.iterator];
  Array.prototype[Symbol.iterator] = function () { shadow++; return orig.call(["Q"]); };
  out.push(collect(overArray([1, 2])) + ' ' + shadow);
  Array.prototype[Symbol.iterator] = orig;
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
  echo "ok   yield star cursor: result $(cat "$W/plain.txt")"
else
  echo "FAIL yield star cursor"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
