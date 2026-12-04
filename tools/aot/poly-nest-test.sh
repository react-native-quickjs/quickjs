#!/bin/bash
#
# poly-nest-test.sh -- a copied method whose own call has several callees keeps that call for the callees its arms do not take.
#
# `drive` calls b.step(p) on one class of block; step's body is `this.task.run(p)`, and the tasks have five classes. The copy of step
# in drive gets one arm per task class the inliner can copy. T4.run loops over stores (refused as a copy), and T5 is the fifth class,
# which the profile does not record (it keeps four callees per call). A callee no arm takes is called from the copy: before, the last
# guard left the body, so drive left on every T4 and T5 call. `this.task.run` reads a method of a prototype off receivers of five
# shapes; in a copy it is read through the unit's tables and leaves only on a miss. `cmp` reads this.name.localeCompare: its first
# link is a string, which the tables do not serve, so that read keeps its own lowering.
# The output must equal the interpreter's, and drive (called 400 times, not compiled as a region) must run compiled with no exit. The generator runs with the inliner's switches
# for these (nested and partial arms, real calls in copies, chained table reads, the fall-back of a call with several callees).
#
# Usage: tools/aot/poly-nest-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-poly-nest}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

cat > "$O/prog.js" <<'EOF'
function T1() { this.n = 0; }
T1.prototype.run = function (p) { this.n = this.n + p; return p + 1; };
function T2() { this.m = 1; }
T2.prototype.run = function (p) { this.m = (this.m * 3 + p) & 1023; return this.m; };
function T3() { this.z = 7; }
T3.prototype.run = function (p) { if (p > 100) return this.z + p; return this.z - p; };
function T4() { this.k = 0; }
T4.prototype.run = function (p) {
  for (var i = 0; i < 3; i++) this.k = (this.k + p + i) & 4095;
  return this.k;
};
function T5() { this.q = 2; }
T5.prototype.run = function (p) { return p * this.q; };
function Blk(task) { this.task = task; this.link = null; }
Blk.prototype.step = function (p) { return this.task.run(p); };
function drive(blocks, n) {
  var s = 0;
  for (var i = 0; i < n; i++) {
    var b = blocks[i % blocks.length];
    s = (s + b.step(i & 255)) | 0;
  }
  return s;
}
function Named(name) { this.name = name; }
Named.prototype.cmp = function (o) { return this.name.localeCompare(o.name); };
function cmpAll(a, n) {
  var c = 0;
  for (var i = 0; i < n; i++) c += a[i & 3].cmp(a[(i + 1) & 3]);
  return c;
}
var four = [new Blk(new T1()), new Blk(new T2()), new Blk(new T3()), new Blk(new T4())];
var t = 0;
for (var k = 0; k < 200; k++) t = (t + drive(four, 2000)) | 0;
print(t);
var five = four.concat([new Blk(new T5())]);
t = 0;
for (var k = 0; k < 200; k++) t = (t + drive(five, 2000)) | 0;
print(t);
var names = [new Named("b"), new Named("a"), new Named("d"), new Named("c")];
print(cmpAll(names, 200000));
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
[ -s "$O/p.qjsprof" ] || { echo "poly-nest-test: no profile"; exit 1; }
QJS_AOT_DEBUG_INL=1 QJS_AOT_REGION=0 QJS_AOT_INL_CALLEE=600 QJS_AOT_NESTARMS=1 QJS_AOT_PARTARMS=1 QJS_AOT_REALCALL=1 QJS_AOT_COPYTBLCHAIN=1 QJS_AOT_POLYFALLBACK=1 \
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
st=$(grep -m1 "^unit-stats fn=drive " "$O/stats.out")
en=$(echo "$st" | sed -n 's/.* enters=\([0-9]*\).*/\1/p')
ex=$(echo "$st" | sed -n 's/.* exits=\([0-9]*\).*/\1/p')
rf=$(echo "$st" | sed -n 's/.* refuses=\([0-9]*\).*/\1/p')
if [ "${en:-0}" -gt 100 ] && [ "${ex:-1}" -eq 0 ] && [ "${rf:-9}" -le 1 ]; then
  echo "PASS drive entered with no exit ($st)"
else
  echo "FAIL drive: ${st:-never entered}"; grep "^unit-xt\|^unit-exit-site" "$O/stats.out" | head -5; fail=1
fi

# the copy of step in drive has the arms' fall-back call and reads this.task.run through the tables
# (the planner's trace names a nested call that got its arms; without partial arms the call stays a call with none)
if grep -q "nested call at pc [0-9]* of .*: [0-9]* arms" "$O/unit.census" && grep -q "cw_\[0\] =" "$O/unit.c" &&
   grep -q "clmt_[0-9]*_1" "$O/unit.c"; then
  echo "PASS drive's copy has arms for task.run, a real call for the callees with none, and reads this.task.run through the tables"
else
  echo "FAIL drive's copy has no arms, no fall-back call or no chained table read"; fail=1
fi

echo "poly-nest-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
