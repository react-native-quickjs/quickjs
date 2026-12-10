#!/bin/bash
#
# inline-length-read-test.sh -- a field read inside a call-site body that is inlined into its caller reads the property named in the callee's code.
#
# `last(stack)` is `stack[stack.length - 1]`, inlined into `f`. The inlined `.length` read asked the absent-name cache about the atom at the same offset of
# the caller's code (a different name, absent from an array), took "absent", and read `undefined` as the length; `lic.t` then threw on a stack that has
# an element. The atom must come from the callee's bytecode.
#
#   tools/aot/inline-length-read-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/inline-length-read-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function last(stack) { return stack[stack.length - 1]; }
function f(stack, node) {
  var r = 0;
  var lic = last(stack);
  if (stack.length > 0 && lic.t && lic.t[0] >= node) r = 1;
  return r;
}
var h = 0, k, errk = -1, msg = "";
for (k = 0; k < 3000; k++) {
  try {
    var st = (k % 3) ? [{ t: [k] }] : [];
    h = (h * 31 + f(st, k % 5)) | 0;
  } catch (e) { errk = k; msg = String(e); break; }
}
globalThis.result = errk < 0 ? 0 : errk * 1000 + msg.length;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q "q2_abs_hit(ctx, &ab_" "$W/u.c" || { echo "FAIL inline length read: no absent-name read is compiled (the test checks nothing)"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
(cat "$W/p.js"; echo 'console.log(globalThis.result);') | node > "$W/node.txt"
if [ "$(head -1 "$W/plain.txt")" = "$(cat "$W/node.txt")" ] && [ "$(head -1 "$W/aot.txt")" = "$(cat "$W/node.txt")" ]; then
  echo "ok   inline length read: $(cat "$W/node.txt")"
else
  echo "FAIL inline length read"; head -1 "$W/plain.txt" "$W/aot.txt" "$W/node.txt"
  exit 1
fi
