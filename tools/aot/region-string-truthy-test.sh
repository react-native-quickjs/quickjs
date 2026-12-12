#!/bin/bash
#
# region-string-truthy-test.sh -- a branch on a string inside a region.
#
# A string is true when it is not empty. The region branches on a flat string's length in line instead of leaving at the branch, so
# a loop that tests a string on every call (`if (!o.type)` over objects whose type is a name or empty) stays compiled; a rope still leaves.
# The compiled run must print what the plain run prints, the loop must be a region, and it must not be gated for its exits.
#
#   tools/aot/region-string-truthy-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-string-truthy-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var xs = [{ type: "a" }, { type: "" }, { type: "ccc" }, { type: "bb" }, { type: "" }, { type: "d" }];
function Q(t) { this.t = t; }
var bag = [];
function cnt(arr) {
  var h = 0, k;
  for (k = 0; k < arr.length; k++) {
    var t = arr[k].type;
    if (!t) h += 1;
    if (t) h += 2;
    var q = new Q(t);
    if (q.t) h += 4;
    bag.push(q);
  }
  return h;
}
var out = [], s = 0, i;
for (i = 0; i < 2000; i++) s = (s + cnt(xs)) | 0;
out.push("strings " + s);
var r1 = "ro"; r1 += "pe"; var r2 = "\u0101";
out.push(String(cnt([{ type: r1 }, { type: r2 }, { type: "x" + r1 }, { type: NaN }, { type: -0 }, { type: 2.5 }, { type: 7n }, { type: Symbol.iterator }])));
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --report "$W/report" --profile "$W/p.qjsprof" \
  --min-calls 10 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2> "$W/aot.err"
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "FAIL string branch: output differs"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
h=$(grep -E "^func cnt " "$W/report" | grep -oE 'hex=[0-9a-f]+' | head -1 | cut -d= -f2)
if ! grep -qE "^fast region hex=$h ok" "$W/report"; then
  echo "FAIL string branch: the loop of cnt is not a region"; grep -E "^fast region hex=$h" "$W/report"; exit 1
fi
if grep -qE "^aot gated fn=cnt " "$W/aot.err"; then
  echo "FAIL string branch: cnt is gated for its exits"; grep -E "^aot gated fn=cnt " "$W/aot.err"; exit 1
fi
echo "ok   branches on strings in a region: result $(cat "$W/plain.txt")"
