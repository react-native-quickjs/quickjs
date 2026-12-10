#!/bin/bash
#
# map-entry-young-test.sh -- the entry array a Map iterator hands out outlives the young collection that follows its storing.
#
# A Map iterator's `[key, value]` entry is a nursery array, and the caller receives its creation count as an owned reference. A native caller
# (Array.from, spread, new Map) stores that reference into an old array; a young cell held only by such a count was not a root of the next young
# collection, so the collection reclaimed it under the old array and the array read another cell's contents (and the reconcile aborted on the
# freed cell's count). The iterator now notes the entry as a root.
#
#   tools/aot/map-entry-young-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/map-entry-young-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function churn() {
  var junk = [];
  for (var j = 0; j < 200; j++) junk.push({ j: j, s: 's' + j, a: [j, j + 1], b: [j, 2] });
  return junk.length;
}
function f(rounds, which) {
  var m = new Map();
  for (var i = 0; i < 6; i++) m.set('k' + i, { v: i });
  var h = 0;
  for (var r = 0; r < rounds; r++) {
    var a;
    if (which == 0) a = Array.from(m);
    else if (which == 1) a = [...m];
    else if (which == 2) a = Array.from(m.entries());
    else if (which == 3) a = Array.from(new Map(m));
    else if (which == 4) { a = []; for (var e of m) a.push(e); }
    else if (which == 5) a = Array.from(m, function (x) { return x; });
    else a = Array.from(m.entries()).map(function (x) { return x; });
    h = (h + churn()) | 0;
    for (var k = 0; k < a.length; k++) h = (h + a[k][1].v + a[k][0].length) | 0;
  }
  return h;
}
var out = [];
for (var w = 0; w < 7; w++) out.push(f(30000, w));
globalThis.result = out.join(',').length + out.reduce(function (s, x) { return (s + x) | 0; }, 0);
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
  echo "ok   Map entries stored by natives: $(cat "$W/node.txt")"
else
  echo "FAIL Map entries stored by natives"; head -3 "$W/plain.txt" "$W/aot.txt" "$W/node.txt"
  exit 1
fi
