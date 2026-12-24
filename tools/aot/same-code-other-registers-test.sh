#!/bin/bash
#
# same-code-other-registers-test.sh -- two functions that differ only in the registers they use each run their own code.
#
# The unit finds a function by a digest of its register program. `a - b` and `b - a` are the same instructions on swapped registers, and in a build
# with 8-byte values the digest took two neighbouring registers for one, so one of the two ran the code of the other.
#
#   tools/aot/same-code-other-registers-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/same-code-other-registers-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
const down = (a, b) => b - a, up = (a, b) => a - b;
const div = (a, b) => a / b, vid = (a, b) => b / a;
function pick(a, b, c) { return a[b] + c; }
function kcip(a, b, c) { return b[a] + c; }
let s = 0;
for (let i = 1; i < 300; i++) s += down(i, 2) * 3 + up(i, 7) + div(i, 4) - vid(8, i) + pick([i, 1], 0, 2) + kcip(1, [2, i], 1);
print(s, down(1, 5), up(1, 5), div(1, 4), vid(1, 4));
print([3, 1, 2, 10, 7].sort((a, b) => b - a).join(), [3, 1, 2, 10, 7].sort((a, b) => a - b).join());
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL same-code-other-registers-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL same-code-other-registers-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL same-code-other-registers-test: nothing printed"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL same-code-other-registers-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL same-code-other-registers-test: no compiled code ran"; exit 1; }
echo "PASS same-code-other-registers-test"
