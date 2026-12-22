#!/bin/bash
#
# undefined-branch-region-test.sh -- a region holds the branches on `x === undefined` and `x !== undefined`, and expands callees that make them.
#
# The tests meet undefined, null, numbers, strings, objects, symbols and bigints, in a loop, in default arguments and in methods. The compiled run must print what the
# plain run prints.
#
#   tools/aot/undefined-branch-region-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/undefined-branch-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/undef.js" <<'JS'
var TRAIN = false;
class Box { constructor(v) { this.v = v; } get(d) { if (d === undefined) d = 1; return this.v + d; } }
class Wide extends Box { get(d) { if (d !== undefined) return this.v - d; return this.v; } }
function clamp(a, lo, hi) { if (a === undefined) a = 0; if (lo === undefined) lo = 0; if (hi !== undefined) hi = hi; else hi = 5; return a < lo ? lo : a > hi ? hi : a; }
/* operands that can be undefined, null, a number or a string at the test */
function given(n, a, b, box) {
  var s = 0, i, x, y;
  for (i = 0; i < n; i++) {
    x = i % 7 === 0 ? a : i; y = new Box(i);
    s += clamp(x, b, 900) + box.get(x) + y.get(b) + y.v;
    if (x !== undefined && b === undefined) s += 0.5;
    while (x === undefined) { x = b; s += 2; if (b === undefined) break; }
  }
  return s;
}
var out = [], i, a = 0, boxes = [new Box(3), new Wide(4)];
for (i = 0; i < 60; i++) a = (a + given(1000, 2, 3, boxes[i & 1]) + given(1000, undefined, undefined, boxes[i & 1])) | 0;
out.push("train " + a);
if (!TRAIN) {
  var tr = function (f) { try { return String(f()); } catch (e) { return "throws " + e.constructor.name; } };
  [undefined, null, 1.5, "7", -0, NaN, {}, true, Symbol.iterator, 5n].forEach(function (v) {
    boxes.forEach(function (o) { out.push(tr(() => given(60, v, v, o)) + " " + tr(() => given(60, 1, v, o)) + " " + tr(() => given(60, v, 1, o))); });
  });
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
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -qE "^ +if \(JS_VALUE_GET_TAG\(r[0-9]+_v[0-9]+\) [!=]= JS_TAG_UNDEFINED\) \{.*goto r[0-9]+_B" "$p/u.c" || { echo "FAIL $1: no region tests a value against undefined"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one undef && echo "PASS undefined-branch-region-test" || { echo "FAIL undefined-branch-region-test"; exit 1; }
