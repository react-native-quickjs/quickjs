#!/bin/bash
#
# cold-return-frameless-test.sh -- a compiled function whose early return the profile never took.
#
# `pop` returns at once on an empty stack; the training run never does. The body is compiled frameless with an exit at that block, and the run that
# does take it (and every other path) must print what the plain run prints.
#
#   tools/aot/cold-return-frameless-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/cold-return-frameless-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var stack = [], top = -1;
function pop(c) {
  if (top < 0) return;
  c.cur = stack[top];
  stack[top] = null;
  top--;
}
function push(c, v) { top++; stack[top] = c.cur; c.cur = v; }
function drive(n) {
  var c = { cur: 0 }, i, h = 0;
  for (i = 0; i < n; i++) { push(c, i); push(c, i + 1); h = (h * 31 + c.cur) | 0; pop(c); pop(c); }
  return h;
}
var out = [], i;
out.push('train ' + drive(5000));
if (!TRAIN) {
  var c = { cur: 7 };
  pop(c); pop(c);
  out.push('empty ' + c.cur + ' ' + top);
  push(c, 1); pop(c); pop(c); pop(c);
  out.push('after ' + c.cur + ' ' + top + ' ' + stack.length);
  out.push(drive(300));
  for (i = 0; i < 5; i++) pop(c);
  out.push('end ' + c.cur + ' ' + top);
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
  echo "ok   cold return frameless: result $(cat "$W/plain.txt")"
else
  echo "FAIL cold return frameless"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
