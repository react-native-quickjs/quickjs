#!/bin/bash
#
# frameless-loose-eq-test.sh -- `a == b` of an object and a primitive is decided by the engine without leaving the compiled function.
#
# Comparing an object with a string or a number converts the object, which can run code. A small function compiled without a frame was left at every such comparison and then switched off. The function must
# stay on, and the compiled run must print what the plain run prints, with conversions that return, throw and collect garbage.
#
#   tools/aot/frameless-loose-eq-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/frameless-loose-eq-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
var END = {}, NIL = { toString: function () { return 'nil'; } };
function isEnd(v) { return v == END; } function notNil(v) { return v != NIL; }
var vs = [1, 'a', END, 2.5, {}, 'str', [1], 7, 'nil', '[object Object]'], out = [], t = 0;
function run(n) { var c = 0; for (var i = 0; i < n; i++) { var v = vs[i % vs.length]; if (isEnd(v)) c++; if (notNil(v)) c += 2; } return c; }
for (var r = 0; r < 400; r++) t += run(50);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return String(g()); } catch (e) { return e.message; } };
out.push([null, undefined, true, 0, '', NaN, 10n].map(function (v) { return isEnd(v) + '/' + notNil(v); }).join());
var n = 0; END.valueOf = function () { n++; var j = []; for (var k = 0; k < 500; k++) j.push({ a: 'x' + k }); return 7; }; out.push('converted ' + run(50) + ' ' + n + ' ' + isEnd('7'));
END.valueOf = function () { throw new Error('conv'); }; out.push(attempt(function () { return isEnd(1); }) + ' ' + isEnd(END) + ' ' + isEnd({}));
out.push(attempt(function () { return isEnd(Symbol('q')); })); delete END.valueOf; out.push('after ' + run(50));
`);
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
  awk '/^unit-stats fn=(isEnd|notNil) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(isEnd|notNil) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS frameless-loose-eq-test" || { echo "FAIL frameless-loose-eq-test"; exit 1; }
