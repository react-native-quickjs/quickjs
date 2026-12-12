#!/bin/bash
#
# nursery-append-test.sh -- a string built by `s += x` while a young object is alive is extended in place.
#
# While the nursery holds cells, an append cannot prove that no young object holds the string, so it copies it (and past the rope length
# makes a rope). The first such refusal asks for a nursery collection at the next safepoint; the appends after it extend the string in
# place, so the finished string is flat and the compiled reader's charCodeAt never leaves for a rope. Young objects that hold snapshots of
# a growing string keep the text they were given. The compiled run must print what the plain run prints, and the reader must not exit.
#
#   tools/aot/nursery-append-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/nursery-append-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function mk(i) { return { a: i, b: i + 1 }; }
function build(n) { var keep = mk(n), s = '', j = 0; while (j < n) s += String.fromCharCode(65 + j++ % 26); return keep.a === n ? s : ''; }
// young objects hold snapshots of the string while it grows: each must keep the text it was given
function snaps(n) { var s = '', j = 0, held = [], k, t = ''; while (j < n) { s += String.fromCharCode(97 + j++ % 26); if (j % 997 === 0) held.push({ v: s }); }
  for (k = 0; k < held.length; k++) t += held[k].v.length + ':' + held[k].v.charCodeAt(held[k].v.length - 1) + ' '; return t + s.length; }
function sum(s) { var t = 0, i; for (i = 0; i < s.length; i++) t = (t + s.charCodeAt(i)) | 0; return t; }
var out = [], k, r = 0;
for (k = 0; k < 40; k++) r = (r + sum(build(20000))) | 0;
out.push('total ' + r);
out.push('short ' + sum(build(10)) + ' empty ' + sum(build(0)));
for (k = 0; k < 3; k++) out.push('snaps ' + snaps(12000));
var text = out.join('\n'), hsh = 0;
for (k = 0; k < text.length; k++) hsh = (hsh * 31 + text.charCodeAt(k)) | 0;
globalThis.dump = text;
globalThis.result = hsh;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 10 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2> "$W/stats.txt"
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "FAIL nursery append: output differs"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
# The reader ran compiled on every call and never left it for a rope.
if ! grep -qE '^unit-stats fn=sum .* enters=4[0-9] exits=0 ' "$W/stats.txt"; then
  echo "FAIL nursery append: the string was not extended in place"; grep -E '^unit-stats fn=sum' "$W/stats.txt"
  exit 1
fi
echo "ok   string extended in place while the nursery holds cells: result $(cat "$W/plain.txt")"
