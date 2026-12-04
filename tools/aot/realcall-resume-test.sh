#!/bin/bash
#
# realcall-resume-test.sh -- a way out of a copy right after a call the copy keeps as a real call resumes the copied callee after
# that call, with the call's result.
#
# `next` calls c.override(this); override is `p => p.tick()`, copied into next, and tick (a loop over stores) is not copied: with
# real calls in copies (QJS_AOT_REALCALL=1) it is called from the copy (drive is not compiled as a region, QJS_AOT_REGION=0, so the
# copy is next's). Every 64th tick writes a prototype (of another class), which
# moves the cache epoch, so the body leaves right after the call. Before, the copy's return (and an argument move) carried no pc of the callee, so
# the way out resumed override from its start and called tick a second time; and the call's result was kept only in the body's
# frame, while the way out read it from the copy's, so the resume returned a stale value. The output must equal the interpreter's.
#
# Usage: tools/aot/realcall-resume-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-realcall-resume}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

cat > "$O/prog.js" <<'EOF'
function Other() {}
var other = new Other();
function P() { this.pos = 0; this.k = 0; }
P.prototype.tick = function () {
  for (var i = 0; i < 2; i++) this.pos = this.pos + 1;
  if ((this.pos & 127) == 0) { this.k = this.k + 1; Other.prototype["w" + (this.k & 7)] = this.k; }
  return { at: this.pos };
};
P.prototype.next = function (c) { return c.override(this); };
function Ctx(f) { this.override = f; }
function drive(p, c, n) {
  var s = 0;
  for (var i = 0; i < n; i++) s = (s + p.next(c).at) | 0;
  return s;
}
var p = new P(), c = new Ctx(function (q) { return q.tick(); });
var t = 0;
for (var k = 0; k < 300; k++) t = (t + drive(p, c, 1000)) | 0;
print(t);
print(p.pos);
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
[ -s "$O/p.qjsprof" ] || { echo "realcall-resume-test: no profile"; exit 1; }
QJS_AOT_REGION=0 QJS_AOT_REALCALL=1 "$O/qjsaot" --out "$O/unit.c" --layout-header "$O/unit-layout.h" --profile "$O/p.qjsprof" --all "$O/prog.bc" \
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
# the case is only covered if `next` kept the real call in its copy and left after it
if grep -q "AOT_REG(fr, [0-9]*) = _o;" "$O/unit.c" && grep -q "^unit-exit-site .* kind=dx " "$O/stats.out"; then
  echo "PASS a copy's real call and a way out after it were exercised"
else
  echo "FAIL the case was not exercised (no real call in a copy, or no way out after it)"; fail=1
fi

echo "realcall-resume-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
