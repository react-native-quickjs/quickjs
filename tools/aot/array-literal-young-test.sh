#!/bin/bash
#
# array-literal-young-test.sh -- the inline push and pop on an array literal keep its elements' counts right.
#
# `[o, '+', o]` is built in the nursery, where an array holds its elements uncounted. The inline `pop` handed an element out as an owned reference the
# array never held, and the inline `push` counted one into it; the counts drifted until a collection freed a live object (an abort in the reconcile).
# A nursery array's push stores uncounted and its pop takes a reference of its own.
#
#   tools/aot/array-literal-young-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/array-literal-young-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function f(n, o) {
  var stack = [o, '+', o];
  var acc = 0;
  for (var i = 0; i < 6; i++) {
    var a = stack.pop();
    var b = stack.pop();
    var c = stack.pop();
    acc += b.length;
    stack.push(c);
    stack.push(b);
    stack.push(a);
  }
  return acc + stack.length;
}
var h = 0, o = { z: 1 };
for (var k = 0; k < 200000; k++) h = (h * 31 + f(k & 63, o)) | 0;
globalThis.result = h;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
(cat "$W/p.js"; echo 'console.log(globalThis.result);') | node > "$W/node.txt"
if [ "$(head -1 "$W/plain.txt")" = "$(cat "$W/node.txt")" ] && [ "$(head -1 "$W/aot.txt")" = "$(cat "$W/node.txt")" ]; then
  echo "ok   array literal of young objects: $(cat "$W/node.txt")"
else
  echo "FAIL array literal of young objects"; head -3 "$W/plain.txt" "$W/aot.txt" "$W/node.txt"
  exit 1
fi
