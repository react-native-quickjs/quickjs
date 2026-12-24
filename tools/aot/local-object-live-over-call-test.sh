#!/bin/bash
#
# local-object-live-over-call-test.sh -- a field of a local object that is never made keeps its value alive over a call.
#
# The field is only in a register beyond those of the function. When the callee causes a collection, the value must still be found there.
#
#   tools/aot/local-object-live-over-call-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/local-object-live-over-call-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
let sink = null, seen = 0;
function churn(n) { for (let i = 0; i < n; i++) sink = { a: [i], b: "g" + i, c: { d: i } }; }
function tag(n, v) { churn(n); seen = v.length; return n + v.length; }
function text(n) { let s = ""; for (let i = 0; i < n; i++) s += "ab"; return s; }
function late(i, n) { const o = { s: text(5 + i % 3) }; const held = o.s; o.s += "TAIL" + i; tag(n, held); return tag(1, o.s) + o.s; }
function late2(i, n) { const o = { s: text(5 + i % 3) }; const held = o.s; o.s += "TAIL"; tag(n, held); tag(1, o.s); return o.s; }
function late3(i, n) { const o = { s: [i] }; const held = o.s; o.s = [i, held.length + 1, i]; tag(n, held); tag(1, o.s); return o.s.join(); }
let h = 0;
function mix(s) { for (let i = 0; i < s.length; i++) h = (h * 31 + s.charCodeAt(i)) | 0; }
for (let i = 0; i < 300; i++) { const n = i % 30 === 29 ? 60000 : 2; mix(late(i, n)); mix(late2(i, n)); mix(late3(i, n)); if (i % 30 === 29) print(i, h, late(i, n), late2(i, n), late3(i, n)); }
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL local-object-live-over-call-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL local-object-live-over-call-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL local-object-live-over-call-test: nothing printed"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL local-object-live-over-call-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL local-object-live-over-call-test: no compiled code ran"; exit 1; }
echo "PASS local-object-live-over-call-test"
