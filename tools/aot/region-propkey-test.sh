#!/bin/bash
#
# region-propkey-test.sh -- `a[i] op= v` and `x & 0xffffffff` inside a compiled region.
#
# The key of a compound store is an int in the profile; any other key, and a receiver that is null or undefined, leaves the region before the
# instruction. A bit operation with a constant outside the int range uses the constant's ToInt32.
#
#   tools/aot/region-propkey-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-propkey-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
const out = [];
function low(x, y) { return ((x & 0xffffffff) + (y & 0xffffffff)) & 0xffffffff; }
function hash(a, n, v) { for (let i = 0; i < n; i++) { a[i & 3] ^= low(a[(i + 1) & 3], v + i); a[i & 3] += low(i, 7); } return a[0]; }
function bits(x) { return low(x, 1) ^ (x | 0x80000000) ^ (x ^ 0xfffffffe) ^ (x & 1e20) ^ (x << 4294967297) ^ (x >> 4294967298) ^ (x & 4294967295.75) ^ (x | -2147483649) ^ (x >>> 4294967295); }
function at(o, k, v) { o[k] ^= low(v, 1); return o[k]; }
function bump(o, k, v) { o[k] += low(v, 0); return o[k]; }
function grid(m, r, c, v) { for (let i = 0; i < c; i++) m[r][i] ^= low(v, i); return m[r][c - 1]; }
let h = 0;
const mix = (v) => { h = (h * 31 + (v | 0)) | 0; };
const a = [1, 2, 3, 4], m = [[1, 2, 3], [4, 5, 6]];
for (let i = 0; i < 6000; i++) { mix(hash(a, 8, i)); for (let k = 0; k < 4; k++) a[k] |= 0; mix(bits(i * 7919)); mix(at(a, i & 3, i)); mix(bump(a, i & 3, i & 15)); mix(grid(m, i & 1, 3, i)); }
out.push(h, a.join(), m.join('|'));
const say = (f) => { try { out.push(String(f())); } catch (e) { out.push(e.name + ': ' + (e instanceof TypeError)); } };
for (const x of [0, -1, 1, 2147483647, -2147483648, 4294967295, 1.5, -1.5, NaN, Infinity, -0, 1e21, '12', 'x', null, undefined, true, { valueOf() { return 5; } }]) say(() => bits(x));
say(() => bits(5n)); say(() => bits(Symbol()));
const keys = ['1', 'name', 1.5, -1, -0, NaN, 4294967295, 4294967296, null, undefined, true, 7, { toString() { out.push('key read'); return '2'; } }];
for (const k of keys) { const o = [10, 20, 30], p = { 1: 5, name: 6, '-1': 7 }; say(() => at(o, k, 9) + ' ' + JSON.stringify(o) + ' ' + Object.keys(o)); say(() => bump(p, k, 9) + ' ' + JSON.stringify(p)); }
{ const s = Symbol('s'), o = { [s]: 3 }; say(() => at(o, s, 9)); }
for (const o of [null, undefined, 5, 'text', true]) { say(() => at(o, 1, 9)); say(() => bump(o, 0, 9)); say(() => at(o, { toString() { out.push('primitive'); return '1'; } }, 9)); }
{ const log = [], o = { get 1() { log.push('get'); return 4; }, set 1(v) { log.push('set ' + v); } }; say(() => at(o, 1, 2)); out.push(log.join()); }
{ const o = new Proxy([1, 2], { get(t, k) { out.push('get ' + String(k)); return t[k]; }, set(t, k, v) { out.push('set ' + String(k) + ' ' + v); t[k] = v; return true; } }); say(() => at(o, 1, 2)); }
{ const f = Object.freeze([1, 2]); say(() => at(f, 1, 2)); }
{ const u = new Uint8Array(4); say(() => at(u, 3, 300) + ' ' + at(u, 9, 1) + ' ' + u.join()); }
say(() => grid([[1.5, '2', null], []], 0, 3, 5)); say(() => grid([], 0, 3, 5)); say(() => grid([[1]], 0, 3, 5));
say(() => hash([1.5, '7', undefined, 9n], 2, 3)); say(() => hash([1.5, '7', undefined, 9], 4, 3)); say(() => hash(null, 4, 3));
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_REGION_WHY=1 "$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
! grep -q 'to_propkey2 is not in\|property key that is not known\|binary_cpool (sub' "$W/gen.log" || { echo "FAIL property key: a function is not compiled as a region"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL property key: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 70 ] || { echo "FAIL property key: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL property key"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   property key: $(wc -l < "$W/plain.txt") lines"
