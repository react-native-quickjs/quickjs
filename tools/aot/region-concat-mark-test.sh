#!/bin/bash
#
# region-concat-mark-test.sh -- a loop of a compiled region in which only a string concatenation makes references.
#
# The back edge lets go of what the loop made and no longer holds. What the region held before the loop stays.
#
#   tools/aot/region-concat-mark-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-concat-mark-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const out = [];
// strings made before the loop are used after it; in the loop only the concatenation makes references
class Lines {
  constructor(bar) { this.bar = bar; this.n = 0; }
  // the loop of a method that is expanded in its caller: its concatenation is the first thing in the method that makes a reference
  join(a, b, m) { let r = a; for (let i = 0; i < m; i++) r = r + b; return r; }
  flip(t) { let r = ''; for (let i = 0; i < t.length; i++) r = r + String.fromCharCode(t.charCodeAt(i) ^ 1); return r; }
  same(t, m) { let s = t; for (let i = 0; i < m; i++) s = s + String.fromCharCode(97 + (i * 7 + t.length) % 25); const d = this.flip(s), e = this.flip(d); return s.length + this.bar + (e === s) + this.bar + (d === s) + this.bar + s.slice(0, 20); }
  fill(a) { const c = []; for (let i = 0; i < 40; i++) c.push(a + i + '-' + i, [i], { i }); return c.length; }   // new strings, in what the loop let go
  one(a, b, m) { this.n = (this.n + m) & 0xffff; const head = a + b, tail = b + a, r = this.join(b, a, m), k = this.fill(a); return head + this.bar + r.length + this.bar + tail + k; }
  two(a, b, m) { const head = a + b, r = this.join(b, a, m), k = this.fill(b), q = this.join(head, b, m); return head + this.bar + r.length + this.bar + q.length + this.bar + (r === q) + this.bar + head; }
  nest(a, b, m) { let all = a + b, n = 0; for (let k = 0; k < 3; k++) { const keep = all + k, r = this.join(a, b, m); n += this.fill(a); all = keep + r.length; n += keep.length; } return all + n; }
}
const L = new Lines('|'), one = (a, b, m) => L.one(a, b, m), two = (a, b, m) => L.two(a, b, m), nest = (a, b, m) => L.nest(a, b, m);
let h = 0;
const mix = (v) => { for (let k = 0; k < v.length; k++) h = (h * 31 + v.charCodeAt(k)) | 0; };
for (let i = 0; i < 400; i++) { mix(one('first ' + i, 'second ' + i, 300)); mix(two('third ' + i, 'fourth ' + i, 300)); mix(nest('fifth ' + i, 'sixth ' + i, 200)); mix(L.same('t' + i, 300)); }
out.push(h, L.n);
for (const m of [0, 1, 63, 64, 65, 66, 67, 130, 131, 500]) out.push(one('a' + m, 'b' + m, m), two('c' + m, 'd' + m, m), nest('e' + m, 'f' + m, m));
for (let i = 0; i < 12; i++) out.push(one('long ' + i, 'y', 7000), two('long ' + i, 'z', 7000), nest('long ' + i, 'w', 7000), L.same('long ' + i, 8192));   // the loop is interrupted
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_REGION_WHY=1 "$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# every mark a back edge uses is set at the loop's entry
awk '/^E_TEXT static JSValue aot_f_/ { split("", set) }
  { t = $0; while (match(t, /rgmk_\[[0-9]+\] = rgon_/)) { split(substr(t, RSTART, RLENGTH), a, " "); set[a[1]] = 1; t = substr(t, RSTART + RLENGTH) } }
  match($0, /rgon_ - rgmk_\[[0-9]+\]/) { m = substr($0, RSTART + 8, RLENGTH - 8); n++; if (!(m in set)) bad++ }
  END { print n + 0, bad + 0 }' "$W/u.c" > "$W/marks.txt"
read -r uses unset_ < "$W/marks.txt"
[ "$uses" -ge 4 ] || { echo "FAIL concat mark: a function is not compiled as a region"; exit 1; }
[ "$unset_" -eq 0 ] || { echo "FAIL concat mark: $unset_ of $uses loops have no mark"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*bound=[1-9]' "$W/stats.txt" && ! grep -q 'initialised=0' "$W/stats.txt" || { echo "FAIL concat mark: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 32 ] || { echo "FAIL concat mark: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL concat mark"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   concat mark: $(wc -l < "$W/plain.txt") lines"
