#!/bin/bash
#
# late-callee-test.sh -- the hot callee of a call site is bound also when the site's table was full before it came.
#
# A profile keeps the first four callees of a site. Here the fifth makes nearly all the calls and no site lists it: it is found by its number of calls. Every use of a callee tests
# the function at run time, so a site that calls something else must behave as before. The compiled run must print what the plain run prints.
#
#   tools/aot/late-callee-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/late-callee-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function a1(x) { return x + 1; } function a2(x) { return x + 2; } function a3(x) { return x + 3; } function a4(x) { return x + 4; }
function hot(x) { return (x & 1) === 0 ? x : -1; }
function site(f, x) { return f(x); }
function loop(f, n) { var s = 0; for (var i = 0; i < n; i++) s += site(f, i); return s; }
var out = [], t = 0;
t += loop(a1, 5) + loop(a2, 5) + loop(a3, 5) + loop(a4, 5);
for (var r = 0; r < 300; r++) t += loop(hot, 100);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return String(g()); } catch (e) { return e.name; } };
out.push('hot ' + loop(hot, 50)); out.push('old ' + loop(a1, 9) + ' ' + loop(a4, 9));
out.push('new ' + loop(function (x) { return x * 3; }, 9)); out.push('closure ' + loop((function (k) { return function (x) { return x + k; }; })(7), 9));
out.push('builtin ' + loop(Math.sqrt, 9)); out.push('bound ' + loop(hot.bind(null, 4), 9)); out.push('proxy ' + loop(new Proxy(hot, {}), 9));
out.push('string ' + site(hot, '6') + ' ' + site(hot, 'x') + ' ' + site(hot)); out.push('object ' + site(hot, { valueOf: function () { return 8; } }));
out.push('nofn ' + attempt(function () { return site(5, 1); }) + ' ' + attempt(function () { return site(null, 1); }));
out.push('throws ' + attempt(function () { return loop(function () { throw new RangeError('x'); }, 3); })); out.push('symbol ' + attempt(function () { return site(hot, Symbol('q')); }));
out.push('after ' + loop(hot, 60));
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
  H=$(sed -n 's/^F \([0-9a-f]*\) name=hot .*/\1/p' "$p.qjsprof" | head -1); ! grep -q "callee=bc:$H" "$p.qjsprof" && grep -q "q2_call_entry_[a-z]*(ctx, v[0-9]*, (const void \*)aot_f_$H" "$p/u.c" || { echo "FAIL $1: the late callee is not bound at the site, or the profile lists it"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS late-callee-test" || { echo "FAIL late-callee-test"; exit 1; }
