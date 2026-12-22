#!/bin/bash
#
# store-over-string-test.sh -- an element store in a compiled loop may replace a string or an object.
#
# A store in a group of checked accesses left the function when the element it replaced was a counted value, so a loop that converts an array in place was interpreted. The old value is released
# after the store instead. Values read before the store stay usable. The loop must keep running and the compiled run must print what the plain run prints.
#
#   tools/aot/store-over-string-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/store-over-string-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function conv(a) { for (var i = 0, n = a.length; i < n; i++) a[i] = parseFloat(a[i] || 0); return a; }
function swap(a, log) { for (var i = 0; i < a.length; i++) { var old = a[i]; if (old.length) { a[i] = i; log.n = log.n + old.length; } } return a; }
function mk(n) { var a = []; for (var i = 0; i < n; i++) a.push('' + i * 1.5); return a; }
function sum(a) { var s = 0; for (var i = 0; i < a.length; i++) s += a[i]; return s; }
var out = [], t = 0, log = { n: 0 };
for (var r = 0; r < 500; r++) { t += sum(conv(mk(12))) + sum(swap(mk(12), log)); }
out.push('train ' + t + ' ' + log.n);
if (!TRAIN) (0, eval)(`
var junk = [], w = [], k; for (k = 0; k < 400; k++) w.push(conv(['1' + k, '2.5', { toString: function () { return '7'; } }, [k], null, undefined, '', 'x']));
for (k = 0; k < 30000; k++) junk[k % 99] = { s: 'j' + k };
out.push('mixed ' + w[7].join() + ' ' + w[399].join());
var shared = 'keep' + junk.length, held = [shared, shared, [shared]]; swap(held, log); for (k = 0; k < 30000; k++) junk[k % 99] = 'z' + k; out.push('held ' + shared + ' ' + JSON.stringify(held));
var hole = ['1', , '3']; Array.prototype[1] = '9'; out.push('hole ' + conv(hole).join() + ' ' + (1 in hole)); delete Array.prototype[1];
var fz = Object.freeze(['1', '2']); out.push('frozen ' + conv(fz).join());
out.push('after ' + sum(conv(mk(20))));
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
  awk '/^unit-stats fn=(conv|swap) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(conv|swap) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS store-over-string-test" || { echo "FAIL store-over-string-test"; exit 1; }
