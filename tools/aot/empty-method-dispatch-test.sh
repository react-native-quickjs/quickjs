#!/bin/bash
#
# empty-method-dispatch-test.sh -- a call with several callees recognises an empty one that has no compiled entry.
#
# A method with an empty body is expanded at the call as nothing, and is known by its code. The code test was compiled out when the unit had no entry for the method, so each call
# that met it left the compiled caller. The caller must keep running, and the compiled run must print what the plain run prints, also after the empty method is replaced.
#
#   tools/aot/empty-method-dispatch-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/empty-method-dispatch-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function One(v) { this.r = v; } function Two(a, b) { this.r = 0; this.a = a; this.b = b; } function Three(a) { this.r = 0; this.a = a; this.c = 0; }
One.prototype.mark = function (m) { };
Two.prototype.mark = function (m) { this.a.m = m; this.b.m = m + this.a.k; this.r = m + this.b.m; };
Three.prototype.mark = function (m) { this.a.m = m; this.c = m; this.r = m + 1; };
function visit(o, m) { var tag = ''; o.mark(m); if (m % 8 === 1) tag = tag + 'ab'; return o.r + tag.length; }
function Node(k) { this.k = k; this.m = 0; }
var ns = [new Node(1), new Node(2)], os = [new Three(ns[0]), new One(5), new Two(ns[0], ns[1]), new Three(ns[1]), new One(6), new Three(ns[0])], out = [], t = 0;
function run(n) { var s = 0; for (var i = 0; i < n; i++) s = (s + visit(os[i % 6], i)) % 1000003; return s; }
for (var r = 0; r < 300; r++) t += run(60);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
out.push('undefined ' + os[1].mark(1));
One.prototype.mark = function (m) { this.r = m; }; out.push('replaced ' + run(30));
One.prototype.mark = function (m) { }; out.push('empty again ' + run(30));
os[1].mark = function (m) { throw new Error('own ' + m); }; var e1; try { run(9); } catch (e) { e1 = e.message; } out.push(e1);
delete os[1].mark; out.push('deleted ' + run(30)); out.push('after ' + run(60));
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
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --hot-cover 0.97 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p.bc" > "$p/aot.txt" 2> "$p/stats.txt"
  awk '/^unit-stats fn=(visit|run) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(visit|run) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS empty-method-dispatch-test" || { echo "FAIL empty-method-dispatch-test"; exit 1; }
