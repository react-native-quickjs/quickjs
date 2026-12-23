#!/bin/bash
#
# slot-receiver-test.sh -- a field read of an object that a captured variable or an argument of a generator holds (`state.x`).
#
# The object stays in the frame, so the read tests its shape where it is read. An object of another shape, no object, a variable that a closure
# or a resume changed, and a field that became something else give what the interpreter gives.
#
#   tools/aot/slot-receiver-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/slot-receiver-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const out = [];
let h = 0; const mix = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
class State { constructor(n) { this.next = 0; this.last = n; this.name = 'st'; this.rate = 1.5; this.on = true; this.seen = null; } check(ok, text) { if (!ok) throw new RangeError(text); } step() { return 3; } }
class Prog { constructor(n) { this.map = new Map(); for (let i = 0; i < n; i += 4) this.map.set(i, { id: i, w: i * 0.5 }); } }
Prog.prototype.run = function* run(state) {          // an argument of a generator, read in a loop and across its yields
  let end = state.last, sum = 0;
  while (state.next != null) {
    state.check(state.next <= end, 'past the end');
    const it = this.map.get(state.next++);
    if (it == null) { if (state.next > end) return sum + state.name; continue; }
    state.seen = it;
    sum += it.w * state.rate + (state.on ? 1 : 0) + state.step();
    const back = yield it.id;
    if (back) state = back;
  }
  return sum;
};
function captured(p, q) {                            // a captured argument and a captured variable, changed by the closures between the reads
  let cur = q, n = 0;
  const swap = (o) => { const was = cur; cur = o; return was; }, arg = (o) => { p = o; };
  for (let i = 0; i < 3; i++) { n += p.next + cur.last; if (p.on) { swap(p); arg(q); } n += p.last * 2 + cur.rate + p.name.length; }
  return n;
}
function drain(p, s, back) { const g = p.run(s); let t = '', r; while (!(r = g.next(back)).done) { t += r.value + ','; if (t.length > 200) break; } return t + r.value; }
const P = new Prog(24);
const rows = (i) => { mix(drain(P, new State(21 + i % 3))); mix(captured(new State(i & 7), new State(i & 3))); };
for (let i = 0; i < 1500; i++) [i].forEach(rows);     // entered from a builtin, which the unit's entry count sees
out.push(h);
if (!TRAIN) {
  const q = (f) => { try { out.push(String(f())); } catch (e) { out.push(e.name + ' ' + e.message); } };
  const both = (mk) => { q(() => drain(P, mk())); q(() => captured(mk(), new State(2))); q(() => captured(new State(2), mk())); q(() => captured(mk(), mk())); };
  for (const v of [null, undefined, 1, 2.5, 'text', true, 5n, Symbol.iterator, () => 1, [1, 2]]) both(() => v);
  both(() => ({}));
  both(() => ({ next: 1, last: 9, name: 'lit', rate: 2, on: false, check() {}, step() { return 1; } }));               // the same names in another layout
  both(() => ({ rate: 2, on: true, name: 'mix', last: 9, next: 0, check() {}, step() { return 7; }, seen: 0 }));
  both(() => { const s = new State(12); s.more = 1; return s; });
  both(() => { const s = new State(12); delete s.name; return s; });
  both(() => { const s = new State(12); s.next = 2.5; return s; });
  both(() => { const s = new State(12); s.last = '9'; s.rate = '2'; return s; });
  both(() => { const s = new State(12); s.rate = 7; s.on = 0; s.name = [1, 2, 3]; return s; });
  both(() => Object.create(new State(8)));                                                                              // every field is inherited
  both(() => Object.freeze(new State(8)));
  both(() => { const s = new State(8); Object.defineProperty(s, 'last', { get() { out.push('get'); return 9; } }); return s; });
  both(() => { const s = new State(8); let n = 0; Object.defineProperty(s, 'next', { get() { return n; }, set(v) { n = v * 2; } }); return s; });
  both(() => { const s = new State(8); Object.defineProperty(s, 'on', { get() { throw new TypeError('on'); } }); return s; });
  both(() => new Proxy(new State(8), { get(t, k) { if (k !== 'check') out.push(String(k)); return t[k]; } }));
  q(() => drain(P, new State(20), new State(9)));                                                                       // the resume gives the argument another object
  q(() => drain(P, new State(20), { next: 4, last: 8, name: 'other', rate: 1, on: 1, check() {}, step() { return 0; } }));
  q(() => drain(P, new State(20), 7));
  { const s = new State(20), g = P.run(s); q(() => g.next().value); s.extra = 1; q(() => g.next().value); delete s.rate; q(() => g.next().value); s.next = null; q(() => JSON.stringify(g.next())); }
  { const s = new State(20), g = P.run(s); g.next(); Object.setPrototypeOf(s, { check() { out.push('checked'); }, step() { return 50; } }); q(() => g.next().value); s.next = 21; q(() => JSON.stringify(g.next())); }
  State.prototype.step = function () { this.rate = 'r'; return 1; }; both(() => new State(12));                         // a call changes the fields read after it
  State.prototype.check = function () { if (this.next === 8) this.last = null; }; both(() => new State(12));
  Object.defineProperty(State.prototype, 'step', { get() { return () => 2; } }); both(() => new State(12));
}
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --report "$W/t.report" --out "$W/t.c" --layout-header "$W/t-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; tail -3 "$W/gen.log"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
[ "$(wc -l < "$W/plain.txt")" -ge 150 ] || { echo "FAIL slot receiver: plain"; tail -3 "$W/plain.txt"; exit 1; }
for b in arg var; do   # both kinds of slot are read by the test of a shape
  [ "$(grep -c "_f = \*q2_slotp(q2_${b}_buf(f)" "$W/t.c")" -ge 2 ] || { echo "FAIL slot receiver: no $b slot is read by its shape"; exit 1; }
done
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/t.c" -o "$W/t.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/t.o" $L -o "$W/run-aot" || exit 2
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
[ "$(sed -n 's/^aot: .* enter=\([0-9]*\) .*/\1/p' "$W/stats.txt")" -ge 3000 ] || { echo "FAIL slot receiver: compiled code did not run"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL slot receiver"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   slot receiver: $(wc -l < "$W/plain.txt") lines"
