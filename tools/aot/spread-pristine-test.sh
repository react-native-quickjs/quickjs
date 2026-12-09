#!/bin/bash
#
# Spread calls, spread array literals and rest parameters in compiled code read plain arrays directly while the array iterator's
# prototypes hold the original methods; the register VM keeps that answer until a prototype changes. Trained with the originals,
# then a compiled store replaces %ArrayIteratorPrototype%.next and Array.prototype[Symbol.iterator] and puts them back: the
# results must equal the interpreter's at every step.
#
#   tools/aot/spread-pristine-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/spread-pristine-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
var AIP = Object.getPrototypeOf([][Symbol.iterator]());
var origNext = AIP.next, origIter = Array.prototype[Symbol.iterator];
function sum3(a, b, c) { return (a + b + c) | 0; }
function restParam(first, ...rest) { return (first + rest.length + (rest.length ? rest[0] : 0)) | 0; }
function setNext(f) { AIP.next = f; }
function setIter(f) { Array.prototype[Symbol.iterator] = f; }
function oneNext() { this.k = (this.k || 0) + 1; return this.k > 1 ? { done: true, value: undefined } : { done: false, value: 9 }; }
function* twoIter() { yield 3; yield 4; }
function kSpread(n, mode) {
  var args = [1, 2, 3], other = [4, 5], i, h = 0, m;
  for (i = 0; i < n; i++) {
    if (mode === 1 && i === (n >> 1)) setNext(oneNext);
    if (mode === 2 && i === (n >> 1)) setIter(twoIter);
    args[0] = i & 15;
    m = [...args, ...other];
    h = (h * 31 + sum3(...args) + restParam(i, ...other) + m.length + (m[1] | 0) + sum3.apply(null, args)) | 0;
  }
  setNext(origNext);
  setIter(origIter);
  return h;
}
var out = ['train ' + kSpread(3000, 0)];
if (!TRAIN) { out.push(kSpread(3000, 0)); out.push(kSpread(3000, 1)); out.push(kSpread(3000, 0)); out.push(kSpread(3000, 2)); out.push(kSpread(3000, 0)); }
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
if ! grep -q "qjs_aot_spread_call" "$W/u.c"; then echo "FAIL spread pristine: no fused spread call emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   spread pristine: result $(cat "$W/plain.txt")"
else
  echo "FAIL spread pristine"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
