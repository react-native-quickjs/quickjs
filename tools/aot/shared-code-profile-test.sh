#!/bin/bash
#
# shared-code-profile-test.sh -- two functions of the same code share one profile entry: a branch only one of them takes is compiled.
#
# `init` is called without arguments half of the time, `set` always with both; their code is the same. The compiled body must not leave at the default branches, and the
# compiled run must print what the plain run prints.
#
#   tools/aot/shared-code-profile-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/shared-code-profile-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function V() { this.x = 0; this.y = 0; }
V.prototype.init = function (a, b) { if (a === undefined) a = 0; if (b === undefined) b = 0; this.x = a; this.y = b; };
V.prototype.set = function (a, b) { if (a === undefined) a = 0; if (b === undefined) b = 0; this.x = a; this.y = b; };
function run(n) { var o = new V(), s = 0; for (var i = 0; i < n; i++) { if (i & 1) o.init(); else o.init(i, i + 1); s += o.x + o.y; o.set(i, 2); s += o.x * o.y; } return s; }
var out = [], t = 0;
for (var r = 0; r < 400; r++) t += run(40);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var o = new V(); var s = function () { return typeof o.x + o.x + ',' + typeof o.y + o.y; };
o.init(); out.push(s()); o.set(); out.push(s()); o.set(1); out.push(s()); o.init(undefined, 'q'); out.push(s()); o.set(null, 2.5); out.push(s()); o.init(-0, NaN); out.push(1 / o.x + s());
out.push('after ' + run(50));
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
  if awk '/^E_TEXT.*JSValue aot_[a-z]*_[0-9a-f]*\(/ { b = "" } { b = b $0 } /exit at the first unlowered/ && b ~ /JS_TAG_UNDEFINED\) == 0/ { f = 1 } END { exit !f }' "$p/u.c"; then echo "FAIL $1: a default branch is an exit"; return 1; fi
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS shared-code-profile-test" || { echo "FAIL shared-code-profile-test"; exit 1; }
