#!/bin/bash
#
# region-cell-store-test.sh -- stores to captured variables, and `Math.f(<code with effects>)`, inside a compiled region.
#
# A cell takes any value and lets the old one go. The Math method is read before its argument runs: replacing it while the argument runs does not
# change this call, and an argument that is no number leaves the region at the call, so the code of the argument runs once.
#
#   tools/aot/region-cell-store-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-cell-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const out = [];
const R = (function () {   // the captured variables of functions that are reached through a global object
  let seed = 49734321, calls = 0, last = null, hook = null;
  Math.random = function () { calls++; seed = (seed * 1103515245 + 12345) & 0x7fffffff; if (hook !== null) return hook(seed); return seed / 0x7fffffff; };
  Math.keep = function (v) { const old = last; last = v; return old; };
  return { set hook(f) { hook = f; }, get calls() { return calls; }, get seed() { return seed; }, get last() { return last; } };
})();
function pick(n, m) { let s = 0; for (let i = 0; i < m; i++) s += Math.floor(Math.random() * n); return s; }
function shuffle(a) { for (let i = a.length; i !== 0;) { const j = Math.floor(Math.random() * i); i--; const t = a[i]; a[i] = a[j]; a[j] = t; } return a; }
function pair(n, m) { let s = 0; for (let i = 0; i < m; i++) s += Math.max(Math.random() * n | 0, Math.random() * n | 0) + Math.sqrt(Math.abs(Math.random() - 1)); return s; }
function raw(m) { let r; for (let i = 0; i < m; i++) r = Math.floor(Math.random()); return r; }
function nest(n, m) { let s = 0; for (let i = 0; i < m; i++) s += Math.floor(Math.floor(Math.random() * n) / 2 + Math.random()); return s; }
function swap(v, m) { let o; for (let i = 0; i < m; i++) o = Math.keep(v); return o; }
let h = 0;
const mix = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
const deck = []; for (let i = 0; i < 52; i++) deck.push('c' + i);
for (let i = 0; i < 3000; i++) { mix(pick(i + 1, 3)); if (i % 20 === 0) mix(shuffle(deck).join()); mix(pair(9, 3)); mix(raw(3)); mix(nest(i, 3)); mix(swap(i & 1 ? i : i + 0.5, 1 + (i & 1))); }
out.push(h, R.calls, R.seed, deck.join());
if (!TRAIN) {
for (const v of ['text' + h, { a: h }, [h], null, undefined, 1.5, true, 10n ** 20n, Symbol('s'), () => 1, R]) { const o = swap(v, 1); out.push('held ' + typeof o + ' ' + (R.last === v)); }
for (let i = 0; i < 300; i++) swap({ i, s: 'object ' + i }, 1);   // the old value is let go
out.push(JSON.stringify(R.last)); { const o = { x: 1 }; swap(o, 1); swap(o, 1); swap(o, 1); out.push(swap(null, 1) === o, o.x); }
const vals = [0.75, '7.9', 'x', null, undefined, true, { valueOf() { out.push('valueOf'); return 3.7; } }, -0.5, -0, NaN, Infinity, 1e300, 5n, Symbol()];
for (const v of vals) { const c0 = R.calls; let r; R.hook = () => v; try { r = raw(1); r = Object.is(r, -0) ? '-0' : String(r); } catch (e) { r = e.name; } out.push('raw ' + r + ' ' + (R.calls - c0)); try { r = String(pick(3, 1)); } catch (e) { r = e.name; } out.push('pick ' + r + ' ' + (R.calls - c0)); }
{ const c0 = R.calls; R.hook = () => { throw new Error('next'); }; try { raw(1); } catch (e) { out.push(e.message, R.calls - c0); } }
const F = Math.floor;
{ let n = 0; R.hook = () => { n++; Math.floor = () => 'other'; return 2.5; }; out.push('replaced ' + raw(1), n); out.push('replaced ' + raw(1), n); Math.floor = F; }
{ R.hook = () => { delete Math.floor; return '4.5'; }; out.push('deleted ' + raw(1)); try { raw(1); } catch (e) { out.push(e.name); } Math.floor = F; }
{ let k = 0; R.hook = () => ++k * 1.5; out.push('nest ' + nest(3, 1), k, 'pair ' + pair(2, 1), k); }
{ const M = Math; R.hook = () => { globalThis.Math = { floor() { return 'new Math'; }, random: M.random }; return 6.5; }; out.push('Math ' + raw(1), 'Math ' + raw(1)); globalThis.Math = M; }
{ let deep = 0; R.hook = () => deep++ < 5 ? raw(1) + 1.5 : 1; out.push('deep ' + raw(1), deep); }
R.hook = null; out.push(pick(100, 1), R.calls, R.seed);
}
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_REGION_WHY=1 "$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
! grep -q 'put_var_ref is not in the region\|floor: code that can run' "$W/gen.log" && [ "$(grep -c 'JSValue \*vp_ = q2_vref_ptr' "$W/u.c")" -ge 6 ] || { echo "FAIL cell store: a function is not compiled as a region"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
[ "$(grep -c '^aot region .* initialised=1' "$W/stats.txt")" -ge 3 ] || { echo "FAIL cell store: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 60 ] || { echo "FAIL cell store: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL cell store"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   cell store: $(wc -l < "$W/plain.txt") lines"
