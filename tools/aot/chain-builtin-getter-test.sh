#!/bin/bash
#
# chain-builtin-getter-test.sh -- `o.set.size` in a small function goes on after the getter the engine runs for its second read.
#
# No cache holds the getter of a Set or a Map, so the read is made by the engine with the values the function still needs kept alive. Getters that allocate, throw or replace the
# object they are read from follow. The compiled run must print what the plain run prints.
#
#   tools/aot/chain-builtin-getter-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/chain-builtin-getter-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function T() { this.x = new Set(); this.w = false; this.log = 0; }
function drop(t, n) { t.x.delete(n); 0 === t.x.size && mark(t); }
function mark(t) { if (t.w === false) { t.w = true; t.log++; } }
function size(t) { var r = t.log; return t.x.size + r; }
var ts = [new T(), new T(), new T()], out = [], s = 0;
function run(n) { for (var i = 0; i < n; i++) { var t = ts[i % 3]; t.x.add(i); if (i & 1) t.x.add(-1); s += size(t); drop(t, i); drop(t, -1); t.w = false; } return s; }
for (var r = 0; r < 300; r++) run(40);
out.push('train ' + s + ' ' + ts[0].log);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return String(g()); } catch (e) { return e.name; } }, mk = function (x) { var t = new T(); t.x = x; return t; };
out.push('map ' + size(mk(new Map([[1, 2]])))); out.push('plain ' + size(mk({ size: 5 })) + ' ' + size(mk({})) + ' ' + size(mk('abc')) + ' ' + size(mk([1])));
out.push('null ' + attempt(function () { return size(mk(null)); }) + ' ' + attempt(function () { return size(mk(undefined)); })); out.push('wrong ' + attempt(function () { return size(mk(Object.create(Set.prototype))); }));
out.push('frac ' + size(mk({ get size() { return 1.5; } })) + ' ' + size(mk({ get size() { return 'str'; } })) + ' ' + size(mk({ get size() { return 4294967296; } })));
var me = mk(null); me.x = { get size() { me.x = null; var j = []; for (var i = 0; i < 5000; i++) j[i % 60] = { i: 'k' + i }; me.log = 'new'; return { toString: function () { return 'obj' + j.length; } }; } }; out.push('replaced ' + size(me) + ' ' + me.log);
out.push('throws ' + attempt(function () { return size(mk({ get size() { throw new RangeError('x'); } })); })); out.push('proxy ' + size(mk(new Proxy({ size: 9 }, {}))) + ' ' + attempt(function () { return size(mk(new Proxy(new Set(), {}))); }));
var d = Object.getOwnPropertyDescriptor(Set.prototype, 'size'); Object.defineProperty(Set.prototype, 'size', { configurable: true, get: function () { return 0; } }); out.push('patched ' + size(ts[0]) + ' ' + run(6)); Object.defineProperty(Set.prototype, 'size', d);
out.push('after ' + run(9) + ' ' + ts.map(function (t) { return t.log; }).join(' '));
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
  grep -q "_o = JS_GetProperty(ctx, v[0-9]*, qjs_aot_ld_u32(ecb + [0-9]*)); _r = JS_IsException" "$p/u.c" || { echo "FAIL $1: the second read is not made by the engine"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS chain-builtin-getter-test" || { echo "FAIL chain-builtin-getter-test"; exit 1; }
