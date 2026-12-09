#!/bin/bash
#

#
# A loop whose counter lives in the closure's variable buffer (the function creates a closure) and steps with the fused
# read-modify-write branch: the value stored before the loop is not forwarded into the loop body, so `hs[i]` reads the
# element of the current iteration. The forwarding pass carried the preheader's facts into the loop, removing only what a
# plain store kills, and the fused update of the slot is no plain store.
#
#   tools/aot/loop-local-rmw-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/loop-local-rmw-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
var mode = 0;
function Holder() { this.p = null; this.q = null; this.n = 0; }
function setup() {
  var hs = [], i;
  for (i = 0; i < 64; i++) hs.push(new Holder());
  return hs;
}
function kLit(n) {
  var hs = setup(), keep = [], m = new Map(), wm = new WeakMap(), i, h = 0, o, inner, last = null;
  for (i = 0; i < n; i++) {
    inner = { v: i & 1023, w: 2 };
    o = { id: i, c: inner, s: "k" };
    hs[i & 63].p = o;
    if ((i & 7) === 0) hs[(i * 5) & 63].q = inner;
  }
  m.forEach(function (v, k) { h = (h * 3 + v.id - k + v.c.w) | 0; });
  for (i = 0; i < 64; i++) h = (h + (hs[i].q === null ? 1 : hs[i].q.v) + hs[i].p.id) | 0;
  if (mode === 1) { Object.freeze(keep[1]); try { keep[1].id = 5; } catch (e) {} h = (h + keep[1].id) | 0; }
  return h;
}
var out = ['train ' + kLit(30000)];
if (!TRAIN) {
  out.push(kLit(300000)); out.push(kLit(300000)); out.push(kLit(30000)); out.push(kLit(300000));
}
var text = out.join(NL), hsh = 0, i;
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
if ! grep -q "_vb = q2_var_buf(f)" "$W/u.c"; then echo "FAIL loop local rmw: no fused slot update emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   loop local rmw: result $(cat "$W/plain.txt")"
else
  echo "FAIL loop local rmw"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
