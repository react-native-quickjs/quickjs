#!/bin/bash
#
# try-region-test.sh -- a function with try/finally called from a hot loop (a compiled region inlines it).
#
# The profile sees a callee that saves a counter in a local, runs a try body that only reads, and restores the counter in its finally block.
# The same program then makes the try body throw, changes what it reads, and calls from several shapes of receiver: the compiled run must print
# what the plain run prints.
#
#   tools/aot/try-region-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/try-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var ctx = 0;
function Box(a, b) { this.a = a; this.b = b; }
function inner(box, i) { return (box.a + i + ctx) | 0; }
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
  var box = new Box(5, 7), h = 0, i;
  ctx = 0;
  for (i = 0; i < n; i++) h = (h * 31 + work(box, i)) | 0;
  return (h + ctx) | 0;
}
var out = [], t = 0, i;
for (i = 0; i < 60; i++) t = (t + loop(3000)) | 0;
out.push('train ' + t);
if (!TRAIN) {
  function thrower(box, i) { if (box.a < 0) throw new Error('neg'); return box.a + i; }
  function work2(box, i) { var prev = ctx; ctx |= 4; try { return thrower(box, i); } finally { ctx = prev; } }
  function tr(f, box, i) { try { return f(box, i) + ':' + ctx; } catch (e) { return 'E' + e.message + ':' + ctx; } }
  out.push(tr(work, new Box(1, 2), 3) + tr(work, new Box(-5, 2), 3) + tr(work, { a: 'x', b: 1 }, 2) + tr(work, { a: 1.5, b: 1 }, 2));
  out.push(tr(work2, new Box(1, 2), 3) + tr(work2, new Box(-1, 2), 3) + tr(work, null, 1));
  var big = new Box(2147483647, 1);
  out.push(tr(work, big, 1) + tr(work, big, 2));
  out.push(loop(50) + ' ' + ctx);
  Box.prototype.a = 3;
  out.push(loop(50) + ' ' + ctx);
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
  echo "ok   try/finally in a region: result $(cat "$W/plain.txt")"
else
  echo "FAIL try/finally in a region"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
