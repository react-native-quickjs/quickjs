#!/bin/bash
#
# for-of-array-end-test.sh -- a compiled for-of over an array takes the elements and ends as the language says, also when the body changes the array.
#
# The loop is stepped in place while the array is plain; at the end the index must be past the elements and past the length.
#
#   tools/aot/for-of-array-end-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/for-of-array-end-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
const out = [];
function sum(a) { let s = 0; for (const x of a) s += x; return s; }
function text(a) { let s = ''; for (const x of a) s += String(x) + ','; return s + s.length; }
function grow(a, n) { let c = 0; for (const x of a) { if (a.length < n) a.push(x + 1); c += x; } return c + ':' + a.length; }
function shrink(a) { let s = ''; for (const x of a) { s += x; a.pop(); } return s + ':' + a.length; }
function cut(a, n) { let s = ''; for (const x of a) { s += x; if (s.length === 2) a.length = n; } return s + ':' + a.length; }
function longer(a, n) { let s = '', c = 0; for (const x of a) { if (c === 0) a.length = n; c++; s += x + ','; } return s + c; }
function hole(a) { let s = '', c = 0; for (const x of a) { if (c === 0) delete a[2]; c++; s += x + ','; } return s + c; }
function pairs(a, b) { let s = 0; for (const x of a) for (const y of b) s += x * y; return s; }
function stop(a, v) { for (const x of a) { if (x === v) return x; } return 'none'; }
function skip(a) { let s = 0; for (const x of a) { if (x & 1) continue; if (x > 6) break; s += x; } return s; }
function late(a) { let k = 0; for (const x of a) { if (x === 3) a.push(100); k += x; } return k; }
function throws(a) { let s = ''; try { for (const x of a) { s += x; if (x === 2) throw new Error('at ' + x); } } catch (e) { s += e.message; } for (const x of a) s += x; return s; }
function same(a) { let s = 0; for (const x of a) for (const y of a) s += x * 10 + y; return s; }
function twice(a) { let last; for (const x of a) last = x; for (const x of a) last += x; return last; }
function odd(a) { a.x = 1; let n = 0; for (const x of a) n += x; return n + a.x; }
function mixed(k) { const a = k === 0 ? [1, 2, 3] : k === 1 ? 'abc' : k === 2 ? new Set([4, 5]) : k === 3 ? new Uint8Array([6, 7]) : k === 4 ? [1.5, 2.5] : k === 5 ? [, 1] : [];
  let s = ''; for (const x of a) s += x + ';'; return s; }
const objs = [{ v: 1 }, { v: 2 }, { v: 3 }];
function fields(a) { let s = 0; for (const o of a) s += o.v; return s; }
function parts(a) { let s = 0; for (const [x, y] of a) s += x * y; return s; }
function round(i) {
  return [sum([1, 2, 3, i]), text([]), text([undefined, null, i, 'q']), grow([1], 6), shrink([1, 2, 3, 4]), cut([1, 2, 3, 4], 2), cut([1, 2, 3, 4], 0),
    longer([1, 2], 4), hole([1, 2, 3, 4]), pairs([1, 2], [3, 4, i]), stop([1, 2, 3], 2), stop([1, 2, 3], 9), skip([2, 3, 4, 7, 6, 8, 2]), late([1, 2, 3]),
    throws([1, 2, 3]), same([1, 2, 3]), twice(['a', 'b']), odd([1, 2]), mixed(i % 7), fields(objs), parts([[1, 2], [3, 4]])].join('|');
}
let h = 0;
for (let i = 0; i < 3000; i++) { const s = round(i % 21); if (i < 21) out.push(s); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; }
out.push(h);
const next = Object.getPrototypeOf([][Symbol.iterator]()), old = next.next;   // the loop's own step is replaced last
out.push(sum([1, 2, 3]));
next.next = function () { const r = old.call(this); if (!r.done) r.value *= 2; return r; };
out.push(sum([1, 2, 3]), pairs([1, 2], [3]));
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
[ "$(grep -c 'if (_st == 2)' "$W/u.c")" -ge 5 ] || { echo "FAIL for-of array end: the loops are not stepped in place"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL for-of array end: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 25 ] || { echo "FAIL for-of array end: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL for-of array end"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   for-of array end: $(wc -l < "$W/plain.txt") lines"
