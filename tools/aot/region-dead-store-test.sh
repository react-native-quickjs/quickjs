#!/bin/bash
#
# region-dead-store-test.sh -- a captured variable that compiled code stores several times in a row.
#
# Only the last store is made when nothing can look at the variable in between. A call, a getter, an exception, a branch or a store to another
# variable in between keeps the earlier store, and the value from before the first store is let go once.
#
#   tools/aot/region-dead-store-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-dead-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const out = [];
const R = (function () {   // a captured number that one call stores several times
  let seed = 49734321, other = 7, text = 'start';
  Math.next = function () {
    seed = ((seed + 0x7ed55d16) + (seed << 12)) & 0xffffffff;
    seed = ((seed ^ 0xc761c23c) ^ (seed >>> 19)) & 0xffffffff;
    seed = ((seed + 0x165667b1) + (seed << 5)) & 0xffffffff;
    seed = ((seed ^ 0xb55a4f09) ^ (seed >>> 16)) & 0xffffffff;
    return (seed >>> 0) / 0x100000000;
  };
  Math.two = function (v) { seed = (seed + v) | 0; other = seed ^ 5; seed = (seed * 3) | 0; other = (other + 1) | 0; return seed; };   // two variables in turn
  Math.look = function (v, f) { seed = (seed + v) | 0; const s = f(); seed = (seed ^ s) | 0; seed = (seed + 1) | 0; return s; };   // another function reads the first store
  Math.cond = function (v) { seed = (seed + v) | 0; if (v & 1) seed = (seed ^ 77) | 0; seed = seed & 0x3fffffff; return seed; };   // a branch between the stores
  Math.thro = function (v, o) { seed = (seed + v) | 0; const k = o.x; seed = (seed + k) | 0; return seed; };   // a read that can run code or throw between
  Math.dbl = function (v) { seed = seed + v * 0.5; seed = seed * 0.25; seed = Math.floor(seed) | 0; return seed; };   // doubles
  Math.txt = function (v) { text = 't' + v; seed = v | 0; seed = (seed + 2) | 0; text = seed; text = (seed + 1) | 0; return text; };   // over a string
  return { get seed() { return seed; }, set seed(v) { seed = v; }, get other() { return other; }, get text() { return text; }, read: () => seed };
})();
let h = 0; const mix = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
const O = { x: 3 };
function next(n) { let s = 0; for (let i = 0; i < n; i++) s += Math.next(); return s; }
function two(n) { let s = 0; for (let i = 0; i < n; i++) s = (s + Math.two(i)) | 0; return s; }
function look(n) { let s = 0; for (let i = 0; i < n; i++) s = (s + Math.look(i, R.read)) | 0; return s; }
function cond(n) { let s = 0; for (let i = 0; i < n; i++) s = (s + Math.cond(i)) | 0; return s; }
function thro(n, o) { let s = 0; for (let i = 0; i < n; i++) s = (s + Math.thro(i, o)) | 0; return s; }
function dbl(n) { let s = 0; for (let i = 0; i < n; i++) s += Math.dbl(i); return s; }
function txt(n) { let s = 0; for (let i = 0; i < n; i++) s += Math.txt(i); return s; }
for (let i = 0; i < 1500; i++) { mix(next(6)); mix(R.seed); mix(two(5)); mix(R.other); mix(look(5)); mix(cond(6)); mix(thro(5, O)); mix(dbl(5)); mix(R.seed); mix(txt(5)); mix(R.text); }
out.push(h, R.seed, R.other, R.text);
if (!TRAIN) {
  for (const v of ['a string', { a: 1 }, 1.5, null, undefined, NaN, 5n]) {   // the first read is no int: the call leaves the compiled code
    for (const f of [next, two, cond, dbl]) { R.seed = v; let r; try { r = String(f(3)); } catch (e) { r = e.name; } out.push(r + ' ' + String(R.seed)); }
  }
  R.seed = 5; { const o = { get x() { return R.seed; } }; out.push(thro(4, o), R.seed); }   // the getter sees the store before it
  { const o = { get x() { throw new Error('at ' + R.seed); } }; try { thro(4, o); } catch (e) { out.push(e.message, R.seed); } }
  { const big = { s: 'x'.repeat(50) }; R.seed = big; out.push(txt(2), R.seed, big.s.length); }   // the value before both stores is let go once
  R.seed = 1; out.push(next(3), R.seed);
}
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
stores() { grep -c 'JSValue \*vp_ = q2_vref_ptr' "$1"; }
make_unit() { "$gen" --out "$W/$1.c" --layout-header "$W/$1-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }; }
QJS_AOT_REGION_NODEADCELL=1 make_unit all
make_unit u
[ "$(stores "$W/u.c")" -le $(($(stores "$W/all.c") - 3)) ] || { echo "FAIL dead store: no store was left out"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
[ "$(sed -n 's/^aot: .* enter=\([0-9]*\) .*/\1/p' "$W/stats.txt")" -ge 5000 ] || { echo "FAIL dead store: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 40 ] || { echo "FAIL dead store: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL dead store"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   dead store: $(wc -l < "$W/plain.txt") lines, $(stores "$W/u.c") of $(stores "$W/all.c") stores"
