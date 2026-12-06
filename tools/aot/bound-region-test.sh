#!/bin/bash
#
# bound-region-test.sh -- `f.bind(thisArg, args)` whose result is only called, inside a compiled function (the bound function is not made; the calls expand f).
# The program that is run then changes what the region assumed (Function.prototype.bind replaced, the function's length or name redefined, the global rebound, an escaped bound function called
# from outside with more arguments) and the compiled run must print what the plain run prints.
#
#   tools/aot/bound-region-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/bound-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/base.js" <<'JS'
function target(f, q, a) { q.pending = a; f.lanes = (f.lanes + a) | 0; return f.lanes; }
var hook = function (i) { };
function loop(n) {
  var f = { lanes: 3 }, q = { pending: 0 }, i, h = 0, d;
  for (i = 0; i < n; i++) {
    d = target.bind(null, f, q);
    hook(i);
    h = (h * 31 + d(i & 7)) | 0;
  }
  return (h + q.pending) | 0;
}
function keep(f, q) { return target.bind(null, f, q); }
var out = [], t = 0, i;
for (i = 0; i < 60; i++) t = (t + loop(3000)) | 0;
var kept = keep({ lanes: 1 }, { pending: 0 });
out.push('train ' + t + ' ' + kept(2) + ' ' + kept(3, 4));
JS
cat > "$W/mut.js" <<'JS'
function tr(f) { try { return f(); } catch (e) { return e.constructor.name + ':' + e.message; } }
out.push(loop(50));
var origBind = Function.prototype.bind, nbind = 0;
hook = function (i) { if (i === 5) Function.prototype.bind = function () { nbind++; return origBind.apply(this, arguments); }; };
out.push(loop(50) + ' ' + nbind);
Function.prototype.bind = origBind; hook = function (i) { };
out.push(loop(50));
hook = function (i) { if (i === 7) Object.defineProperty(target, 'length', { value: 9 }); };
out.push(loop(50));
hook = function (i) { if (i === 7) Object.defineProperty(target, 'name', { get: function () { out.push('name read'); return 'zz'; } }); };
out.push(tr(function () { return loop(50); }));
hook = function (i) { };
var oldTarget = target;
target = function (f, q, a) { q.pending = a + 1; return (f.lanes += 2 * a) | 0; };
out.push(loop(50));
target = oldTarget;
hook = function (i) { if (i === 3) target = function (f, q, a) { return a * 1000; }; };
out.push(loop(50));
target = oldTarget; hook = function (i) { };
out.push(tr(function () { var k = keep(null, { pending: 0 }); return k(1); }));
var kk = keep({ lanes: 5 }, { pending: 0 });
out.push(kk(1) + ' ' + kk(2, 3) + ' ' + kk.name + ' ' + kk.length);
JS
cat > "$W/end.js" <<'JS'
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
JS
cat "$W/base.js" "$W/end.js" > "$W/train.js"
cat "$W/base.js" "$W/mut.js" "$W/end.js" > "$W/p.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if [ "$(grep -c 'rg_init_' "$W/u.c")" = 0 ]; then echo "FAIL no region was generated"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   a bound function that is only called, in a region: result $(cat "$W/plain.txt")"
else
  echo "FAIL a bound function that is only called, in a region"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
