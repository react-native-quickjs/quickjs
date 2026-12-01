#!/bin/bash
#
# bundle-budget-test.sh -- a bundle whose points-to analysis runs past its work budget is generated with no bundle facts.
#
# The analysis of a large program whose sites overflow the site table grows every round (typescript-octane ran past 900 s). It counts
# its work (instructions visited, receiver sites read) and stops at QJS_AOT_BUNDLE_BUDGET; the unit is then generated as for a bundle
# it cannot read. With a budget of 1 the generator must say so and still make a unit whose output equals the interpreter's; with the
# default budget this small bundle must be analysed (no message, the facts report lists the classes).
#
# Usage: tools/aot/bundle-budget-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-bundle-budget}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

cat > "$O/bundle.js" <<'EOF'
class Vec {
  constructor(x, y) { this.x = x; this.y = y; }
  static sub(a, b) { return new Vec(a.x - b.x, a.y - b.y); }
  dot(o) { return this.x * o.x + this.y * o.y; }
}
class Ray {
  constructor(p, d) { this.p = p; this.d = d; this.o = Vec.sub(d, d); }
}
function run(n) {
  let s = 0;
  for (let i = 0; i < n; i++) {
    const a = new Vec(i, 1), b = new Vec(2, i);
    const r = new Ray(a, Vec.sub(a, b));
    s += r.d.dot(r.p) + r.o.x;
  }
  return s;
}
print(run(300000));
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
LIBS="$O/obj/libregexp.o $O/obj/libunicode.o $O/obj/dtoa.o -lm $LDX"
"$CLANG" -o "$O/plain-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs.o" $LIBS || exit 1
"$CLANG" -o "$O/prof-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs-prof.o" $LIBS || exit 1
"$CLANG" -O2 $BASE -c tools/bytecode/qjsc.c -o "$O/obj/qjsc.o" || exit 1
"$CLANG" -o "$O/qjsc" "$O/obj/qjsc.o" "$O/obj/quickjs.o" $LIBS || exit 1
"$O/qjsc" --aot-input "$O/bundle.js" "$O/bundle.bc" > /dev/null || exit 1

log "profile, then generate with the default budget and with a budget of 1"
QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/prof-run" "$O/bundle.bc" > "$O/prof.out" 2>&1 || exit 1
[ -s "$O/p.qjsprof" ] || { echo "bundle-budget-test: no profile"; exit 1; }
"$O/qjsaot" --facts "$O/facts.txt" --out "$O/unit-full.c" --layout-header "$O/unit-full-layout.h" \
  --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/bundle.bc" 2>"$O/full.err" || exit 1
QJS_AOT_BUNDLE_BUDGET=1 "$O/qjsaot" --out "$O/unit.c" --layout-header "$O/unit-layout.h" \
  --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/bundle.bc" 2>"$O/budget.err" || { echo "FAIL generation over the budget"; exit 1; }
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -c "$O/unit.c" -o "$O/obj/unit.o" || exit 1
"$CLANG" -o "$O/bench" "$O/obj/qjs-bench.o" "$O/obj/unit.o" "$O/obj/quickjs.o" $LIBS || exit 1

if grep -q "over its work budget" "$O/budget.err"; then
  echo "PASS budget of 1: the generator gives up the bundle facts"
else
  echo "FAIL budget of 1: no message"; fail=1
fi
if ! grep -q "over its work budget" "$O/full.err" && grep -q "work [0-9]" "$O/facts.txt"; then
  echo "PASS default budget: analysed ($(grep -m1 'points-to layer' "$O/facts.txt" | sed 's/.*points-to layer: //'))"
else
  echo "FAIL default budget: the small bundle was not analysed"; fail=1
fi

log "run plain interpreter and the unit"
"$O/plain-run" "$O/bundle.bc" > "$O/plain.out" 2>&1
"$O/bench" "$O/bundle.bc" > "$O/aot.out" 2>&1
if diff -q "$O/plain.out" "$O/aot.out" > /dev/null 2>&1; then
  echo "PASS output identical ($(head -1 "$O/aot.out"))"
else
  echo "FAIL output differs"; diff "$O/plain.out" "$O/aot.out" | head; fail=1
fi

echo "bundle-budget-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
