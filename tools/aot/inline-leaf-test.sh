#!/bin/bash
#
# inline-leaf-test.sh -- small hot leaves get an inline body.
#
# A small leaf a compiled caller calls is emitted a second time as an inline body (ei_HEX) that the
# caller runs in place of the call. The inline body is emitted by the frameless body's emitter, and
# its text may only return 0 (leave), 1 (the result) or 2 (the borrowed result). A line the frameless
# entry adds that returns anything else (making the cache table at entry returns JS_EXCEPTION) turns
# every inline body down, and every call to a leaf becomes a real call. This requires each hot leaf
# here (a method that stores, and the constructor) to get its inline body, and the unit's output to
# equal the interpreter's.
#
# Usage: tools/aot/inline-leaf-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-inline-leaf}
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
function Task(pri) { this.pri = pri; this.held = false; this.count = 0; }
Task.prototype.isHeld = function () { return this.held; };
Task.prototype.priority = function () { return this.pri; };
Task.prototype.bump = function () { this.count++; };
function step(list, n) {
  var s = 0;
  for (var i = 0; i < n; i++) {
    var t = list[i & 7];
    if (!t.isHeld()) { s += t.priority(); t.bump(); }
    if ((i & 15) == 0) t.held = !t.held;
  }
  return s;
}
var list = [];
for (var k = 0; k < 8; k++) list.push(new Task(k + 1));
var total = 0;
for (var r = 0; r < 400; r++) total += step(list, 2000);
print(total, list.map(function (t) { return t.count; }).join());
EOF
"$O/qjsc" --aot-input "$O/t.js" "$O/t.bc" > /dev/null || exit 1
QJS_BENCH_MAX_SECS=0 QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/run-prof" "$O/t.bc" > /dev/null 2>&1
"$O/qjsaot" --report "$O/report" --out "$O/u.c" --layout-header "$O/u-l.h" --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/t.bc" > "$O/gen.out" 2>&1 \
  || { echo "FAIL generator"; tail -5 "$O/gen.out"; exit 1; }
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -w -c "$O/u.c" -o "$O/u.o" || { echo "FAIL unit does not compile"; exit 1; }
"$CLANG" -o "$O/run" "$O/obj/qjs-bench.o" "$O/u.o" "$O/obj/aot.o" $LIBS || { echo "FAIL link"; exit 1; }
"$O/run-plain" "$O/t.bc" > "$O/plain.out" 2>&1
"$O/run" "$O/t.bc" > "$O/unit.out" 2>&1
fail=0
# bump (the method at line 4) is a hot leaf; Task is the constructor
for pat in "^func <null> .*/t\.js:4:" "^func Task "; do
  hex=$(grep -E "$pat" "$O/report" | sed 's/.*hex=//' | head -1)
  if [ -n "$hex" ] && grep -q "^inline hex=$hex yes" "$O/report"; then echo "PASS $pat has an inline body"
  else echo "FAIL $pat has no inline body: $(grep "^inline hex=${hex:-none}" "$O/report")"; fail=1; fi
done
cmp -s "$O/plain.out" "$O/unit.out" && echo "PASS output equals the interpreter's" || { echo "FAIL output differs"; fail=1; }
echo "inline-leaf-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
