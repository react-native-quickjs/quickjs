#!/bin/bash
#
# hold-once-region-test.sh -- a value a region uses across several out-of-line calls stays alive when the calls drop every other reference to it.
#
# The calls clear or replace the field, element or variable a value was read from, in straight code, in one arm of a branch, in an inner loop and over a back edge. The
# compiled run must print what the plain run prints.
#
#   tools/aot/hold-once-region-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/hold-once-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/hold.js" <<'JS'
var TRAIN = false;
function Item(k) { this.k = k; this.sub = { k: k + 1, s: "s" + k }; }
function Box(k) { this.item = new Item(k); this.list = [new Item(k + 2), new Item(k + 4)]; }
var junk = [], cell = null;
/* the callees loop, so a region calls them out of line; each drops what the caller reads and makes objects that take the freed memory */
function churn(n) { for (var i = 0; i < n; i++) junk[i & 15] = { k: -i, s: "j" + i, sub: null }; return n; }
function dropItem(b, n) { for (var i = 0; i < n; i++) { b.item = null; junk[i & 15] = new Item(-i); } return n; }
function dropSub(it, n) { for (var i = 0; i < n; i++) { it.sub = { k: -9, s: "gone" }; junk[i & 15] = { k: -i }; } return n; }
function dropList(b, n) { for (var i = 0; i < n; i++) { b.list[i & 1] = null; junk[i & 15] = new Item(-i); } return n; }
function dropCell(n) { for (var i = 0; i < n; i++) { cell = null; junk[i & 15] = new Item(-i); } return n; }
function straight(v) {
  var s = 0, i;
  for (i = 0; i < v.length; i++) { var b = v[i], it = b.item; s += dropItem(b, 3); var sub = it.sub; s += dropSub(it, 3); s += churn(4); s += it.k + sub.k + sub.s.length; s += churn(3); s += it.k * 3 + sub.k; }
  return s;
}
function arm(b, w) { var it = b.item, s = 0; if (w & 1) s += dropItem(b, 2); else s += 1; if (w & 2) s += dropItem(b, 3); s += churn(3); var c = it; s += churn(2); return s + it.k + c.k; }
function inner(b, n) { var it = b.item, s = 0, i, j; for (i = 0; i < n; i++) { for (j = 0; j < 2; j++) { s += dropItem(b, 2); s += it.k; } s += churn(3) + it.sub.k; } s += churn(4); return s + it.k; }
function carried(b, n) { var p = b.item, s = 0, i; for (i = 0; i < n; i++) { var q = p; s += dropItem(b, 2); b.item = new Item(i); p = b.item; s += dropItem(b, 2); s += q.k + p.k; s += churn(2); s += q.sub.k + p.sub.k; } return s; }
function elems(b) { var x = b.list[0], y = b.list[1], s = dropList(b, 4); s += churn(3) + x.k; s += churn(3) + y.k; return s + x.sub.k + y.sub.s.length; }
function closed(k) { cell = new Item(k); var c = cell, s = dropCell(2); s += churn(3) + c.k; s += churn(2) + c.sub.k; return s; }
function all(k) { return straight([new Box(k), new Box(k + 1)]) + 3 * arm(new Box(k), k) + 5 * inner(new Box(k), 3) + 7 * carried(new Box(k), 4) + 11 * elems(new Box(k)) + 13 * closed(k); }
var out = [], i, a = 0;
for (i = 0; i < 6000; i++) a = (a + all(i & 1023)) | 0;
out.push("train " + a);
if (!TRAIN) {
  for (i = 0; i < 12; i++) out.push([straight([new Box(i), new Box(i + 7), new Box(i + 9)]), arm(new Box(i), i), inner(new Box(i), i), carried(new Box(i), i), elems(new Box(i)), closed(i)].join());
  /* longer than the owned list's first buffer: back edges drop what the loop added */
  out.push(inner(new Box(5), 3000), carried(new Box(6), 3000));
}
globalThis.result = out.join("\n");
JS
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  # the callees stay out of line: a region that expands them has no call to hold a value across
  QJS_AOT_REGION_OOLLOOP=1 "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "rg_own_dup(ctx, &rgo_" "$p/u.c" || { echo "FAIL $1: no value is held across a call"; return 1; }
  # a value held at one call is not held again at the calls that always follow it
  QJS_AOT_REGION_OOLLOOP=1 QJS_AOT_REGION_NOHOLDONCE=1 "$gen" --out "$p/all.c" --layout-header "$p/all-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > /dev/null 2>&1
  [ "$(grep -c "rg_own_dup(ctx, &rgo_" "$p/u.c")" -lt "$(grep -c "rg_own_dup(ctx, &rgo_" "$p/all.c")" ] || { echo "FAIL $1: every hold is repeated"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one hold && echo "PASS hold-once-region-test" || { echo "FAIL hold-once-region-test"; exit 1; }
