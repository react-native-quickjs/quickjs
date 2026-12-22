#!/bin/bash
#
# empty-cell-copy-test.sh -- an inline copy of a function whose own body fills no cache cell binds its method at the first access.
#
# `sync` calls a method of a field's object. Its cells are empty when the copy is first entered: the copy fills them and is entered from the next call on. Afterwards the
# method is replaced, shadowed, moved to another prototype and made to throw, by code the analysis cannot see. The compiled run must print what the plain run prints.
#
#   tools/aot/empty-cell-copy-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/empty-cell-copy-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function M() { this.a = 1; this.b = 0; }
M.prototype.set = function (t) { var c = Math.cos(t), s = Math.sin(t); this.a = c; this.b = s; };
function X() { this.r = new M(); this.px = 0; this.py = 0; }
function B(k) { this.xf = new X(); this.ang = k; this.cx = k; this.cy = 2 * k; }
B.prototype.sync = function () { this.xf.r.set(this.ang); var r = this.xf.r; this.xf.px = this.cx - (r.a * 0.5 + r.b * 0.25); this.xf.py = this.cy - (r.b * 0.5 + r.a * 0.25); };
function solve(bs, n) { var s = 0; for (var i = 0; i < n; i++) for (var j = 0; j < bs.length; j++) { var b = bs[j]; b.ang += 0.01; b.sync(); s += b.xf.px + b.xf.py; } return s; }
var bs = [new B(1), new B(2), new B(3)], t = 0, out = [];
for (var r = 0; r < 300; r++) t += solve(bs, 20);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return String(g()); } catch (e) { return e.name + ':' + e.message.slice(0, 4); } }, old = M.prototype.set;
M.prototype.set = function (t) { this.a = t; this.b = arguments.length; }; out.push('replaced ' + solve(bs, 3));
bs[1].xf.r.set = function (t) { this.a = -1; this.b = -2; }; out.push('own ' + solve(bs, 3)); delete bs[1].xf.r.set;
bs[2].xf.r = { a: 5, b: 6, set: function () { this.a++; } }; out.push('other ' + solve(bs, 3));
bs[0].xf.r = Object.create(M.prototype); out.push('bare ' + solve(bs, 3));
Object.defineProperty(M.prototype, 'set', { configurable: true, get: function () { out.push('get'); return old; } }); out.push('getter ' + solve([bs[1]], 2));
Object.defineProperty(M.prototype, 'set', { configurable: true, writable: true, value: function (t) { throw new Error('stop'); } }); out.push('throws ' + attempt(function () { return solve(bs, 2); }));
M.prototype.set = 7; out.push('nofn ' + attempt(function () { return solve([bs[1]], 2); }).slice(0, 9));
M.prototype.set = old; bs[0].xf.r = null; out.push('null ' + attempt(function () { return solve([bs[0]], 2); }).slice(0, 9));
out.push('after ' + solve([new B(4), new B(5)], 50));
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
  grep -q "define E_GMF" "$p/u.c" || { echo "FAIL $1: no copy fills its cells"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS empty-cell-copy-test" || { echo "FAIL empty-cell-copy-test"; exit 1; }
