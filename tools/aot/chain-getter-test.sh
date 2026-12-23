#!/bin/bash
#
# chain-getter-test.sh -- a chained read (`a.b.c`) whose links are getters that return a field, and a method that calls a private method and constructs.
#
# The getter's field is read without a call while the receiver's shape and the prototypes stay as they were. A getter that is replaced, hidden,
# computes or throws, and a receiver of any other kind, give what the interpreter gives.
#
#   tools/aot/chain-getter-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/chain-getter-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const out = [];
class Mat { #gloss; #refl; constructor(g, r) { this.#gloss = g; this.#refl = r; } get gloss() { return this.#gloss; } get refl() { return this.#refl; } get twice() { return this.#gloss * 2; } }
class Shape { #mat; #pos; constructor(m, p) { this.#mat = m; this.#pos = p; } get mat() { return this.#mat; } get pos() { return this.#pos; } }
class Ball extends Shape { #r; constructor(m, p, r) { super(m, p); this.#r = r; } get r() { return this.#r; } }
class Plane extends Shape { #d; constructor(m, p, d) { super(m, p); this.#d = d; } get d() { return this.#d; } }
class Plain { constructor(m) { this._mat = m; } get mat() { return this._mat; } }
class Vec {   // a method that calls a private method and constructs, called where its result is used at once
  #x; #y;
  constructor(x, y) { this.#x = x; this.#y = y; }
  #len() { return Math.sqrt(this.#x * this.#x + this.#y * this.#y); }
  norm() { const m = this.#len(); return new Vec(this.#x / m, this.#y / m); }
  static sub(a, b) { return new Vec(a.#x - b.#x, a.#y - b.#y); }
  dot(o) { return this.#x * o.#x + this.#y * o.#y; }
}
const m1 = new Mat(5, 0.5), m2 = new Mat(7, 0.25);
const S = [new Ball(m1, new Vec(1, 2), 3), new Plane(m2, new Vec(4, 6), 9)], P = [new Plain(m1), new Plain(m2)];
function gloss(i) { return i.shape.mat.gloss; }          // a field, then two getters
function refl(s) { return s.mat.refl + s.mat.gloss; }    // two chained reads off one receiver
function twice(s) { return s.mat.twice; }                // a getter that computes
function plain(p) { return p.mat.gloss + p._mat.refl; }
function lit(i, l) { const v = Vec.sub(l, i.shape.pos).norm(); return v.dot(i.shape.pos) + i.shape.mat.gloss; }
const { Ent, Cur, ML } = (function () {
  function Ent(k, v) { this._k = k; this._v = v; this._next = null; }
  Ent.prototype = { get gkey() { return this._k; }, get gval() { return this._v; } };
  function Cur(l) { this.l = l; this.i = 0; this.now = null; this.then = null; }
  Cur.prototype = {
    has: function () { if (this.then) return true; if (this.i < this.l.length) { this.then = this.l[this.i++]; return true; } return false; },
    go: function () { this.now = this.then; this.then = null; },
    next: function () { this.go(); return this.now; }
  };
  const ML = new Array(9); for (let i = 0; i < 9; i++) ML[i] = new Ent(i % 4 ? i : i + 0.5, i * 3);
  return { Ent, Cur, ML };
})();
function walk(l) { let s = 0; for (const c = new Cur(l); c.has();) { const e = c.next(); s += e.gkey; s += e.gval; } return s; }   // a getter on what a call returned, in a loop
let h = 0; const mix = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
const L = new Vec(10, 20), I = S.map((shape) => ({ shape }));
for (let i = 0; i < 6000; i++) { const k = i & 1; mix(gloss(I[k])); mix(refl(S[k])); mix(twice(S[k])); mix(plain(P[k])); mix(lit(I[k], L)); if (i % 3 === 0) mix(walk(ML)); }
out.push(h);
if (!TRAIN) {
  const all = (s) => { for (const f of [() => gloss({ shape: s }), () => refl(s), () => twice(s), () => plain(s), () => lit({ shape: s }, L)]) { let r; try { r = String(f()); } catch (e) { r = e.name; } out.push(r); } };
  for (const s of [...S, ...P]) all(s);
  for (const s of [null, undefined, 1, 'text', {}, { mat: null }, { mat: {} }, { mat: m1, _mat: m2 }, Object.create(S[0]), new Proxy({ mat: m2 }, {})]) all(s);
  { const o = new Plain(m1); Object.defineProperty(o, 'mat', { value: m2 }); all(o); }                 // an own property hides the getter
  { const o = new Plain(m1); Object.defineProperty(o, 'mat', { get() { return m2; } }); all(o); }      // an own getter
  { const o = new Plain(m1); all(o); o._mat = m2; all(o); o._mat = { gloss: 1, refl: 2 }; all(o); delete o._mat; all(o); }   // the field behind the getter changes
  Object.defineProperty(Plain.prototype, 'mat', { get() { return m2; }, configurable: true }); all(P[0]); all(P[1]);          // another getter of the name
  Object.defineProperty(Mat.prototype, 'gloss', { get() { out.push('ran'); return 100; }, configurable: true }); for (const s of S) all(s);   // one that has an effect
  Object.defineProperty(Shape.prototype, 'mat', { get() { throw new RangeError('mat'); }, configurable: true }); for (const s of S) all(s);
  Object.defineProperty(Shape.prototype, 'mat', { value: m1, configurable: true }); for (const s of S) all(s);
  { const KEY = 'gk' + 'ey', VAL = 'gv' + 'al', e1 = ML[1];
    const g = Object.getOwnPropertyDescriptor(Ent.prototype, KEY), nx = Cur.prototype.next; let n = 0;   // the getter is replaced while the loop runs
    Cur.prototype.next = function () { if (++n === 5) Object.defineProperty(Ent.prototype, KEY, { get() { return 1000; }, configurable: true }); return nx.call(this); };
    out.push(walk(ML)); Object.defineProperty(Ent.prototype, KEY, g); out.push(walk(ML)); Cur.prototype.next = nx; out.push(walk(ML));
    for (const l of [[{ [KEY]: 1, [VAL]: 2 }], [e1, { [KEY]: 3, [VAL]: 4 }], [Object.create(e1)], [e1, null], [e1, 5], [new Proxy(e1, {})], [new Ent('text', {}), new Ent(null, 1n)]]) { let r; try { r = String(walk(l)); } catch (e) { r = e.name; } out.push(r); } }
  delete Shape.prototype.mat; for (const s of S) all(s);
  Object.setPrototypeOf(Ball.prototype, { get mat() { return m2; }, get pos() { return new Vec(3, 4); } }); for (const s of S) all(s);
}
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
make_unit() { "$gen" --report "$W/$1.report" --out "$W/$1.c" --layout-header "$W/$1-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
[ "$(wc -l < "$W/plain.txt")" -ge 120 ] || { echo "FAIL chain getter: plain"; tail -3 "$W/plain.txt"; exit 1; }
# with regions and without: the chained read of the ordinary compiled body is what the second one tests
for v in on off; do
  if [ $v = off ]; then QJS_AOT_REGION=0 make_unit u; else make_unit u; fi
  reads=$(grep -c 'q2_getter_read(ctx' "$W/u.c")
  [ $v = off ] || [ "$(grep -c 'if (.*q2_getter_read(ctx, r[0-9]*_v[0-9]*, nat_' "$W/u.c")" -ge 2 ] || { echo "FAIL chain getter: no getter read in a region"; exit 1; }
  [ $v = on ] || [ "$reads" -ge 6 ] || { echo "FAIL chain getter: $reads getter reads"; exit 1; }
  clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
  QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
  [ "$(sed -n 's/^aot: .* enter=\([0-9]*\) .*/\1/p' "$W/stats.txt")" -ge 5000 ] || { echo "FAIL chain getter: compiled code did not run"; exit 1; }
  cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL chain getter (regions $v)"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
done
echo "ok   chain getter: $(wc -l < "$W/plain.txt") lines, $reads getter reads"
