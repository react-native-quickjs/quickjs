#!/bin/bash
#
# eval-keeps-layout-test.sh -- code made at run time that could write any property leaves the classes of the unit in use until it does write a constructor's `prototype`.
#
# A body that relies on a class layout refuses its calls once the layout is broken. Evaluating code with a computed store, or a delete, does not break the layouts: the store that
# replaces a `prototype` does, when it happens. The methods must stay compiled after such code ran, and the compiled run must print what the plain run prints, also after
# the evaluated code replaced, redefined or edited a prototype.
#
#   tools/aot/eval-keeps-layout-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/eval-keeps-layout-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function P(x, y) { this.x = x; this.y = y; this.n = 0; }
P.prototype.step = function (d) { this.n = this.n + 1; this.x = this.x + d; return this.x * this.y + this.n; };
function Q(a) { this.a = a; this.b = 1; }
Q.prototype.get = function () { this.b = this.b + 1; return this.a + this.b; };
function run(ps, qs, n) { var s = 0; for (var i = 0; i < n; i++) { s += ps[i % ps.length].step(1) + qs[i % qs.length].get(); s = s % 1000003; } return s; }
function make() { return [[new P(1, 2), new P(3, 4)], [new Q(5), new Q(6)]]; }
var out = [], t = 0, m = make();
for (var r = 0; r < 300; r++) { t += run(m[0], m[1], 40); if (r % 10 === 0) m = make(); }
out.push('train ' + t);
if (!TRAIN) {
  var fill = Function('o', 'k', 'v', 'o[k] = v; delete o.zz; return o;');
  out.push('filled ' + JSON.stringify(fill({}, 'q', 3)));
  var each = Function('ps', 'qs', 'var s = 0; for (var i = 0; i < 3000; i++) s = (s + ps[i & 1].step(1) + qs[i & 1].get()) % 1000003; return s;');
  t += each(m[0], m[1]);
  out.push('hot ' + t);
  (0, eval)(`
var old = make();
fill(P, 'prototype', { step: function (d) { return d * 1000; } }); m = make(); out.push('replaced ' + run(m[0], m[1], 9) + ' ' + run(old[0], old[1], 9));
Object.defineProperty(Q, 'prototype', { value: { get: function () { return 7; } } }); m = make(); out.push('redefined ' + run(m[0], m[1], 9) + ' ' + run(old[0], old[1], 9));
fill(Object.getPrototypeOf(old[0][0]), 'step', function () { return 5; }); out.push('method ' + run(old[0], old[1], 9));
out.push('kinds ' + (m[0][0] instanceof P) + ' ' + (old[0][0] instanceof P) + ' ' + (old[1][0] instanceof Q));
`);
}
globalThis.result = out.join('\n');
JS
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p.bc" > "$p/aot.txt" 2> "$p/stats.txt"
  n=$(sed -n "s/^unit-stats enters=.* refuses=\([0-9]*\).*/\1/p" "$p/stats.txt")
  [ -n "$n" ] && [ "$n" -lt 100 ] || { echo "FAIL $1: the methods refuse their calls ($n) after the evaluated code"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS eval-keeps-layout-test" || { echo "FAIL eval-keeps-layout-test"; exit 1; }
