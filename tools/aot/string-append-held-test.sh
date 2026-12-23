#!/bin/bash
#
# string-append-held-test.sh -- `s += x` never changes a string that a function further up still holds.
#
# The program is tests/differential/corpus/string-append-held.js, run as qjsc writes it (where appends are made in place), plain and compiled.
# Every line but the last must report 0 changed strings.
#
#   tools/aot/string-append-held-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/string-append-held-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
sed 's/^print(out.join(.*$/globalThis.result = out.join("\\n");/' "$ROOT/tests/differential/corpus/string-append-held.js" > "$W/t.js"
grep -q '^globalThis.result' "$W/t.js" || exit 2
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL string append held: compiled code did not run"; exit 1; }
for x in plain aot; do
  [ "$(grep -c ' 0 $' "$W/$x.txt")" = 22 ] && grep -qx 'long 20000 40000 249965 890123456789 yxyxy' "$W/$x.txt" ||
    { echo "FAIL string append held: $x"; grep -v ' 0 $' "$W/$x.txt" | head -20; exit 1; }
done
echo "ok   string append held: $(wc -l < "$W/plain.txt") lines"
