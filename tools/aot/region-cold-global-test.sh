#!/bin/bash
#
# region-cold-global-test.sh -- a region starts in a host that lacks a global only its never-run code reads.
#
# A global that a program writes at most once was read at the region's start as a constant, also when only a branch the profile never ran reads it. Where the host does not have it
# the region never started, and every entry was served by the slower body. Such a read is an exit. The region must start, and the compiled run must print what the plain run
# prints, also when the branch runs, with and without the global.
#
#   tools/aot/region-cold-global-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-cold-global-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function Vec(x) { this.x = x; this.y = 1; }
Vec.prototype.add = function add(k) { this.x = this.x + k; if (this.x < 0) complain('negative ' + this.x); return this.x + this.y; };
function solve(vs, n) { var s = 0; for (var i = 0; i < n; i++) { for (var j = 0; j < vs.length; j++) { s += vs[j].add(1); } if (s < 0) complain('sum'); } return s; }
var out = [], t = 0;
for (var r = 0; r < 400; r++) t += solve([new Vec(1), new Vec(2), new Vec(3)], 40);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return String(g()); } catch (e) { return e.name; } };
out.push('no global ' + attempt(function () { return solve([new Vec(-9)], 2); }));
var said = []; globalThis.complain = function (m) { said.push(m); };
out.push('global ' + solve([new Vec(-4), new Vec(1)], 6) + ' ' + said.join());
delete globalThis.complain; out.push('gone ' + attempt(function () { return solve([new Vec(-9)], 2); }));
out.push('after ' + solve([new Vec(1), new Vec(2)], 50)); out.push('end');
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
  awk '/^unit-stats fn=(solve) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(solve) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS region-cold-global-test" || { echo "FAIL region-cold-global-test"; exit 1; }
