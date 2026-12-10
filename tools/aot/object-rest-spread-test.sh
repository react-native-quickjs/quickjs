#!/bin/bash
#
# object-rest-spread-test.sh -- an object rest `{x, ...r} = o` leaves the excluded names out of r in a unit that also compiles a spread literal.
#
# The unit learns a final shape for a spread literal's object (the source's properties first, the literal's own keys after) and makes the
# object in that shape. An object rest runs the same copy with a register of excluded names; the learned shape holds every source
# property, so a rest made in it keeps `x`. The compiled copy must make the rest by the step when that register holds an object.
#
#   tools/aot/object-rest-spread-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/object-rest-spread-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function rest(n) { var o = { x: 1, y: 2 }; var { x, ...r } = o; return x + Object.keys(r).length + n; }
function spread(n) { var b = { x: 5, y: 6 }; var c = { ...b, z: 10 }; return c.z + Object.keys(c).length + n; }
var out = [], k;
for (k = 0; k < 300; k++) out.push(rest(k) + ':' + spread(k));
var text = out.join(' '), h = 0, i;
for (i = 0; i < text.length; i++) h = (h * 31 + text.charCodeAt(i)) | 0;
globalThis.result = h;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q 'qjs_aot_spread_shape' "$W/u.c" || { echo "FAIL object rest spread: no spread literal is compiled (the test checks nothing)"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
node -e '
function rest(n) { var o = { x: 1, y: 2 }; var { x, ...r } = o; return x + Object.keys(r).length + n; }
function spread(n) { var b = { x: 5, y: 6 }; var c = { ...b, z: 10 }; return c.z + Object.keys(c).length + n; }
var out = [], k; for (k = 0; k < 300; k++) out.push(rest(k) + ":" + spread(k));
var text = out.join(" "), h = 0, i; for (i = 0; i < text.length; i++) h = (h * 31 + text.charCodeAt(i)) | 0; console.log(h);' > "$W/node.txt"
if [ "$(head -1 "$W/plain.txt")" = "$(cat "$W/node.txt")" ] && [ "$(head -1 "$W/aot.txt")" = "$(cat "$W/node.txt")" ]; then
  echo "ok   object rest with a compiled spread: $(cat "$W/node.txt")"
else
  echo "FAIL object rest with a compiled spread"; head -1 "$W/plain.txt" "$W/aot.txt" "$W/node.txt"
  exit 1
fi
