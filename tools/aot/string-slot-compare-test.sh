#!/bin/bash
#
# string-slot-compare-test.sh -- a for-in key compared with constant names in a compiled function.
#
# The compare of a local variable slot with a string is decided in compiled code when both are flat strings (equal, different length, different
# content, wide characters) and by the engine otherwise. The result must be what the plain run prints.
#
#   tools/aot/cold-return-frameless-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/string-slot-compare-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function pick(o) {
  var k, s = arguments.length - 1, r = [];
  for (k in o) {
    if (k !== "key" && k != "__self" && k !== "__source") { s = (s + k.length) | 0; r.push(k); }
    if (k === "id") s = (s + 100) | 0;
  }
  return s + ":" + r.join(",");
}
function drive(objs, n) { var i, h = ""; for (i = 0; i < n; i++) h = pick(objs[i % objs.length]); return h; }
var out = [], i, W = String.fromCharCode(1078), E = String.fromCharCode(233), S = String.fromCharCode(0xd83d, 0xde00), Z = String.fromCharCode(0);
var base = [{ id: 1, key: 2, name: 3 }, { id: 4, __self: 5, extra: 6 }, { a: 1, __source: 2 }];
out.push('train ' + drive(base, 6000));
if (!TRAIN) {
  out.push(drive(base, 3000));
  var o1 = { key: 2, id: 4, 7: 5, __self: 6 }; o1[W + 'key'] = 1; o1['k' + E + 'y'] = 3;
  out.push(pick(o1));
  var o2 = { id: 4, ke: 5, keyy: 6, __sourc: 7 }; o2[S] = 1; o2['key' + Z] = 2; o2[''] = 3;
  out.push(pick(o2));
  out.push(pick([10, 20, 30]));
  out.push(pick("abc"));
  out.push(pick({ 1: 1, 2: 2, 10: 3, id: 4 }));
  var o3 = {}; o3[W] = 1;
  out.push(drive([{ id: 1, key: 1 }, o3], 1000));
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
  echo "ok   string slot compare: result $(cat "$W/plain.txt")"
else
  echo "FAIL string slot compare"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
