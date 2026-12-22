#!/bin/bash
#
# from-char-code-test.sh -- String.fromCharCode in a compiled loop is called without a frame.
#
# The function runs no JavaScript for primitive arguments, so a compiled site calls it straight. The compiled run must print what the plain run prints: for
# numbers outside 16 bits, fractions, strings, other primitives, several arguments, and for arguments that run code or throw.
#
#   tools/aot/from-char-code-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/from-char-code-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function text(a) { var s = ''; for (var i = 0; i < a.length; i++) s += String.fromCharCode(a[i]); return s; }
var a = [], out = [], t = 0;
for (var i = 0; i < 50; i++) a.push(40 + i);
for (var r = 0; r < 400; r++) t += text(a).length;
out.push('train ' + t + ' ' + text(a));
if (!TRAIN) (0, eval)(`
var codes = function (s) { var c = []; for (var i = 0; i < s.length; i++) c.push(s.charCodeAt(i)); return c.join(); }, attempt = function (g) { try { return codes(g()); } catch (e) { return e.name + ' ' + /text/.test(e.stack); } };
out.push(attempt(function () { return text([65.9, -1, 65601, 1e10, NaN, Infinity, -0, 4294967361]); }));
out.push(attempt(function () { return text(['66', '', 'x', ' 67 ', true, null, undefined]); }));
out.push(attempt(function () { return text([{ valueOf: function () { return 68; } }, [69]]); }));
out.push(attempt(function () { return text([65, Symbol('q')]); })); out.push(attempt(function () { return text([65, 10n]); }));
out.push(attempt(function () { return text([65, { valueOf: function () { throw new RangeError('v'); } }]); }));
var f = String.fromCharCode; String.fromCharCode = function (c) { return '<' + c + '>'; }; out.push(text([1, 2])); String.fromCharCode = f; out.push('after ' + text(a));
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
  awk '/^unit-stats fn=(text) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 20 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(text) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS from-char-code-test" || { echo "FAIL from-char-code-test"; exit 1; }
