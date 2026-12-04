#!/bin/bash
#
# first-call-test.sh -- the first compiled call of a function in a fresh process does not leave to the interpreter for a cache the
# process has not filled yet.
#
# Each function is called once. `math` reads Math in its loop: Math is a builtin the context makes on its first read, and the read's
# cache cell is empty until then; the compiled body filled it only for a plain data property, so the call ran in the interpreter.
# `calls` makes two objects it keeps as their fields (never made), then loops over their fields: replaying the constructor needs its
# add-transition cells, which only a construct had filled, so the call left at the first `new`. The generator is run with --all, so
# the constructor, called only twice, is in the unit. The unit's counters must show
# each entered with no exit and no exit site, and the output must equal the interpreter's. `math` also needs its cache fills not to
# end the activation: a fill of an empty cell leaves the invalidation epoch the body tests (it continues), Math is made at entry, and
# the group of Math reads takes its shape at the first read instead of exiting on the unfilled group.
# `chain` reads o.p.q, one instruction with two sites, on its first call: taking the unfilled shapes there fills each site's cell
# for the property that site reads. Filling the second site for p left the interpreter a cell mapping Inner's shape to p's slot,
# and every later o.p.q gave 5 instead of 7, so the output must equal the interpreter's.
#
# Usage: tools/aot/first-call-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-first-call}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

cat > "$O/prog.js" <<'EOF'
function math(n, a) {
  var s = 0;
  for (var i = 0; i < n; i++) {
    var x = a[i & 255];
    s += Math.floor(x) + Math.sqrt(x) + Math.abs(x - 50) + Math.max(x, 3) + Math.min(x, 97);
  }
  return s;
}
function V(x, y) { this.x = x; this.y = y; }
function add(a, b) { return a + b; }
function calls(n) {
  var a = new V(1.5, 2.5), b = new V(0.5, 1.25), s = 0;
  for (var i = 0; i < n; i++) { s = add(s, a.x * b.x + a.y * b.y); }
  return s;
}
var a = [];
for (var k = 0; k < 256; k++) a.push(k * 0.37 + 0.11);
print(math(400000, a));
print(calls(2000000));
function Inner() {}
Inner.p = 5;
Inner.q = 7;
function Outer() {}
Outer.p = Inner;
function chain(o) { return o.p.q; }
var cs = 0;
for (var w = 0; w < 2000; w++) cs += chain(Outer);
print(cs);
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
"$O/qjsc" --aot-input "$O/prog.js" "$O/prog.bc" > /dev/null || exit 1

log "profile, generate, build the unit"
QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/prof-run" "$O/prog.bc" > "$O/prof.out" 2>&1 || exit 1
[ -s "$O/p.qjsprof" ] || { echo "first-call-test: no profile"; exit 1; }
"$O/qjsaot" --out "$O/unit.c" --layout-header "$O/unit-layout.h" --profile "$O/p.qjsprof" --all "$O/prog.bc" \
  2>"$O/unit.census" || exit 1
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -DE_EXIT_DIAG -c "$O/unit.c" -o "$O/obj/unit.o" || exit 1
"$CLANG" -o "$O/bench" "$O/obj/qjs-bench.o" "$O/obj/unit.o" "$O/obj/quickjs.o" $LIBS || exit 1

log "run plain interpreter and the unit"
"$O/plain-run" "$O/prog.bc" > "$O/plain.out" 2>&1
QJS_AOT_UNIT_STATS=1 "$O/bench" "$O/prog.bc" > "$O/aot.out" 2> "$O/stats.out"
if diff -q "$O/plain.out" "$O/aot.out" > /dev/null 2>&1; then
  echo "PASS output identical ($(tr '\n' ' ' < "$O/aot.out"))"
else
  echo "FAIL output differs"; diff "$O/plain.out" "$O/aot.out" | head; fail=1
fi
for fn in math calls; do
  st=$(grep -m1 "^unit-stats fn=$fn " "$O/stats.out")
  en=$(echo "$st" | sed -n 's/.* enters=\([0-9]*\).*/\1/p')
  ex=$(echo "$st" | sed -n 's/.* exits=\([0-9]*\).*/\1/p')
  hx=$(echo "$st" | sed -n 's/.* hex=\([0-9a-f]*\).*/\1/p')
  # an exit to the generic body that the exit counter leaves out (an epoch test after a fill) is a site of its own
  xs=1; [ -n "$hx" ] && xs=$(grep -c "^unit-exit-site fn=$hx" "$O/stats.out")
  if [ "${en:-0}" -gt 0 ] && [ "${ex:-1}" -eq 0 ] && [ "${xs:-1}" -eq 0 ]; then
    echo "PASS $fn entered with no exit ($st)"
  else
    echo "FAIL $fn: ${st:-never entered}"; grep "^unit-xt\|^unit-exit-site" "$O/stats.out" | head -5; fail=1
  fi
done

echo "first-call-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
