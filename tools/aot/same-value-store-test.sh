#!/bin/bash
#
# same-value-store-test.sh -- a store of a number that differs from the old one only in its top bits is made.
#
# A compiled store is skipped when the slot already holds the value. -1/6 and -1/3 have the same low 48 bits, which are all a value's pointer is with one-word values: the
# test compared those, and the store was dropped. Numbers whose doubles differ only in sign, exponent and first digits go through a field in a loop; the compiled run must
# print what the plain run prints.
#
#   tools/aot/same-value-store-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/same-value-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
function Vec(x, y) { this.x = x; this.y = y; }
function Named(x, y) { this.name = 'n'; this.y = y; this.x = x; }
/* the receivers have two shapes, so the class of a store's receiver is not known */
function make(i) { return i & 1 ? new Vec(1 / 3, -1 / 6) : new Named(-1 / 6, 1 / 3); }
function scale(vs, n) {
  for (var s = 0; s < n; s++)
    for (var i = 0; i < vs.length; i++) { var v = vs[i], k = (s & 3) < 2 ? 2 : 0.5; v.x = v.x * k; v.y = v.y * k; }
  var t = 0; for (var j = 0; j < vs.length; j++) t += vs[j].x - 3 * vs[j].y; return t;
}
var out = [], vs = [];
for (var i = 0; i < 20; i++) vs.push(make(i));
for (var w = 1; w < 9; w++) out.push(scale(vs, 40 * w + 1), scale(vs, 2));
globalThis.result = out.join('\n');
JS
one() {
  local p="$W/$1"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p.bc" > "$p/aot.txt" 2> "$p/stats.txt"
  grep -qE '^unit-stats fn=scale .*enters=[1-9]' "$p/stats.txt" || { echo "FAIL $1: the compiled body does not run"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS same-value-store-test" || { echo "FAIL same-value-store-test"; exit 1; }
