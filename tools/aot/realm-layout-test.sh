#!/bin/bash
#
# realm-layout-test.sh -- an object literal made in a second realm.
#
# The profiled run creates the literal only inside a realm newRealm() makes, and reads it through a function whose source is the
# main bundle's (same bytecode digest, so the unit binds it in that realm). The profiler must name that realm's Object.prototype
# "object", and the unit must build the layout against the Object.prototype of the realm its functions run in: then the shape
# matches and the read site takes its fast path. The answer must equal the interpreter's in all cases, including the fallback a
# different realm's literal takes.
#
# Usage: tools/aot/realm-layout-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-realm}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

cat > "$O/bundle.js" <<'EOF'
function lit(i) { const o = { a: i, b: i + 1, c: i + 2 }; return o.a + o.b + o.c; }
var g = newRealm();
var f = g.eval("(" + lit.toString() + ")");
var t = 0;
for (var i = 0; i < 20000; i++) t += f(i);
print("realm", t);
EOF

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
"$CLANG" -o "$O/qjsc" "$O/obj/qjsc.o" \
  "$O/obj/quickjs.o" "$O/obj/libregexp.o" "$O/obj/libunicode.o" "$O/obj/dtoa.o" -lm $LDX || exit 1
"$O/qjsc" --aot-input "$O/bundle.js" "$O/bundle.bc" > /dev/null || exit 1

log "profile the realm run and generate the unit from it"
QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/prof-run" "$O/bundle.bc" > "$O/prof.out" 2>&1 || exit 1
[ -s "$O/p.qjsprof" ] || { echo "realm-layout-test: no profile"; exit 1; }
"$O/qjsaot" --out "$O/unit.c" --layout-header "$O/unit-layout.h" \
  --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/bundle.bc" 2>"$O/unit.census" || exit 1
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -c "$O/unit.c" -o "$O/obj/unit.o" || exit 1
"$CLANG" -o "$O/bench" "$O/obj/qjs-bench.o" "$O/obj/unit.o" \
  "$O/obj/quickjs.o" "$O/obj/libregexp.o" "$O/obj/libunicode.o" "$O/obj/dtoa.o" -lm $LDX || exit 1

log "run the interpreter and the unit"
"$O/plain-run" "$O/bundle.bc" > "$O/plain.out" 2>&1
QJS_AOT_STATS=1 "$O/bench" "$O/bundle.bc" > "$O/aot.out" 2> "$O/aot.err"

chk() { # chk <label> <plain> <aot>
  if diff -q "$2" "$3" >/dev/null 2>&1; then
    echo "PASS $1: output identical ($(head -1 "$3"))"
  else
    echo "FAIL $1: output differs"; diff "$2" "$3" | head; fail=1
  fi
}
chk "unit vs interpreter" "$O/plain.out" "$O/aot.out"

# The realm's literal shape must have become a plain-object layout row (proto 2): that is the profiler half of the realm handling,
# and the only literal in the profile.
if command grep -q "q2_layout_proto\[Q2_LAYOUT_COUNT\] = {[^}]*2" "$O/unit.c"; then
  echo "PASS layout: the realm's Object.prototype literal has a plain-object layout row"
else
  echo "FAIL layout: no plain-object layout row from the realm literal"
  command grep -n "q2_layout_proto\[Q2_LAYOUT_COUNT\]" "$O/unit.c" | head -1
  fail=1
fi

echo "realm-layout-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
