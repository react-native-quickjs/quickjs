#!/bin/bash
#
# region-call-effect-test.sh -- a region's out-of-line call runs the callee once, also when a guard after the call fails.
#
# `step`'s loop is a region that calls `bump` out of line, then reads a field of an element. The profile comes from a training
# program that only meets one shape there; the program run meets an element of another shape, and the field read's guard fails
# after the call. The exit must resume after the call: resuming at the start of the stretch ran `bump` a second time, and the
# counter it bumps came out high. Both programs hold the same functions at the same lines, so they have the same digests.
#
# The unit's output must equal the interpreter's. The same unit generated with QJS_AOT_REGION_NOCALLEFF=1 (the old resume point)
# must differ from it, which shows the program reaches the exit after the call.
#
# Usage: tools/aot/region-call-effect-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-region-call-effect}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

FUNCS='var log = { n: 0 };
function bump(a) {
  var t = 0, k;
  log.n++;
  for (k = 0; k < 3; k++) t += (a + k) * (k + 1);
  return t;
}
function step(os, n) {
  var s = 0, i;
  for (i = 0; i < n; i++) { var t = bump(i); s += t + os[i].x; }
  return s;
}
var os = [], acc = 0, r;
for (r = 0; r < 100; r++) os.push({ x: r });
for (r = 0; r < 300; r++) acc += step(os, 100);
print(acc, log.n);'
printf '%s\n' "$FUNCS" > "$O/train.js"
printf '%s\n%s\n' "$FUNCS" 'os[50] = { y: 0, x: 7 };
acc += step(os, 100);
print(acc, log.n);' > "$O/prog.js"

log "build generator + engine + profiling engine"
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT_GEN=1 -o "$O/qjsaot" \
  tools/aot/qjsaot/*.c $S/quickjs.c $S/libregexp.c $S/libunicode.c $S/dtoa.c -lm || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -c $S/quickjs.c -o "$O/obj/quickjs.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -DQJS_AOT_PROFILE=1 -c $S/quickjs.c -o "$O/obj/quickjs-prof.o" || exit 1
for f in libregexp libunicode dtoa; do
  "$CLANG" -O2 $BASE -c $S/$f.c -o "$O/obj/$f.o" || exit 1
done
"$CLANG" -O2 $BASE -c tools/benchmark/qjs-bench.c -o "$O/obj/qjs-bench.o" || exit 1
LIBS="$O/obj/libregexp.o $O/obj/libunicode.o $O/obj/dtoa.o -lm $LDX"
"$CLANG" -o "$O/plain-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs.o" $LIBS || exit 1
"$CLANG" -o "$O/prof-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs-prof.o" $LIBS || exit 1
"$CLANG" -O2 $BASE -c tools/bytecode/qjsc.c -o "$O/obj/qjsc.o" || exit 1
"$CLANG" -o "$O/qjsc" "$O/obj/qjsc.o" "$O/obj/quickjs.o" $LIBS || exit 1
"$O/qjsc" --aot-input "$O/train.js" "$O/train.bc" > /dev/null || exit 1
"$O/qjsc" --aot-input "$O/prog.js" "$O/prog.bc" > /dev/null || exit 1

log "profile the training program"
QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/prof-run" "$O/train.bc" > "$O/prof.out" 2>&1 || exit 1
[ -s "$O/p.qjsprof" ] || { echo "region-call-effect-test: no profile"; exit 1; }
"$O/plain-run" "$O/prog.bc" > "$O/plain.out" 2>&1

# unit NAME [ENV...]: generate, build and run the program's unit
unit() {
  local n=$1; shift
  # bump stays out of line: expanded, the region makes no call to resume after
  env QJS_AOT_REGION_OOLLOOP=1 "$@" "$O/qjsaot" --report "$O/$n.report" --out "$O/$n.c" --layout-header "$O/$n-layout.h" --profile "$O/p.qjsprof" --all \
    "$O/prog.bc" 2>"$O/$n.census" || return 1
  sed -i "s|#include \"$O/$n-layout.h\"|#include \"$n-layout.h\"|" "$O/$n.c"
  "$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -c "$O/$n.c" -o "$O/obj/$n.o" || return 1
  "$CLANG" -o "$O/$n-run" "$O/obj/qjs-bench.o" "$O/obj/$n.o" "$O/obj/quickjs.o" $LIBS || return 1
  QJS_AOT_UNIT_STATS=1 "$O/$n-run" "$O/prog.bc" > "$O/$n.out" 2> "$O/$n.stats"
}

log "generate and run the unit, and the unit with the old resume point"
unit fix || { echo "FAIL unit build"; exit 1; }
unit old QJS_AOT_REGION_NOCALLEFF=1 || { echo "FAIL old unit build"; exit 1; }
grep -q "^fast region hex=[0-9a-f]* ok" "$O/fix.report" || { echo "FAIL step is not a region"; grep "^fast region" "$O/fix.report"; fail=1; }
if diff -q "$O/plain.out" "$O/fix.out" > /dev/null 2>&1; then
  echo "PASS output identical ($(tr '\n' ' ' < "$O/fix.out"))"
else
  echo "FAIL output differs"; diff "$O/plain.out" "$O/fix.out" | head; fail=1
fi
if diff -q "$O/plain.out" "$O/old.out" > /dev/null 2>&1; then
  echo "FAIL the old resume point gives the same output: the program does not reach the exit after the call"; fail=1
else
  echo "PASS the old resume point differs ($(tr '\n' ' ' < "$O/old.out"))"
fi

echo "region-call-effect-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
