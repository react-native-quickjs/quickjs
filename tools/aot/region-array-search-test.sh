#!/bin/bash
#
# region-array-search-test.sh -- `list.indexOf(v)` inside a compiled region.
#
# A plain array is searched in place. A list of any other kind, a method that was replaced, and every kind of value give what the interpreter gives.
#
#   tools/aot/region-array-search-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-array-search-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const out = [];
let h = 0; const mix = (v) => { h = (h * 31 + v) | 0; };
const makeSet = (words) => { const list = words.split(' '); return (w) => list.indexOf(w) >= 0; };   // a captured word list, as parsers build their keyword tests
const isWord = makeSet('break case catch continue debugger default');
function Src(l) { this.l = l; this.i = 0; }
Src.prototype = { more() { return this.i < this.l.length; }, next() { return this.l[this.i++]; } };
function count(l) { let s = 0; for (const c = new Src(l); c.more();) { const w = c.next(); s = (s * 3 + (isWord(w) ? 1 : 2)) | 0; } return s; }
const at = (l, v) => l.indexOf(v);
function find(l, vs) { let s = 0; for (let i = 0; i < vs.length; i++) s = s * 7 + at(l, vs[i]) + 1; return s; }
const WORDS = []; for (let i = 0; i < 12; i++) WORDS.push(['break', 'ca' + 'se', 'none', 'default', 'cat', ''][i % 6]);
const O1 = { a: 1 }, O2 = [2], MIX = [1, 2.5, 'x', O1, O2, null, undefined, true, -0];
const VALS = [2.5, 'x', O2, null, undefined, false, 0, 1, {}, 'xx'];
function step(l) { try { mix(count(l)); mix(find(MIX, VALS)); } catch (e) { out.push(e.name); } }
for (let i = 0; i < 1500; i++) [WORDS].forEach(step);   // a function with a full frame: the unit counts its entries
out.push(h);
if (!TRAIN) {
  const q = (f) => { try { out.push(String(f())); } catch (e) { out.push(e.name + ' ' + e.message); } };
  const all = () => { q(() => count(WORDS)); q(() => find(MIX, VALS)); };
  let rope = 'de'; for (const p of ['fa', 'ult']) rope += p;
  q(() => count([rope, 'xbreakx'.slice(1, 6), 'c\u0430se', 'case\u0430'.slice(0, 4)])); q(() => find(MIX, [NaN, 1n, Symbol.iterator, rope]));
  for (const l of [[], [NaN], [1, , 3], [undefined], [1n, 2n]]) q(() => find(l, [undefined, NaN, 3, 1n, 2n]));
  { const l = [1, 2, 3]; l.tag = 1; q(() => find(l, [3])); l.indexOf = () => 40; q(() => find(l, [3])); }              // a property of the array itself, then a method of its own
  { const l = [1, 2, 3]; Object.setPrototypeOf(l, { __proto__: Array.prototype, indexOf() { return 41; } }); q(() => find(l, [3])); }
  q(() => find('axb', ['x', 'b', 'zz'])); q(() => find({ indexOf: (v) => v + 1 }, [5])); q(() => find(new Uint8Array([4, 5]), [5]));
  q(() => find(new Proxy([7, 8], {}), [8])); q(() => find(null, [1])); q(() => find({}, [1]));
  { const l = [1, , 3]; Array.prototype[1] = 9; q(() => find(l, [9])); delete Array.prototype[1]; q(() => find(l, [9])); }
  const own = Array.prototype.indexOf; let n = 0;
  Array.prototype.indexOf = function (v) { n++; return own.call(this, v) + 100; }; all(); out.push(n);                       // the method is replaced
  delete Array.prototype.indexOf; all(); Object.defineProperty(Array.prototype, 'indexOf', { get() { n++; return own; }, configurable: true }); all(); out.push(n);
  Object.defineProperty(Array.prototype, 'indexOf', { value: own, writable: true, configurable: true }); all();
  Array.prototype.indexOf = Array.prototype.lastIndexOf; q(() => find([1, 2, 1], [1])); Array.prototype.indexOf = own; all();
}
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
make_unit() { "$gen" --out "$W/$1.c" --layout-header "$W/$1-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }; }
make_unit u
finds=$(grep -c 'q2_array_indexof_m(ctx, r' "$W/u.c")
[ "$finds" -ge 2 ] || { echo "FAIL array search: $finds searches in regions"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
[ "$(sed -n 's/^aot: .* enter=\([0-9]*\) .*/\1/p' "$W/stats.txt")" -ge 1000 ] || { echo "FAIL array search: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 25 ] || { echo "FAIL array search: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL array search"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   array search: $(wc -l < "$W/plain.txt") lines, $finds searches in regions"
