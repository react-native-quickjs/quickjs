#!/bin/bash
#
# frame-array-test.sh -- a `new Array(4)` that only one compiled region uses is made in the region's frame, and nothing can tell.
#
# The region is left at every point of the array's life: while it is filled, by a value that is no number, by a store past its end, by a
# throw; the array that the interpreter then goes on with must have the same elements, holes and length.
#
#   tools/aot/frame-array-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/frame-array-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
const out = [], A0 = Array.isArray;
let probe = null;
function mix(s, c) {   // the shape of a cipher's column step: two arrays per turn
  for (let k = 0; k < 4; k++) {
    var a = new Array(4), b = new Array(4);
    for (let i = 0; i < 4; i++) { a[i] = s[i][k]; b[i] = s[i][k] & 0x80 ? s[i][k] << 1 ^ 0x11b : s[i][k] << 1; }
    s[0][k] = b[0] ^ a[1] ^ b[1] ^ a[2] ^ a[3];
    s[1][k] = a[0] ^ b[1] ^ a[2] ^ b[2] ^ a[3];
    s[2][k] = a[0] ^ a[1] ^ b[2] ^ a[3] ^ b[3] ^ c;
    s[3][k] = a[0] ^ b[0] ^ a[1] ^ a[2] ^ b[3];
  }
  return s;
}
function shift(s) { const t = new Array(4); for (let r = 1; r < 4; r++) { for (let c = 0; c < 4; c++) t[c] = s[r][(c + r) % 4]; for (let c = 0; c < 4; c++) s[r][c] = t[c]; } return s; }
function doubles(x) { const t = new Array(3); t[0] = x * 0.5; t[1] = x + 0.25; t[2] = t[0] * t[1]; let s = 0; for (let i = 0; i < 3; i++) s += t[i]; return s; }
function part(n, x) { const t = new Array(6); for (let i = 0; i < n; i++) t[i] = x + i; let s = 0; for (let i = 0; i < 6; i++) { const v = t[i]; s += v === undefined ? 1000 : v; } return s * 10 + t.length; }
function past(n, x) { const t = new Array(2); for (let i = 0; i < n; i++) t[i] = x + i; return t.length * 1000 + t[n - 1]; }
function apart(j, x) { const t = new Array(4); t[0] = x; t[j] = x + 1; let s = ''; for (let i = 0; i < 4; i++) s += t[i] + ','; return s + t.length + (1 in t) + (3 in t); }
function other(v, x) { const t = new Array(4); t[0] = x; t[1] = v; t[2] = x + 2; let s = ''; for (let i = 0; i < 4; i++) s += typeof t[i] + ' '; return s + t[1] + t.length; }
function leave(q, x) { const t = new Array(5); t[0] = x; t[1] = x + 1; const y = q.v; t[2] = y; t[3] = 7; return t[0] + t[1] * 2 + t[2] * 3 + t[3] + t.length; }   // q.v can be an accessor that throws or a string
function join(x, how) { const t = new Array(4); for (let i = 0; i < 3; i++) { t[i] = x + i; if (i === how) probe(t[i]); } return t[0] + t[1] + t[2] + t.length; }
function carried(n) { let prev = new Array(2), s = 0; prev[0] = 1; prev[1] = 2; for (let i = 0; i < n; i++) { const cur = new Array(2); cur[0] = prev[1]; cur[1] = prev[0] + i; s += cur[1]; prev = cur; } return s + prev[0]; }
function kept(x) { const t = new Array(3); t[0] = x; t[1] = x; t[2] = x; return t; }
function branchy(x) { let t = new Array(4); for (let i = 0; i < 4; i++) t[i] = i; if (x & 1) { t = new Array(2); t[0] = 5; t[1] = 6; } return t[0] + t[1] + t.length; }
let h = 0;
const add = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
const seen = []; probe = (v) => { h ^= v; };
let st = [[1, 200, 3, 4], [5, 6, 77, 8], [9, 10, 11, 255], [13, 14, 15, 16]];
for (let i = 0; i < 4000; i++) {
  st = shift(mix(st, i & 255)); for (const r of st) for (let k = 0; k < 4; k++) r[k] &= 255;
  add(doubles(i)); add(part(6, i)); add(past(2, i)); add(apart(1, i)); add(other(i, i)); add(leave({ v: i }, i)); add(join(i, 1)); add(carried(i & 7)); add(kept(i).join()); add(branchy(i));
}
out.push(st.join('|'), h);
for (let i = 0; i < 7; i++) out.push('part ' + part(i, 5));
for (let i = 1; i < 30; i += 4) out.push('past ' + past(i, 5));
for (let i = 0; i < 4; i++) out.push('apart ' + apart(i, 5));
for (const v of [1, 1.5, -0, NaN, 'text', null, undefined, true, 10n, { toString() { return 'obj'; } }, [1, 2]]) out.push('other ' + other(v, 3));
let calls = 0, held = null;
for (const q of [{ v: 2.5 }, { v: 'x' }, { get v() { calls++; return 9; } }, { get v() { throw new Error('read'); } }, {}, { v: { valueOf() { return 4; } } }]) { try { out.push('leave ' + leave(q, 1)); } catch (e) { out.push('leave ' + e.message); } }
probe = (v) => { if (v > 10) throw new RangeError('probe ' + v); seen.push(v); };
for (const x of [1, 20]) for (let i = 0; i < 4; i++) { try { out.push('join ' + join(x, i)); } catch (e) { out.push('join ' + e.message); } }
out.push(seen.join(), calls);
const odd = [[1, 2, 3, 4], [5, 6.5, 7, 8], [9, 10, '11', 12], [13, 14, 15, 16]];
out.push(shift(odd).join('|'), mix(odd, 1).join('|'));
Object.defineProperty(Array.prototype, 2, { get() { held = this; return 'proto'; }, set(v) { out.push('setter ' + v); }, configurable: true });   // a hole is no longer nothing
out.push('part ' + part(6, 1), 'apart ' + apart(1, 1));
delete Array.prototype[2];
out.push('held ' + A0(held) + held.length + held.join('/'));   // the accessor kept the array it was read through
out.push('part ' + part(3, 1), 'apart ' + apart(1, 1));
const A = Array; globalThis.Array = function (n) { return A.from({ length: n }, () => 42); };   // the constructor is another one
out.push('part ' + part(2, 1), doubles(3));
globalThis.Array = A;
out.push('part ' + part(2, 1), doubles(3));
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
[ "$(grep -c 'qjs_aot_stack_array_init(ctx, skb_' "$W/u.c")" -ge 6 ] || { echo "FAIL frame array: the arrays are not made in the frame"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL frame array: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 50 ] || { echo "FAIL frame array: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL frame array"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   frame array: $(wc -l < "$W/plain.txt") lines"
