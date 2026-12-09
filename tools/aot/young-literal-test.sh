#!/bin/bash
#

#
# Object literals made by compiled code are born in the nursery when the unit knows young cells. Literals kept in an old array,
# a Map, a WeakMap, inside an old fiber and inside another literal, discarded ones, literals compared by identity and literals
# a getter or a frozen object sees after training live across many nursery collections and give the plain run's answer.
#
#   tools/aot/young-literal-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/young-literal-test}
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
    if ((i & 63) === 0) keep.push(o);
    if ((i & 255) === 3) m.set(i, o);
    if ((i & 511) === 5) wm.set(o, i);
    hs[i & 63].p = o;
    if ((i & 7) === 0) hs[(i * 5) & 63].q = inner;
    if (o === last) h = (h + 1000) | 0;
    last = o;
    h = (h * 31 + hs[(i * 3) & 63].n + (hs[(i * 3) & 63].p === null ? 0 : hs[(i * 3) & 63].p.c.v) + inner.w) | 0;
  }
  for (i = 0; i < keep.length; i++) h = (h * 7 + keep[i].id + keep[i].c.v) | 0;
  m.forEach(function (v, k) { h = (h * 3 + v.id - k + v.c.w) | 0; });
  for (i = 0; i < 64; i++) h = (h + (hs[i].q === null ? 1 : hs[i].q.v) + hs[i].p.id) | 0;
  if (mode === 1) { Object.freeze(keep[1]); try { keep[1].id = 5; } catch (e) {} h = (h + keep[1].id) | 0; }
  if (mode === 2) { Object.defineProperty(keep[2], "id", { get: function () { return 77; } }); h = (h + keep[2].id) | 0; }
  return h;
}
var out = ['train ' + kLit(30000)];
if (!TRAIN) {
  for (mode = 0; mode <= 2; mode++) out.push(kLit(300000));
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
if ! grep -q "qjs_aot_object_template" "$W/u.c"; then echo "FAIL young literal: no compiled literal emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   young literal: result $(cat "$W/plain.txt")"
else
  echo "FAIL young literal"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
