#!/bin/bash
#
# region-not-typeof-test.sh -- `!v` and `typeof v` of a string, a symbol or an object are decided inside a region.
#
# The operands are every kind of value, in functions a hot loop holds. The compiled run must print what the plain run prints.
#
#   tools/aot/region-not-typeof-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-not-typeof-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
var K = Symbol('k'), vals = ['', 'x', K, {}, [], null, undefined, 0, -0, 1, NaN, 1.5, true, false, function () {}, 'yy'];
function not(v) { return !v; }
function isSym(v) { return 'symbol' === typeof v; }
function isFn(v) { return typeof v === 'function'; }
function isUn(v) { return typeof v === 'undefined'; }
function kind(v) { return typeof v; }
function run(a, n) { var s = 0; for (var i = 0; i < n; i++) { var v = a[i % a.length]; if (not(v)) s += 1; if (isSym(v)) s += 100; if (isFn(v)) s += 10000; if (isUn(v)) s += 1000000; if (kind(v) === 'object') s += 7; } return s; }
var out = [], t = 0;
for (var r = 0; r < 400; r++) t += run(vals, 64);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var rope = ''; for (var i = 0; i < 400; i++) rope += 'pq'; var more = [10n, 0n, rope, rope + 'z', Object('s'), new Proxy(function () {}, {}), new Proxy({}, {}), class {}, /x/, new Date(0), Symbol.iterator, String.fromCharCode(0), '0', 'false', Infinity];
out.push('kinds ' + vals.concat(more).map(kind).join(' ')); out.push('nots ' + vals.concat(more).map(function (v) { return not(v) ? 1 : 0; }).join('')); out.push('syms ' + vals.concat(more).map(function (v) { return isSym(v) ? 1 : 0; }).join(''));
out.push('fns ' + vals.concat(more).map(function (v) { return (isFn(v) ? 1 : 0) + (isUn(v) ? 2 : 0); }).join('')); for (var j = 0; j < more.length; j++) out.push(j + ' ' + run([more[j], vals[j]], 40));
out.push('after ' + run(vals, 64));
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
  grep -q "ta_ = qjs_aot_typeof_atom(ctx, x_)" "$p/u.c" && grep -q "tg_ == JS_TAG_STRING) [a-z0-9_]*v[0-9]* = (" "$p/u.c" || { echo "FAIL $1: the region does not decide a string or a symbol"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS region-not-typeof-test" || { echo "FAIL region-not-typeof-test"; exit 1; }
