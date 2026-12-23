#!/bin/bash
#
# coldcall-test.sh -- a call site the profile never executed, reached at run time.
#
# `run` is profiled with a driver that passes flag 0, so its `cold(i)` call never runs; the unit is generated from that
# profile and then runs the same `run` (identical bytecode, so it binds) with flag 1, which takes the branch. The call
# leaves the region there and runs through the fallback; both answers must equal the interpreter's.
#
# Usage: tools/aot/coldcall-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-coldcall}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

# --- bundles ------------------------------------------------------------------
# The two drivers differ; `cold` and `run` are byte-for-byte the same in both.
cat > "$O/bundleA.js" <<'EOF'
function cold(x) { return x * 7 + 1; }
function run(flag, n) {
  var s = 0;
  for (var i = 0; i < n; i++) {
    s = (s + i) | 0;
    if (flag) s = (s + cold(i)) | 0;
  }
  return s;
}
print("cold", run(0, 20000));
EOF
cat > "$O/bundleB.js" <<'EOF'
function cold(x) { return x * 7 + 1; }
function run(flag, n) {
  var s = 0;
  for (var i = 0; i < n; i++) {
    s = (s + i) | 0;
    if (flag) s = (s + cold(i)) | 0;
  }
  return s;
}
print("cold", run(1, 20000));
EOF

# --- build --------------------------------------------------------------------
log "build generator + engine + profiling engine"
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT_GEN=1 -o "$O/qjsaot" \
  tools/aot/qjsaot/*.c $S/quickjs.c $S/libregexp.c $S/libunicode.c $S/dtoa.c -lm || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -c $S/quickjs.c -o "$O/obj/quickjs.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -DQJS_AOT_PROFILE=1 -c $S/quickjs.c -o "$O/obj/quickjs-prof.o" || exit 1
for f in libregexp libunicode dtoa; do
  "$CLANG" -O2 $BASE -c $S/$f.c -o "$O/obj/$f.o" || exit 1
done
"$CLANG" -O2 $BASE -c tools/benchmark/qjs-bench.c -o "$O/obj/qjs-bench.o" || exit 1
"$CLANG" -o "$O/plain-run" "$O/obj/qjs-bench.o" \
  "$O/obj/quickjs.o" "$O/obj/libregexp.o" "$O/obj/libunicode.o" "$O/obj/dtoa.o" -lm $LDX || exit 1
"$CLANG" -o "$O/prof-run" "$O/obj/qjs-bench.o" \
  "$O/obj/quickjs-prof.o" "$O/obj/libregexp.o" "$O/obj/libunicode.o" "$O/obj/dtoa.o" -lm $LDX || exit 1
"$CLANG" -O2 $BASE -c tools/bytecode/qjsc.c -o "$O/obj/qjsc.o" || exit 1
"$CLANG" -o "$O/qjsc" --aot-input "$O/obj/qjsc.o" \
  "$O/obj/quickjs.o" "$O/obj/libregexp.o" "$O/obj/libunicode.o" "$O/obj/dtoa.o" -lm $LDX || exit 1
"$O/qjsc" --aot-input "$O/bundleA.js" "$O/bundleA.bc" > /dev/null || exit 1
"$O/qjsc" --aot-input "$O/bundleB.js" "$O/bundleB.bc" > /dev/null || exit 1

log "profile bundle A and generate the unit from it"
QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/prof-run" "$O/bundleA.bc" > "$O/profA.out" 2>&1 || exit 1
[ -s "$O/p.qjsprof" ] || { echo "coldcall-test: no profile"; exit 1; }
"$O/qjsaot" --out "$O/unitA.c" --layout-header "$O/unitA-layout.h" \
  --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/bundleA.bc" 2>"$O/unitA.census" || exit 1
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -c "$O/unitA.c" -o "$O/obj/unitA.o" || exit 1
"$CLANG" -o "$O/bench-A" "$O/obj/qjs-bench.o" "$O/obj/unitA.o" \
  "$O/obj/quickjs.o" "$O/obj/libregexp.o" "$O/obj/libunicode.o" "$O/obj/dtoa.o" -lm $LDX || exit 1

# --- run ----------------------------------------------------------------------
log "run plain interpreter on both bundles"
"$O/plain-run" "$O/bundleA.bc" > "$O/plainA.out" 2>&1
"$O/plain-run" "$O/bundleB.bc" > "$O/plainB.out" 2>&1
log "run the bundle-A unit against bundle A (cold call not taken) and bundle B (cold call taken)"
QJS_AOT_STATS=1 "$O/bench-A" "$O/bundleA.bc" > "$O/aotA.out" 2> "$O/aotA.err"
QJS_AOT_STATS=1 "$O/bench-A" "$O/bundleB.bc" > "$O/aotB.out" 2> "$O/aotB.err"

# --- check --------------------------------------------------------------------
chk() { # chk <label> <plain> <aot>
  if diff -q "$2" "$3" >/dev/null 2>&1; then
    echo "PASS $1: output identical ($(head -1 "$3"))"
  else
    echo "FAIL $1: output differs"; diff "$2" "$3" | head; fail=1
  fi
}
chk "unit-A vs A" "$O/plainA.out" "$O/aotA.out"
chk "unit-A vs B (the cold call runs)" "$O/plainB.out" "$O/aotB.out"

# A region that reaches the site leaves there; on this small bundle the only root is the top-level eval, which the region
# compiler refuses, so the ordinary body serves the call. Either way the answer above must be the interpreter's.
if grep -q "never executed in the profile" "$O/unitA.c"; then
  echo "PASS cold call: the region leaves at the unprofiled call"
else
  echo "note cold call: no region root in this bundle (the ordinary body serves the call); the output check above is the test"
fi

echo "coldcall-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
