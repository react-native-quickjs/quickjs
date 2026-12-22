#!/bin/bash
#
# setter-store-test.sh -- a store that runs a prototype's setter enters the setter directly, through a cache by receiver shape.
#
# After the training shapes the setter is replaced, removed, turned into a data property, shadowed by an own property, redefined by itself while it runs, made to throw,
# and given receivers of many shapes, by code the analysis cannot see. The compiled run must print what the plain run prints.
#
#   tools/aot/setter-store-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/setter-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/setter.js" <<'JS'
var TRAIN = false;
function Id() { this._key = 0; this.f = {}; this.log = 0; }
Object.defineProperty(Id.prototype, 'key', { configurable: true, get: function () { return this._key; },
  set: function (v) { if (v === undefined) v = 0; this._key = v; this.f.lo = v & 255; this.f.hi = (v >> 8) & 255; } });
function Sub() { Id.call(this); this.extra = 1; }
Sub.prototype = Object.create(Id.prototype);
function put(a, n, k) { var s = 0; for (var i = 0; i < n; i++) { var o = a[i % a.length]; o.key = i * k; s += o._key; } return s; }
function putv(o, v, n) { 'use strict'; for (var i = 0; i < n; i++) o.key = v; return o; }
var ids = [new Id(), new Id(), new Sub()], t = 0, out = [];
for (var r = 0; r < 400; r++) { t += put(ids, 30, 3); putv(ids[r % 3], r, 20); }
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var P = Id.prototype, D = Object.defineProperty, get = function () { return this._key; };
var attempt = function (g) { try { return String(g()); } catch (e) { return e.name + ':' + (e instanceof TypeError ? '' : e.message); } };
var show = function (o) { return Object.keys(o).map(function (k) { var v = o[k]; return k + '=' + (v && typeof v === 'object' ? '{' + Object.keys(v) + '}' : String(v)); }).join(','); };
out.push('before ' + put(ids, 9, 300) + ' ' + show(ids[0]));
/* values the setter keeps, through collections */
var keep = new Id(); D(P, 'key', { set: function (v) { this._key = v; this.log++; } });
for (var i = 0; i < 4000; i++) { putv(keep, { n: i, s: 'x' + i }, 1); if (i % 1000 === 0) out.push('kept ' + keep._key.n + keep._key.s); }
/* only the setter replaced, many times over */
var mk = function (q) { return function (v) { this._key = v + q; }; };
for (var q = 0; q < 40; q++) { D(P, 'key', { set: mk(q) }); if (q % 8 === 0) out.push('set' + q + ' ' + put(ids, 6, 1)); }
/* a setter that replaces itself while it runs */
D(P, 'key', { set: function (v) { D(P, 'key', { set: function (w) { this._key = -w; } }); this._key = v; } });
out.push('self ' + put(ids, 6, 1));
/* a setter that gives the receiver an own property of the name */
D(P, 'key', { set: function (v) { D(this, 'key', { value: v, writable: true, configurable: true, enumerable: true }); this._key = 'own'; } });
var w = new Id(); putv(w, 7, 3); out.push('shadow ' + show(w));
/* a throwing setter */
D(P, 'key', { set: function (v) { if (v > 2) throw new Error('v' + v); this._key = v; } });
out.push('throw ' + attempt(function () { return put([new Id()], 9, 1); }) + ' ' + attempt(function () { return putv(new Id(), 5, 2); }));
/* no setter: silent in sloppy code, an error in strict code */
D(P, 'key', { set: undefined }); out.push('none ' + put([new Id()], 5, 1) + ' ' + attempt(function () { return putv(new Id(), 1, 1); }));
/* no getter */
D(P, 'key', { get: undefined, set: mk(100) }); out.push('noget ' + put([new Id()], 5, 1) + ' ' + putv(new Id(), 1, 1)._key);
/* a builtin, a bound function, a proxy of a function */
var arr = []; D(P, 'key', { get: get, set: arr.push.bind(arr) }); putv(new Id(), 4, 3); out.push('bound ' + arr);
D(P, 'key', { set: new Proxy(mk(9), {}) }); out.push('proxied ' + putv(new Id(), 1, 2)._key);
D(P, 'key', { set: Array.prototype.push }); var al = new Id(); al.length = 0; putv(al, 'e', 2); out.push('builtin ' + show(al));
/* data property, read-only, then gone, then back */
D(P, 'key', { value: 1, writable: true, configurable: true }); out.push('data ' + show(putv(new Id(), 6, 2)));
D(P, 'key', { value: 1, writable: false, configurable: true }); out.push('fixed ' + put([new Id()], 3, 1) + ' ' + attempt(function () { return putv(new Id(), 6, 1); }));
delete P.key; out.push('gone ' + show(putv(new Id(), 8, 2)));
D(P, 'key', { configurable: true, get: get, set: mk(1000) }); out.push('back ' + put([new Id(), new Sub()], 6, 1));
/* the setter nearer on the chain, and the chain changed */
D(Sub.prototype, 'key', { configurable: true, get: get, set: mk(-5) }); out.push('near ' + put([new Id(), new Sub()], 6, 1));
var m = new Sub(); putv(m, 1, 2); Object.setPrototypeOf(m, { get key() { return 0; }, set key(v) { this._key = 'other' + v; } }); out.push('moved ' + putv(m, 1, 2)._key);
Object.setPrototypeOf(Sub.prototype, null); delete Sub.prototype.key; out.push('cut ' + show(putv(new Sub(), 1, 2)));
/* frozen receivers, primitives, null, a proxy in the chain, many shapes */
var fr = new Id(); fr.x = 1; Object.freeze(fr); out.push('frozen ' + attempt(function () { return putv(fr, 1, 1); }));
[5, 'str', true, null, undefined].forEach(function (v) { out.push('prim ' + attempt(function () { return putv(v, 1, 1); })); });
D(Number.prototype, 'key', { configurable: true, get: get, set: function (v) { 'use strict'; out.push(typeof this + v); } }); putv(5, 2, 1); delete Number.prototype.key;
var px = Object.create(new Proxy(P, { set: function (t, k, v, r) { out.push('trap ' + String(k) + v); return true; } })); putv(px, 3, 2);
var tot = 0; for (var i = 0; i < 60; i++) { var o = new Id(); for (var j = 0; j < i % 13; j++) o['p' + j] = j; putv(o, i, 2); tot += o._key; } out.push('shapes ' + tot);
var deep = new Id(); for (var i = 0; i < 12; i++) { deep = Object.create(deep); putv(deep, i, 2); tot += deep._key; } out.push('deep ' + tot);
/* the prototype itself as the receiver, and arguments the setter sees */
D(P, 'key', { set: function () { this._key = arguments.length + ':' + arguments[0]; } }); putv(P, 'p', 1); out.push('args ' + P._key + ' ' + putv(new Id(), undefined, 1)._key);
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
  grep -q "static Q2SetPoly sp_" "$p/u.c" || { echo "FAIL $1: no store enters its setter"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one setter && echo "PASS setter-store-test" || { echo "FAIL setter-store-test"; exit 1; }
