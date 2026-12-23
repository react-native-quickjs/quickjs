#!/bin/bash
#
# filled-object-test.sh -- the fields of an object that a compiled region constructs are stored without reference counting where they hold
# only numbers, and its class's claims about them are checked by one word.
#
# The program breaks what the fields held at first: integers become fractions, an object field becomes a number, number fields get
# objects and strings after the construct, and one class body makes several classes with their own initialisers.
#
#   tools/aot/filled-object-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/filled-object-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
class V { x = 0; y = 0; z = 0; constructor(x, y, z) { this.x = x; this.y = y; this.z = z; } dot(o) { return this.x * o.x + this.y * o.y + this.z * o.z; }
  static sub(a, b) { return new V(a.x - b.x, a.y - b.y, a.z - b.z); } static scale(a, k) { return new V(a.x * k, a.y * k, a.z * k); } }
class Count { n = 1; step = 2; own = null; constructor(n, step) { this.n = n; this.step = step; } }   // integers until late, then fractions
class Slot { val = 0; next = null; constructor(val, next) { this.val = val; this.next = next; } }     // `next` is a Slot until late, then a number
class Nine { a = 0; b = 0; c = 0; d = 0; e = 0; f = 0; g = 0; h = 0; i = null; constructor(k, o) { this.a = k; this.b = k + 1; this.c = k * 0.5; this.h = k - 1; this.i = o; } }
function make(tag, base) {   // one class body, more than one class: each has its own initialiser and its own captured values
  return class Made { tag = tag; w = base; sum = 0; constructor(k) { this.w = base + k; this.sum = this.w * 2; } get() { return this.tag + this.sum; } };
}
const A = make('a', 1), B = make('b', 1000), C = make('c', 0.5);
class Run {
  constructor() { this.t = 0; }
  vec(p, q, k) { const d = V.sub(p, q), e = V.scale(d, k), f = new V(e.x, d.y, k); return d.dot(e) + f.dot(d); }
  count(i, late) { const c = new Count(i, late ? i + 0.25 : 3); return c; }
  slot(i, prev, late) { const s = new Slot(i, late ? i * 1.5 : prev); return s; }
  nine(i, o) { const n = new Nine(i, o); return n; }
  made(K, i) { const m = new K(i); return m; }
  pair(i) { const a = new A(i), b = new B(i), c = new C(i); return a.sum + b.sum - c.w; }
}
const r = new Run(), out = [], keep = [];
let h = 0, sum = 0, prev = null;
const add = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
const text = (o) => o === null || typeof o !== 'object' ? String(o) : o.constructor.name + '{' + Object.keys(o).map((k) => k + ':' + (o[k] !== null && typeof o[k] === 'object' ? '#' + Object.keys(o[k]).length : o[k])).join() + '}';
const N = 40000;
for (let i = 0; i < N; i++) {
  const late = i > N - 900 && i % 3 === 0;
  sum += r.vec(new V(i % 13, i / 7, 1), new V(0.5, i % 5, -i), (i % 9) / 4);
  const c = r.count(i, late), s = r.slot(i, prev, late), n = r.nine(i, s), m = r.made(i % 3 === 0 ? A : i % 3 === 1 ? B : C, i);
  sum += c.n + c.step + r.pair(i) + n.c + n.h + (typeof s.next === 'number' ? s.next : 0);
  prev = i % 40 === 0 ? null : s;
  if (i % 211 === 0 || (late && i % 30 === 0)) { add(text(c)); add(text(s)); add(text(n)); add(text(m) + m.get()); }
  if (i % 4001 === 0) { c.n = { was: i }; n.a = 'text ' + i; n.h = [i]; m.sum = new V(i, 1, 2); c.own = m; keep.push(c, n, m); }   // number fields that hold references later
  if (i % 9001 === 0) keep.push(r.count(i, true), r.slot(i, 7, false), r.nine('s' + i, i), r.made(A, 'k' + i));
}
out.push(h, sum.toFixed(4), keep.length);
for (const k of keep) out.push(text(k));
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q 'numbers only until' "$W/u.c" && grep -q 'q2_claims_ask(rgc_s_' "$W/u.c" || { echo "FAIL filled object: no number-only store or no claim word"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL filled object: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 50 ] || { echo "FAIL filled object: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL filled object"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
for n in 1 2 3; do
  QJS_Y_NCH=$n QJS_Y_CHECK=1 "$W/run-aot" "$W/t.bc" > "$W/aot-$n.txt" 2> "$W/check-$n.txt"
  cmp -s "$W/plain.txt" "$W/aot-$n.txt" || { echo "FAIL filled object: a nursery of $n chunks"; diff "$W/plain.txt" "$W/aot-$n.txt" | head; exit 1; }
  grep -q Y_CHECK "$W/check-$n.txt" && { echo "FAIL filled object: a cell with references is no root"; exit 1; }
done
echo "ok   filled object: $(wc -l < "$W/plain.txt") lines"
