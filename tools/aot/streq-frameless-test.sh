#!/bin/bash
#
# streq-frameless-test.sh -- `x === "lit"` in a frameless body.
#
# A strict comparison with a string constant reads the constant's atom from the function's code. A
# frameless body has no frame (`f`) to take the code from, only the code pointer it read at entry
# (`ecb`); naming the frame's code there made a unit that does not compile. The function here runs
# a few times only, so --all gives it a frameless body. The unit must compile and its output must
# equal the interpreter's.
#
# Usage: tools/aot/streq-frameless-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-streq-frameless}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
LIBS="$O/obj/libregexp.o $O/obj/libunicode.o $O/obj/dtoa.o -lm $LDX"

"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT_GEN=1 -o "$O/qjsaot" \
  tools/aot/qjsaot/*.c $S/quickjs.c $S/libregexp.c $S/libunicode.c $S/dtoa.c -lm || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT_PROFILE=1 -c $S/quickjs.c -o "$O/obj/prof.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -c $S/quickjs.c -o "$O/obj/plain.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -c $S/quickjs.c -o "$O/obj/aot.o" || exit 1
for f in libregexp libunicode dtoa; do "$CLANG" -O2 $BASE -c $S/$f.c -o "$O/obj/$f.o" || exit 1; done
"$CLANG" -O2 $BASE -c tools/benchmark/qjs-bench.c -o "$O/obj/qjs-bench.o" || exit 1
"$CLANG" -O2 $BASE -c tools/bytecode/qjsc.c -o "$O/obj/qjsc.o" || exit 1
"$CLANG" -o "$O/run-prof" "$O/obj/qjs-bench.o" "$O/obj/prof.o" $LIBS || exit 1
"$CLANG" -o "$O/run-plain" "$O/obj/qjs-bench.o" "$O/obj/plain.o" $LIBS || exit 1
"$CLANG" -o "$O/qjsc" --aot-input "$O/obj/qjsc.o" "$O/obj/plain.o" $LIBS || exit 1

cat > "$O/t.js" <<'EOF'
function isLetOrConst(kind) { return kind === "let" || kind === "const"; }
function isNotVar(kind) { return kind !== "var"; }
function hot(n) { var s = 0; for (var i = 0; i < n; i++) s += i & 3; return s; }
var kinds = ["let", "var", "const", "le" + "t", 3, null], c = 0, d = 0;
for (var i = 0; i < kinds.length; i++) { if (isLetOrConst(kinds[i])) c++; if (isNotVar(kinds[i])) d++; }
print(c, d, hot(300000));
EOF
"$O/qjsc" --aot-input "$O/t.js" "$O/t.bc" > /dev/null || exit 1
QJS_BENCH_MAX_SECS=0 QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/run-prof" "$O/t.bc" > /dev/null 2>&1
"$O/qjsaot" --all --out "$O/u.c" --layout-header "$O/u-l.h" --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/t.bc" > "$O/gen.out" 2>&1 \
  || { echo "FAIL generator"; tail -5 "$O/gen.out"; exit 1; }
n=$(grep -c "k_ = q2_atom_str" "$O/u.c")
[ "$n" -gt 0 ] || { echo "FAIL no comparison with a string constant was compiled"; exit 1; }
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -w -c "$O/u.c" -o "$O/u.o" 2> "$O/cc.err" || { echo "FAIL unit does not compile"; grep -m2 error "$O/cc.err"; exit 1; }
"$CLANG" -o "$O/run" "$O/obj/qjs-bench.o" "$O/u.o" "$O/obj/aot.o" $LIBS || { echo "FAIL link"; exit 1; }
"$O/run-plain" "$O/t.bc" > "$O/plain.out" 2>&1
"$O/run" "$O/t.bc" > "$O/unit.out" 2>&1
fail=0
cmp -s "$O/plain.out" "$O/unit.out" && echo "PASS output equals the interpreter's ($n comparisons compiled)" || { echo "FAIL output differs"; fail=1; }
echo "streq-frameless-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
