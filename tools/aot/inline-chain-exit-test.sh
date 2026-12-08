#!/bin/bash
#

#
# A chain of calls inlined several levels deep, with a cold arm in a middle callee, is emitted with its inlined callees: the generator does not
# refuse the plan, and the cold arm and a receiver of other types give the plain run's answers.
#
#   tools/aot/inline-chain-exit-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/string-cursor-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
function cc6(o, x) { return x + o.v; }
function cc5(o, x) { return cc6(o, x + 1) + o.k; }
function cc4(o, x) { var r = cc5(o, x); return r > 1000000 ? r - 1000000 : r; }
function cc3(o, x) { return cc4(o, x ^ 5) + 1; }
function cc2(o, x) { return cc3(o, x + 2); }
function cc1(o, x) { return cc2(o, x) + o.v; }
function kChain(n) {
  var o = { v: 3, k: 4 }, i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + cc1(o, i & 1023)) | 0;
  return h;
}
var out = ['train ' + kChain(20000)];
if (!TRAIN) {
  out.push(kChain(20000));
  /* the cold arm of the chain: a result above the bound, and a receiver whose fields are not numbers */
  var big = { v: 700000, k: 400000 };
  var h = 0, i;
  for (i = 0; i < 50; i++) h = (h * 31 + cc1(big, i)) | 0;
  out.push(h);
  out.push(String(cc1({ v: 'a', k: 'b' }, 1)));
}
var text = out.join(NL), hsh = 0, j;
for (j = 0; j < text.length; j++) hsh = (hsh * 31 + text.charCodeAt(j)) | 0;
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
if grep -q "refused: internal inconsistency" "$W/gen.log"; then echo "FAIL inline chain exit: the inlining plan was refused"; grep "refused" "$W/gen.log" | head -2; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   inline chain exit: result $(cat "$W/plain.txt")"
else
  echo "FAIL inline chain exit"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
