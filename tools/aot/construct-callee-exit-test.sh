#!/bin/bash
#
# construct-callee-exit-test.sh -- an exit between the read of a class and its construct keeps the class.
#
# `new Ray(a, Vec.sub(a, b))` reads Ray before the arguments run. Where the construct is made out of line, the region did not keep the value it read, and an exit inside the
# arguments gave the interpreter undefined for the callee: "not a function". The programs are generated without the facts of the whole program, which makes the constructs
# out-of-line calls, and must print what the plain run prints.
#
#   tools/aot/construct-callee-exit-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/construct-callee-exit-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
class Vec {
  constructor(x, y) { this.x = x; this.y = y; }
  static sub(a, b) { return new Vec(a.x - b.x, a.y - b.y); }
  dot(o) { return this.x * o.x + this.y * o.y; }
}
class Ray { constructor(p, d) { this.p = p; this.d = d; this.o = Vec.sub(d, d); } }
var NS = { Ray: Ray, Vec: Vec };
function run(n) { let s = 0; for (let i = 0; i < n; i++) { const a = new Vec(i, 1), b = new Vec(2, i); const r = new Ray(a, Vec.sub(a, b)); s += r.d.dot(r.p) + r.o.x; } return s; }
function runNs(n) { let s = 0; for (let i = 0; i < n; i++) { const a = new NS.Vec(i, 1), b = new NS.Vec(2, i); const r = new NS.Ray(a, NS.Vec.sub(a, b)); s += r.d.dot(r.p) + r.o.x; } return s; }
var out = [], swap = false;
function pick(a, b) { if (swap) { swap = false; Late = Vec; } return Vec.sub(a, b); }
var Late = class { constructor(p, d) { this.x = p.x + 1000; this.y = d.y; } };
function runLate(n) { let s = 0; for (let i = 0; i < n; i++) { const a = new Vec(i, 1); const r = new Late(a, pick(a, a)); s += r.x === a ? 1 : r.x; } return s; }
out.push(run(3000), run(1), runNs(3000), runNs(1), runLate(3000));
swap = true; out.push(runLate(2));
globalThis.result = out.join('\n');
JS
one() {
  local p="$W/$1"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p.bc" > /dev/null || return 2
  mkdir -p "$p"
  QJS_AOT_BUNDLE_BUDGET=1 "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p.bc" > "$p/aot.txt" 2> "$p/stats.txt"
  grep -qE '^unit-stats fn=run .*enters=[1-9]' "$p/stats.txt" || { echo "FAIL $1: the compiled body does not run"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS construct-callee-exit-test" || { echo "FAIL construct-callee-exit-test"; exit 1; }
