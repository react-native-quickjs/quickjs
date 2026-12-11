#!/bin/bash
#
# escaped-method-home-test.sh -- a method the engine calls implicitly (toString) does not hand its home object to unknown code.
#
# `toString` is stored under a name the engine calls on its own, so the method escapes. Its closure only holds the object it is defined on for its own
# `super` reads: the class prototype and the methods on it stay modelled, and calls through an instance keep their one target. The program trains
# `total` on one class and then runs a subclass whose methods call `super`: the compiled run must print what the plain run prints.
#
#   tools/aot/escaped-method-home-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/escaped-method-home-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
class Vec { constructor(x) { this.x = x; } add(o) { return new Vec(this.x + o.x); } dot(o) { return this.x * o.x; } toString() { return 'V' + this.x; } }
var a = new Vec(3), b = new Vec(4);
function total(n) { var s = 0, i; for (i = 0; i < n; i++) s += a.dot(b) + a.add(b).x; return s; }
var out = [], k, r = 0;
for (k = 0; k < 300; k++) r += total(200);
out.push('train ' + r);
if (!TRAIN) {
  class Sub extends Vec { dot(o) { return super.dot(o) + 1; } add(o) { return super.add(o); } toString() { return 'S' + super.toString(); } }
  a = new Sub(5); b = new Sub(2);
  out.push(String(total(10)));
  out.push(String(a) + ' ' + String(a.add(b)));
}
globalThis.dump = out.join('\n');
globalThis.result = out.join('\n').length;
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
sed '/^if (!TRAIN) {$/,/^}$/d' "$W/p.js" > "$W/facts.js"
"$B/qjsc" --aot-input "$W/facts.js" "$W/facts.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/facts.qjsprof" "$B/run-prof" "$W/facts.bc" > /dev/null || exit 2
"$gen" --facts "$W/facts.txt" --out "$W/f.c" --layout-header "$W/f-l.h" --profile "$W/facts.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/facts.bc" > "$W/facts.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# The calls of the loop through the instance keep their targets.
if ! grep -qE '^call total:[0-9]+ \(loop\) \.dot -> \[dot\]( |$)' "$W/facts.txt" || ! grep -qE '^call total:[0-9]+ \(loop\) \.add -> \[add\]( |$)' "$W/facts.txt"; then
  echo "FAIL escaped method: the calls through an instance lost their targets"; grep -E '^call total' "$W/facts.txt" | head -4; exit 1
fi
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
  echo "ok   escaped method keeps its home object modelled: result $(cat "$W/plain.txt")"
else
  echo "FAIL escaped method home object"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
