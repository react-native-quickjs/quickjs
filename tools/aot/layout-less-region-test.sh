#!/bin/bash
#
# layout-less-region-test.sh -- a function with try/finally called from a hot loop (a compiled region inlines it).
#
# The profile sees a callee that saves a counter in a local, runs a try body that only reads, and restores the counter in its finally block.
# The same program then makes the try body throw, changes what it reads, and calls from several shapes of receiver: the compiled run must print
# what the plain run prints.
#
#   tools/aot/layout-less-region-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/layout-less-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var ctx = 0;
function Big(a, b) {
  this.a = a; this.b = b; this.f2 = null; this.f3 = null; this.f4 = null; this.f5 = null; this.f6 = null; this.f7 = null; this.f8 = null;
  this.f9 = null; this.f10 = null; this.f11 = null; this.f12 = null; this.f13 = null; this.f14 = null; this.f15 = null; this.f16 = 0; this.lanes = 0;
}
function mk(a, b) { return new Big(a, b); }
var hook = function (b, i) { };
function inner(box, i) { return (box.lanes + box.b + i + ctx) | 0; }
function work(box, i) {
  var prev = ctx;
  ctx |= 2;
  try {
    return inner(box, i);
  } finally {
    ctx = prev;
  }
}
function loop(n) {
  var box = mk(5, 7), h = 0, i;
  box.lanes = 5;
  ctx = 0;
  for (i = 0; i < n; i++) { hook(box, i); h = (h * 31 + work(box, i)) | 0; }
  return (h + ctx) | 0;
}
function other(b) { return (b.a + b.b + b.count) | 0; }
var out = [], t = 0, i;
var extra = mk(1, 2); extra.count = 3;     /* the class has a longer shape: its layout is a prefix of another's */
for (i = 0; i < 60; i++) t = (t + loop(3000) + other(extra)) | 0;
out.push('train ' + t);
if (!TRAIN) {
  out.push(loop(50));
  hook = function (b, i) { if (i === 3) { delete b.b; b.b = 100; } };           /* a base field moves to the end */
  out.push(loop(50));
  hook = function (b, i) { if (i === 5) { delete b.lanes; } };                  /* a base field is gone */
  try { out.push(loop(50)); } catch (e) { out.push('E'); }
  hook = function (b, i) { if (i === 4) { b.count = i; b.zz = 1; } };           /* fields appended */
  out.push(loop(50));
  hook = function (b, i) { if (i === 2) { Object.defineProperty(b, 'lanes', { get: function () { return 11; } }); } };
  out.push(loop(50));
  hook = function (b, i) { if (i === 6) { Object.setPrototypeOf(b, { lanes: 1 }); } };
  out.push(loop(50));
}
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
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
  echo "ok   a class with no layout in a region: result $(cat "$W/plain.txt")"
else
  echo "FAIL a class with no layout in a region"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
