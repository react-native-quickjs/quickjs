#!/bin/bash
#
# rope-char-code-test.sh -- charCodeAt on a string just built by concatenation stays in the compiled loop.
#
# Such a string is kept as a tree of its parts until something needs its characters. The inline charCodeAt left the function on one; the engine now makes it flat at the first
# access and the loop goes on. The loop must keep running and the compiled run must print what the plain run prints.
#
#   tools/aot/rope-char-code-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/rope-char-code-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function codes(str) { var a = []; for (var i = 0, n = str.length; i < n; ++i) a[i] = str.charCodeAt(i); return a; }
function build(n, k) { var l = '', r = ''; for (var i = 0; i < n; i++) { l = l + 'left part of the text ' + k; r = 'right part of the text ' + i + r; } return l + r; }
function hash(a) { var h = 7; for (var i = 0; i < a.length; i++) h = (h * 31 + a[i]) | 0; return h; }
var out = [], t = 0;
for (var r = 0; r < 400; r++) t = (t + hash(codes(build(20, r)))) | 0;
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var w = build(30, '\\u1234') + build(30, 'x'); out.push('wide ' + hash(codes(w)) + ' ' + w.length + ' ' + (w === build(30, '\\u1234') + build(30, 'x')));
var keep = []; for (var k = 0; k < 200; k++) { var s = build(12, k); keep.push(s, s + build(12, 'q')); codes(s); } var junk = []; for (k = 0; k < 30000; k++) junk[k % 99] = 'g' + k;
var h = 0; for (k = 0; k < keep.length; k++) h = (h + hash(codes(keep[k]))) | 0; out.push('kept ' + h);
out.push('empty ' + codes('').length + ' ' + codes('' + '').length + ' ' + ('ab' + build(20, 1)).charCodeAt(99999));
out.push('odd ' + codes({ length: 2, charCodeAt: function (i) { return i + 5; } }).join()); out.push('after ' + hash(codes(build(20, 3))));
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
  awk '/^unit-stats fn=(codes) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(codes) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS rope-char-code-test" || { echo "FAIL rope-char-code-test"; exit 1; }
