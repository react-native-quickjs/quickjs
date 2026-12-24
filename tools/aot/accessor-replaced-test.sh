#!/bin/bash
#
# accessor-replaced-test.sh -- a getter of a prototype is replaced by another one while compiled code reads it.
#
# The property stays an accessor, so neither the object's shape nor the property's flags change. The training run never replaces a getter; the
# run that is compared does, between two calls of the compiled loops and in the middle of one, and must print what the plain run prints.
#
#   tools/aot/accessor-replaced-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/accessor-replaced-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
var hook = null;
function P(x) { this.x = x; this.y = 2; }
P.prototype.id = function () { return this.y; };
function accessor(name, get) { Object.defineProperty(P.prototype, name, { get: get, configurable: true }); }
accessor("dbl", function () { return this.x * 2; });
accessor("own", function () { return this.x; });
accessor("sum", function () { let s = 0; for (let i = 0; i < 3; i++) s += this.x + i; return s; });
class C { constructor(v) { this.v = v; } get big() { return this.v > 2 ? this.v : 0; } get plain() { return this.v; } }
function reads(p, n) { let s = 0; for (let j = 0; j < n; j++) { s = (s + p.dbl + p.id()) | 0; s = (s + p.own) | 0; s = (s + p.sum) | 0; } return s; }
function hooked(p, n) { let s = 0; for (let j = 0; j < n; j++) { s = (s + p.dbl + p.own + p.sum) | 0; if (hook !== null && j === 500) hook(); } return s; }
function classes(c, n) { let s = 0; for (let j = 0; j < n; j++) { s = (s + c.big + c.plain) | 0; if (hook !== null && j === 700) hook(); } return s; }
const out = [], p = new P(5), c = new C(7);
for (let k = 0; k < 30; k++) out.push(reads(p, 1000), hooked(p, 1000), classes(c, 1000));
if (!TRAIN) {
  const redo = (o, name, get) => Object.defineProperty(o, name, { get: get });
  redo(P.prototype, "dbl", function () { return 31; }); out.push(reads(p, 1000));
  redo(P.prototype, "own", function () { return this.y; }); out.push(reads(p, 1000));
  redo(P.prototype, "sum", function () { return this.x - 1; }); out.push(reads(p, 1000), hooked(p, 1000));
  hook = function () { redo(P.prototype, "dbl", function () { return this.x * 3; }); redo(P.prototype, "own", function () { return -1; }); };
  out.push(hooked(p, 1000), hooked(p, 1000));
  hook = function () { redo(C.prototype, "big", function () { return 1; }); redo(C.prototype, "plain", function () { return this.v * 5; }); };
  out.push(classes(c, 1000), classes(c, 1000));
  hook = null;
  // only the setter is new, then the getter is taken away
  Object.defineProperty(P.prototype, "own", { set: function (v) { this.y = v; } }); p.own = 9; out.push(reads(p, 1000));
  redo(P.prototype, "own", undefined); out.push(String(p.own), reads(p, 1000));
}
globalThis.result = out.join(" ");
E
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL accessor-replaced-test: generator"; exit 1; }
grep -q "qjs_aot_fact_getter(" "$W/u.c" || { echo "FAIL accessor-replaced-test: no compiled code relies on a getter"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL accessor-replaced-test: no compiled code ran"; exit 1; }
if cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "PASS accessor-replaced-test"
else echo "FAIL accessor-replaced-test"; diff <(tr ' ' '\n' < "$W/plain.txt") <(tr ' ' '\n' < "$W/aot.txt") | head -20; exit 1; fi
