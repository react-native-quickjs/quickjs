#!/bin/bash
#
# region-optional-field-test.sh -- a constructor that stores some fields on some paths only, inside a compiled region.
#
# The object is made with the fields every path stores first, and gains the others by the store's cached transition. The order of the fields, a
# constructor that stops half way, a setter or a read-only field put on a prototype, and the objects afterwards are what the interpreter gives.
#
#   tools/aot/region-optional-field-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-optional-field-test}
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
var Loc = function Loc(a, b) { this.from = a; this.to = b; };
var Tok = function Tok(p) {   // four fields on every path, then two on some
  this.type = p.type; this.value = p.value; this.start = p.start; this.end = p.end;
  if (p.options.loc) this.loc = new Loc(p.start, p.end);
  if (p.options.range) this.range = [p.start, p.end];
};
var Mid = function Mid(p) {   // a field on every path after one on some
  this.a = p.start; if (p.options.loc) this.b = p.value; this.c = p.end; if (p.options.range) this.b = 'again'; this.a = this.a + 1;
};
var Alt = function Alt(p) { if (p.options.loc) { this.x = p.start; this.y = p.end; } else { this.y = p.end; this.x = p.start; } this.z = p.value; };   // two orders
var Pre = function Pre(p) { this.k = p.value; if (p.options.range) this.d = p.start; };
Pre.prototype.d = 'default'; Pre.prototype.get = function () { return this.k + ':' + this.d; };
const OPT = [{ loc: true, range: true }, { loc: false, range: false }, { loc: true, range: false }, { loc: false, range: true }];
function P(i) { this.type = 'T' + (i % 3); this.value = i % 5 ? i : { v: i }; this.start = i; this.end = i + 0.5; this.options = OPT[i & 3]; }
const show = (o) => Object.keys(o).map((k) => k + '=' + (o[k] !== null && typeof o[k] === 'object' ? JSON.stringify(o[k]) : String(o[k]))).join();
const TK = [], MD = [], AL = [], PR = [];
function run(n, ps) { let s = 0; for (let i = 0; i < n; i++) { const p = ps[i % ps.length]; const t = new Tok(p), m = new Mid(p), a = new Alt(p), r = new Pre(p); TK[i & 7] = t; MD[i & 7] = m; AL[i & 7] = a; PR[i & 7] = r; s += t.start + m.c + a.y; } return s; }
const all = () => { for (const l of [TK, MD, AL, PR]) for (const o of l) out.push(show(o)); for (const r of PR) out.push(r.get()); };
const PS = []; for (let i = 0; i < 16; i++) PS.push(new P(i));
for (let i = 0; i < 1500; i++) { mix(run(8, PS)); mix(show(TK[i & 7])); mix(show(MD[i & 7])); mix(show(AL[i & 7])); mix(PR[i & 7].get()); }
out.push(h); all();
if (!TRAIN) {
  const q = (f) => { try { out.push(String(f())); } catch (e) { out.push(e.name + ' ' + e.message); } };
  { const p = new P(4); Object.defineProperty(p, 'end', { get() { throw new Error('end'); } }); q(() => run(3, [p])); }          // stops half way through the fields
  { let n = 0; const p = new P(5); Object.defineProperty(p, 'options', { get() { n++; return OPT[n & 3]; } }); q(() => run(8, [p])); all(); out.push(n); }
  for (const o of TK) { o.extra = 1; delete o.value; } all();                                                                      // the objects are ordinary ones afterwards
  for (const o of MD) { Object.freeze(o); q(() => { 'use strict'; o.b = 9; return show(o); }); }
  { const v = { big: 'x'.repeat(30) }; const p = new P(6); p.value = v; q(() => run(8, [p])); all(); for (const o of TK) o.value = 0; out.push(v.big.length); }
  Object.defineProperty(Tok.prototype, 'loc', { set(v) { out.push('set ' + JSON.stringify(v)); }, configurable: true }); q(() => run(4, PS)); all();   // the store runs a setter from here on
  delete Tok.prototype.loc; Object.defineProperty(Tok.prototype, 'end', { value: 'fixed', writable: false, configurable: true }); q(() => run(4, PS)); all();
  delete Tok.prototype.end; Object.defineProperty(Object.prototype, 'range', { set() { out.push('range'); }, configurable: true }); q(() => run(4, PS)); all(); delete Object.prototype.range;
  Tok = function (p) { this.start = 'other'; }; q(() => run(4, PS)); all();
}
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
make_unit() { "$gen" --out "$W/$1.c" --layout-header "$W/$1-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }; }
make_unit u
adds=$(grep -c 'qjs_aot_define_add_c(ctx' "$W/u.c")
[ "$adds" -ge 3 ] || { echo "FAIL optional field: $adds cached stores"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
[ "$(sed -n 's/^aot: .* enter=\([0-9]*\) .*/\1/p' "$W/stats.txt")" -ge 1000 ] || { echo "FAIL optional field: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 250 ] || { echo "FAIL optional field: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL optional field"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   optional field: $(wc -l < "$W/plain.txt") lines, $adds cached stores"
