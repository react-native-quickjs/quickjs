#!/bin/bash
#
# cpool-bitwise-test.sh -- a bitwise op with a number constant beyond int32 in a compiled function.
#
# The constant goes through ToInt32 when the unit is generated; results must equal the plain run.
#
#   tools/aot/cpool-bitwise-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/cpool-bitwise-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function h1(h, c) { h ^= 0x9e3779b9; h = (h ^ (h >>> 15)) * 0x85ebca6b | 0; return (h & 0xfffffff0) ^ (c | 0xdeadbeef) ^ (c << 4294967299) ^ (h >> 4294967297) ^ (c & -2147483649); }
function drive(n, big) {
  var i, h = 7, c;
  for (i = 0; i < n; i++) { c = big ? (i * 2654435761) | 0 : i & 255; h = (h * 31 + h1(h, c)) | 0; }
  return h;
}
var out = [];
out.push('train ' + drive(6000, false));
if (!TRAIN) { out.push(drive(6000, false)); out.push(drive(6000, true)); out.push(h1(-2147483648, 2147483647)); out.push(h1(2147483647, -1)); }
var text = out.join('\n'), hsh = 0, i;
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
  echo "ok   cpool bitwise: result $(cat "$W/plain.txt")"
else
  echo "FAIL cpool bitwise"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
