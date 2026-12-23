#!/bin/bash
#
# bigint-fused-release-test.sh -- the product inside `a * b + c` is released when it is a big integer.
#
# Compiled code computes the four fused forms in place for numbers and leaves big integers to the engine. The compiled run must print what the
# plain run prints, and ten times the iterations must not take more memory, in both.
#
#   tools/aot/bigint-fused-release-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/bigint-fused-release-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false, ROUNDS = 400;
// Reflect.apply calls the function from the engine, so it runs as itself and is not part of its caller
function rounds(s, n) { let r = s; for (let i = 0; i < n; i++) { r = s * s + s; r = s * s - s; r = s + s * s; r = s - s * s; } return r; }
function run(s, n) { return Reflect.apply(rounds, null, [s, n]); }
var out = [], h = 0;
for (var k = 0; k < 400; k++) h = (h + run(k, 20) + run(k + 0.5, 3)) % 1000003;
out.push('train ' + h);
if (!TRAIN) {
  var big = 3n ** 4000n;
  out.push(run(big, ROUNDS) === big - big * big, run(7n, 5), run(0, 1), Object.is(run(-0, 1), 0), run('6', 2), run({ valueOf: function () { return 5; } }, 1));
  try { run({ valueOf: function () { return this.n = this.n ? 1 : 1n; } }, 1); } catch (e) { out.push(e.name + ' ' + e.message); }
}
globalThis.result = out.join('\n');
JS
sed 's/TRAIN = false/TRAIN = true/' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed "s/ROUNDS = 400;/ROUNDS = 20000;/" "$W/t.js" > "$W/long.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1; [ "$(wc -l < "$W/plain.txt")" = 8 ] || { echo "FAIL the plain run"; exit 1; }
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
# JS_Call enters a bound function's compiled body directly and does not count it
grep -q '^aot: unit=1 .*bound=[1-9].* disabled=0' "$W/stats.txt" || { echo "FAIL bigint fused release: no compiled function is bound"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL bigint fused release"; diff "$W/plain.txt" "$W/aot.txt"; exit 1; }
# peak resident memory in KB; the long program is compiled by the bind-dir's own compiler, as the short one is
"$B/qjsc" --aot-input "$W/long.js" "$W/long.bc" > /dev/null || exit 2
peak() { python3 -c 'import resource, subprocess, sys
subprocess.run(sys.argv[1:], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)' "$@"; }
for x in plain aot; do
  a=$(peak "$W/run-$x" "$W/t.bc"); b=$(peak "$W/run-$x" "$W/long.bc")
  [ "$b" -lt $((a + 8000)) ] || { echo "FAIL bigint fused release: $x takes $a KB for 400 rounds, $b KB for 20000"; exit 1; }
done
echo "ok   bigint fused release: $(wc -l < "$W/plain.txt") lines"
