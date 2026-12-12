#!/bin/bash
#
# elem-name-profile-test.sh -- an element site that reads by name and by index.
#
# `o = o[k]` walks a path of names and indices (a node's field, then an element of the array it holds), so one site reads an object by
# a string key and an array by an int. The profile must record the reads by name as no dense element, or the site is compiled as an
# array read only and the body leaves on every call. The compiled run must print what the plain run prints, and the walk must not be
# gated for its exits.
#
#   tools/aot/elem-name-profile-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/elem-name-profile-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var root = { body: [{ v: 1 }, { v: 2 }, { v: 3 }], head: { v: 4 } };
function walk(o, ks) { for (var j = 0; j < ks.length; j++) o = o[ks[j]]; return o; }
var paths = [["body", 0, "v"], ["body", 2, "v"], ["head", "v"], ["body", 1]];
var out = [], s = 0, i;
for (i = 0; i < 4000; i++) { var r = walk(root, paths[i & 3]); s = (s + (typeof r === "number" ? r : r.v)) | 0; }
out.push("walk " + s);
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
  echo "FAIL element by name: output differs"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
if grep -qE "^aot gated fn=walk " "$W/aot.err"; then
  echo "FAIL element by name: walk is gated for its exits"; grep -E "^aot gated fn=walk " "$W/aot.err"; exit 1
fi
echo "ok   an element site read by name and by index stays compiled: result $(cat "$W/plain.txt")"
