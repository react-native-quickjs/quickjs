#!/bin/bash
#
# apply-wrapper-test.sh -- a constructor that forwards its `arguments` to initialisers (`F.init.apply(this, arguments)`) runs without a frame: the slot that keeps `this`
# is the receiver, and a call with fewer arguments than the initialiser declares reaches the compiled initialiser with the missing ones undefined.
#
# The run forwards too few, enough and too many arguments, to initialisers that reassign a missing parameter to a new object, read `arguments`, throw, or are replaced,
# with primitive receivers and accessors on the prototype, all made by code the analysis cannot see. The compiled run must print what the plain run prints.
#
#   tools/aot/apply-wrapper-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/apply-wrapper-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/wrapper.js" <<'JS'
var TRAIN = false;
var N = {};
(function () {
  function Vec() { Vec.Vec.apply(this, arguments); this.constructor === Vec && this.Vec.apply(this, arguments); }
  function Pair() { Pair.Pair.apply(this, arguments); this.constructor === Pair && this.Pair.apply(this, arguments); }
  N.Vec = Vec; N.Pair = Pair;
})();
N.Vec.Vec = function () {};
N.Vec.prototype.Vec = function (a, b) { if (a === undefined) a = 0; if (b === undefined) b = 0; this.x = a; this.y = b; };
N.Pair.Pair = function () {};
N.Pair.prototype.Pair = function (p, q) { if (q === undefined) q = { v: 1 }; if (p === undefined) p = new N.Vec(q.v); this.p = p; this.q = q; };
function work(n) {
  var s = 0;
  for (var i = 0; i < n; i++) {
    var a = new N.Vec(i, 2), b = new N.Vec(), c = new N.Vec(i), d = new N.Pair(), e = new N.Pair(a), f = new N.Pair(b, { v: i });
    s += a.x + a.y + b.x + b.y + c.x + c.y + d.p.x + d.q.v + e.p.x + e.q.v + f.p.y + f.q.v;
  }
  return s;
}
var t = 0, out = [];
for (var r = 0; r < 400; r++) t += work(20);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var show = function (o) { return Object.keys(o).map(function (k) { var v = o[k]; return k + '=' + (v && typeof v === 'object' ? '{' + show(v) + '}' : String(v)); }).join(','); };
/* objects a missing parameter is given stay alive through collections */
var kept = [];
for (var r = 0; r < 3000; r++) { kept.push(new N.Pair()); if (kept.length > 200) kept = kept.slice(150); }
var ks = 0; for (var r = 0; r < kept.length; r++) ks += kept[r].p.x + kept[r].q.v;
out.push('kept ' + kept.length + ' ' + ks);
out.push('counts ' + [show(new N.Vec()), show(new N.Vec(1)), show(new N.Vec(1, 2)), show(new N.Vec(1, 2, 3)), show(new N.Vec(undefined, 'q'))].join(' | '));
/* the wrapper as a plain call: another constructor, a primitive, nothing */
var plain = {}; N.Vec.call(plain, 5, 6); out.push('plain ' + show(plain));
var made = { constructor: N.Vec, Vec: N.Vec.prototype.Vec }; N.Vec.call(made, 5); out.push('made ' + show({ x: made.x, y: made.y }));
var prim = ''; [7, 'str', true, null, undefined].forEach(function (v) { try { prim += String(N.Vec.call(v, 1)) + ';'; } catch (e) { prim += e.name + ';'; } }); out.push('prim ' + prim);
/* a subclass: this.constructor is not the wrapper */
var Sub = function () { N.Vec.apply(this, arguments); this.z = arguments.length; }; Sub.prototype = Object.create(N.Vec.prototype); Sub.prototype.constructor = Sub;
out.push('sub ' + show(new Sub(1, 2)) + ' ' + show(new Sub()));
/* a replaced initialiser that reads its arguments, then one with more parameters, then a builtin */
var old = N.Vec.prototype.Vec;
N.Vec.prototype.Vec = function (a, b) { this.n = arguments.length; this.last = arguments[arguments.length - 1]; this.has = 1 in arguments; };
out.push('args ' + show(new N.Vec()) + ' | ' + show(new N.Vec(4)) + ' | ' + show(new N.Vec(4, 5, 6)) + ' ' + work(3));
N.Vec.prototype.Vec = function (a, b, c, d) { this.x = a; this.y = b; this.s = String(c) + String(d); };
out.push('more ' + show(new N.Vec(1)) + ' | ' + show(new N.Vec(1, 2, 3, 4, 5)));
N.Vec.prototype.Vec = Math.max; out.push('builtin ' + show(new N.Vec(1, 2)));
N.Vec.prototype.Vec = 5; try { new N.Vec(1); } catch (e) { out.push('nofn ' + e.name); }
N.Vec.prototype.Vec = function (a) { if (a === 3) throw new Error('boom' + arguments.length); this.x = a; this.y = 0; };
var th = ''; for (var r = 0; r < 5; r++) { try { th += new N.Vec(r).x; } catch (e) { th += e.message; } } out.push('throw ' + th);
N.Vec.prototype.Vec = old;
/* apply replaced on the initialiser: an own property, then gone */
var calls = 0; old.apply = function (o, a) { calls++; o.x = a.length; o.y = -1; };
out.push('ownapply ' + show(new N.Vec(1, 2, 3)) + ' ' + calls); delete old.apply;
/* accessors on the prototype, read between the two calls */
Object.defineProperty(N.Pair.prototype, 'constructor', { configurable: true, get: function () { calls++; return this.p ? null : N.Pair; } });
out.push('getter ' + show(new N.Pair(1, 2)) + ' ' + calls);
Object.defineProperty(N.Pair.prototype, 'constructor', { configurable: true, get: function () { throw new Error('ctor'); } });
try { new N.Pair(1); } catch (e) { out.push('getthrow ' + e.message); }
Object.defineProperty(N.Pair.prototype, 'constructor', { configurable: true, writable: true, value: N.Pair });
out.push('after ' + work(25));
`);
globalThis.result = out.join('\n');
JS
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "qjs_aot_put_local(realm, vb, [0-9]*, this_obj)" "$p/u.c" || { echo "FAIL $1: the wrapper has a frame"; return 1; }
  grep -q "argv : &ra_" "$p/u.c" || { echo "FAIL $1: short arguments are not filled up"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one wrapper && echo "PASS apply-wrapper-test" || { echo "FAIL apply-wrapper-test"; exit 1; }
