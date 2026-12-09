#!/bin/bash
#
# for-of over a generator in compiled code: the generator is its own iterator and steps with the original next while nothing on
# its chain changed. Trained with the originals, then a compiled store replaces %GeneratorPrototype%.next, a `next` is put on the
# generator function's prototype, and both are put back: the results must equal the interpreter's at every step.
#
#   tools/aot/gen-for-of-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/gen-for-of-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
function* g3(n) { yield n; yield n + 1; yield n + 2; }
var GP = Object.getPrototypeOf(g3.prototype), origNext = GP.next;
function stop() { return { done: true, value: undefined }; }
function setGP(f) { GP.next = f; }
function setOwn(f) { g3.prototype.next = f; }
function kGen(n, mode) {
  var i, h = 0, x;
  for (i = 0; i < n; i++) {
    if (mode === 1 && i === (n >> 1)) setGP(stop);
    if (mode === 2 && i === (n >> 1)) setOwn(stop);
    for (x of g3(i & 7)) h = (h * 3 + x) | 0;
  }
  setGP(origNext);
  delete g3.prototype.next;
  return h;
}
var out = ['train ' + kGen(3000, 0)];
if (!TRAIN) { out.push(kGen(3000, 0)); out.push(kGen(3000, 1)); out.push(kGen(3000, 0)); out.push(kGen(3000, 2)); out.push(kGen(3000, 0)); }
print(out.join(NL));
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
if ! grep -q "qjs_aot_iter_next\|ROP_for_of_start\|for_of_start" "$W/u.c"; then echo "FAIL gen for-of: no for-of emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   gen for-of: result $(cat "$W/plain.txt")"
else
  echo "FAIL gen for-of"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
