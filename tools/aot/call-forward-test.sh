#!/bin/bash
#
# call-forward-test.sh -- `f.call(this, ...)` in compiled code with a function the site does not know: the call it forwards to is made
# directly, and gives what the interpreter gives for every kind of callee, receiver and argument list, throws and their stacks included.
#
#   tools/aot/call-forward-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/call-forward-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
class M {
  constructor(n) { this.n = n; this.sum = 0; this.log = null; }
  // the calls under test: a function handed in, called through `call`, from a compiled loop
  each(f) { for (let i = 0; i < this.n; i++) for (let j = 0; j < 2; j++) this.sum = (this.sum * 31 + f.call(this, i, j)) | 0; return this.sum; }
  last(f) { let r; for (let i = 0; i < this.n; i++) r = f.call(this, i, this); return r; }
  none(f) { let r; for (let i = 0; i < this.n; i++) r = f.call(); return r; }
}
const out = [];
let h = 0; const mix = (v) => { h = (h * 31 + v) | 0; };
const fs = [function (i, j) { return i * 3 + j + this.n; }, function (i, j) { return arguments.length + i - j; }, (i, j) => i ^ j,
  function (i, j, k) { return k === undefined ? i + j : -1; }, function (i, j = 5) { return i * j; }, function (...a) { return a.length + a[0]; }];
for (let i = 0; i < 3000; i++) [i].forEach((v) => {
  const m = new M(3 + v % 3);
  mix(m.each(fs[v % 6])); mix(m.last(fs[(v >> 1) % 6]) | 0); mix(m.none(function () { return this === undefined || this === globalThis ? 1 : 2; }));
});
out.push(h);
if (!TRAIN) {
  const show = (r) => r === null || typeof r !== 'object' && typeof r !== 'function' ? typeof r + ' ' + String(r) : r instanceof M ? 'M' + r.n : Object.prototype.toString.call(r);
  const names = (e) => String(e.stack).split('\n').map((l) => (/at (\S+)/.exec(l) || [0, ''])[1]).filter((n) => n).join(' < ');
  const run = (what, f) => { for (const w of ['each', 'last', 'none']) { const m = new M(4); let r; try { r = show(m[w](f)); } catch (e) { r = (e && e.name) + ' ' + (e && e.message) + ' ' + names(e); } out.push(what + ' ' + w + ' ' + r + ' ' + m.sum); } };
  fs.forEach((f, k) => run('plain' + k, f));
  run('strict this', function () { 'use strict'; return typeof this; });
  run('sloppy this', Function('return typeof this'));
  run('throws', function thrower(i) { if (i === 2 || i === undefined) throw new RangeError('at ' + i); return i; });
  run('null', null); run('number', 5); run('object', { call: 3 });
  run('own call', { call(t, i) { return i === undefined ? -7 : i * 100; } });
  const g = function () { return 1; }; g.call = function (t, i) { return 1000 + (i | 0); }; run('replaced call', g);
  run('builtin', Math.max); run('builtin2', String.prototype.charAt); run('bound', function (i, j) { return this.q + (i | 0); }.bind({ q: 9 }));
  run('proxy', new Proxy(function (i) { return i | 0; }, { apply(t, th, a) { return a.length * 10; } }));
  run('class', class K { constructor() { this.a = 1; } }); run('derived', class L extends M {});
  run('generator', function* (i) { yield i; }); run('async', async function (i) { return i; });
  run('call itself', Function.prototype.call); run('apply', Function.prototype.apply);
  run('replaces', function (i) { this && this.n && (this.sum += 5); return i === undefined ? 0 : i; });
  run('changes args', function (i, j) { i = 7; j = 8; arguments[0] = 9; return i + j; });
  // recursion through the site ends as it does in the interpreter: with a RangeError or InternalError, and the program goes on
  const m = new M(1); let depth = 0; const rec = function () { depth++; return m.each(rec); };
  let kind; try { m.each(rec); } catch (e) { kind = e instanceof Error; } out.push('deep ' + kind + ' ' + (depth > 50));
  run('after', fs[0]);
  // a `call` that is replaced on the prototype is the one that runs
  const real = Function.prototype.call; Function.prototype.call = function (t, i) { return 77; };
  const r1 = new M(2).each(fs[0]); Function.prototype.call = real; out.push(r1, new M(2).each(fs[0]));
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
[ "$(wc -l < "$W/plain.txt")" -ge 70 ] || { echo "FAIL call forward: plain"; tail -3 "$W/plain.txt"; exit 1; }
grep -q 'qjs_aot_call_generic(ctx' "$W/t.c" || { echo "FAIL call forward: no site calls through the engine"; exit 1; }
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/t.c" -o "$W/t.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/t.o" $L -o "$W/run-aot" || exit 2
QJS_AOT_GATE_MIN=1000000000 QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
[ "$(sed -n 's/^aot: .* enter=\([0-9]*\) .*/\1/p' "$W/stats.txt")" -ge 1000 ] || { echo "FAIL call forward: compiled code did not run"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL call forward"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   call forward: $(wc -l < "$W/plain.txt") lines"
