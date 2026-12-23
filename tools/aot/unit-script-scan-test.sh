#!/bin/bash
#
# unit-script-scan-test.sh -- the scripts a unit was generated from are not scanned at their first evaluation.
#
# Two qjsc scripts are loaded one after another; the second stores by a computed key, which the eval scan treats as able to write
# any name. The unit's facts were derived from both scripts, so the second script's first evaluation must break no fact: the region
# of `sum` runs. A second evaluation of the same script, and source text the unit never saw, are still scanned and break the facts
# the region relies on, so its entries are bypassed. A constructor's layout stays in use in every run: only a write of the
# prototype breaks it. Every run's output must equal the interpreter's.
#
# Usage: tools/aot/unit-script-scan-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-unit-script-scan}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

cat > "$O/a.js" <<'EOF'
function P(a) { this.x = a; this.y = a + 1; }
function sum(n) { var t = 0; for (var i = 0; i < n; i++) { var p = new P(i); t += p.x + p.y; } return t; }
function run(n) { var t = 0; for (var k = 0; k < 40; k++) t += sum(n); return t; }
globalThis.run = run;
print("a", run(50));
EOF
cat > "$O/b.js" <<'EOF'
var q = [];
q[0] = 3;
print("b", q[0], run(5000));
EOF
# once: each script evaluated once (the program). twice: the second script evaluated again. text: source the unit never saw.
printf 'loadBytecode("%s/a.bc");\nloadBytecode("%s/b.bc");\n' "$O" "$O" > "$O/once.js"
printf 'loadBytecode("%s/a.bc");\nloadBytecode("%s/b.bc");\nloadBytecode("%s/b.bc");\n' "$O" "$O" "$O" > "$O/twice.js"
printf 'loadBytecode("%s/a.bc");\nloadBytecode("%s/b.bc");\nloadString("var r = []; r[1] = 2; print(\\"c\\", r[1], run(10));");\n' "$O" "$O" > "$O/text.js"

log "build generator + engine + profiling engine"
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT_GEN=1 -o "$O/qjsaot" \
  tools/aot/qjsaot/*.c $S/quickjs.c $S/libregexp.c $S/libunicode.c $S/dtoa.c -lm || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -c $S/quickjs.c -o "$O/obj/quickjs.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -DQJS_AOT_PROFILE=1 -c $S/quickjs.c -o "$O/obj/quickjs-prof.o" || exit 1
for f in libregexp libunicode dtoa; do
  "$CLANG" -O2 $BASE -c $S/$f.c -o "$O/obj/$f.o" || exit 1
done
"$CLANG" -O2 $BASE -c tools/benchmark/qjs-bench.c -o "$O/obj/qjs-bench.o" || exit 1
L="$O/obj/libregexp.o $O/obj/libunicode.o $O/obj/dtoa.o -lm $LDX"
"$CLANG" -o "$O/plain-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs.o" $L || exit 1
"$CLANG" -o "$O/prof-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs-prof.o" $L || exit 1
"$CLANG" -O2 $BASE -c tools/bytecode/qjsc.c -o "$O/obj/qjsc.o" || exit 1
"$CLANG" -o "$O/qjsc" "$O/obj/qjsc.o" "$O/obj/quickjs.o" $L || exit 1
"$O/qjsc" --aot-input "$O/a.js" "$O/a.bc" > /dev/null || exit 1
"$O/qjsc" --aot-input "$O/b.js" "$O/b.bc" > /dev/null || exit 1

log "profile the two-script run and generate the unit from both scripts"
QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/prof-run" --shell "$O/once.js" > "$O/prof.out" 2>&1 || exit 1
[ -s "$O/p.qjsprof" ] || { echo "unit-script-scan-test: no profile"; exit 1; }
"$O/qjsaot" --out "$O/unit.c" --layout-header "$O/unit-layout.h" \
  --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/a.bc" "$O/b.bc" > /dev/null 2> "$O/unit.census" || exit 1
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -c "$O/unit.c" -o "$O/obj/unit.o" || exit 1
"$CLANG" -o "$O/bench" "$O/obj/qjs-bench.o" "$O/obj/unit.o" "$O/obj/quickjs.o" $L || exit 1

# run <case> <want>: <want> is "none" when no fact may break, "some" when one must.
run() {
  "$O/plain-run" --shell "$O/$1.js" > "$O/$1.plain" 2>&1
  QJS_AOT_STATS=1 "$O/bench" --shell "$O/$1.js" > "$O/$1.aot" 2> "$O/$1.err"
  if diff -q "$O/$1.plain" "$O/$1.aot" > /dev/null 2>&1; then
    echo "PASS $1: output identical ($(tr '\n' ' ' < "$O/$1.aot"))"
  else
    echo "FAIL $1: output differs"; diff "$O/$1.plain" "$O/$1.aot" | head; fail=1
  fi
  local b=none
  command grep -qE '^aot region .*bypassed-entries=[1-9]' "$O/$1.err" && b=some
  if [ "$b" = "$2" ]; then echo "PASS $1: $b of the region's entries bypassed"; else echo "FAIL $1: $b of the region's entries bypassed, want $2"; fail=1; fi
  command grep -q 'broken=0x0' "$O/$1.err" || { echo "FAIL $1: a layout broke"; fail=1; }
}
log "run"
run once none
run twice some
run text some

echo "unit-script-scan-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
