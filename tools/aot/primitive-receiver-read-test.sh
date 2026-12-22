#!/bin/bash
#
# primitive-receiver-read-test.sh -- a flag tested on proxies, objects and primitives, and the length of a proxied array, do not leave a small function.
#
# The reads are made by the engine, with the primitive itself as the getter's receiver. The compiled run must print what the plain run prints.
#
#   tools/aot/primitive-receiver-read-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/primitive-receiver-read-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
var K = Symbol('adm'), hits = 0, h = { get: function (t, k, r) { hits++; return k === '__ro' ? true : Reflect.get(t, k, r); } };
function isRo(e) { return !(!e || !e.__ro); }
function adm(e) { return !!e && !!e[K]; }
function len(a) { return a.length; }
function last(a) { var n = len(a); return n > 0 ? a[n - 1] : -1; }
var px = new Proxy({ v: 1 }, h), pa = new Proxy([1, 2, 3], h), vs = [px, 5, 'str', true, 1.5, null, pa, undefined, 0, ''];
function run(n) { var s = 0; for (var i = 0; i < n; i++) { var v = vs[i % vs.length]; if (isRo(v)) s += 1; if (adm(v)) s += 10; s += last(pa) + len([1, i]); } return s; }
var out = [], t = 0;
for (var r = 0; r < 300; r++) t += run(48);
out.push('train ' + t + ' ' + hits);
if (!TRAIN) (0, eval)(`
'use strict'; var attempt = function (g) { try { return String(g()); } catch (e) { return e.name; } }, seen = [];
Object.defineProperty(Number.prototype, '__ro', { configurable: true, get: function () { 'use strict'; seen.push(typeof this + this); return this > 3; } }); out.push('number ' + isRo(5) + isRo(2) + isRo(1.5) + ' ' + seen.join());
String.prototype[K] = 'on strings'; out.push('string ' + adm('q') + adm('') + adm(5) + ' ' + run(48)); delete String.prototype[K]; delete Number.prototype.__ro; Boolean.prototype.__ro = 1; out.push('bool ' + isRo(true) + isRo(false)); delete Boolean.prototype.__ro;
out.push('objects ' + isRo({ v: 1 }) + isRo({ __ro: 1 }) + isRo([]) + isRo(function () {}) + adm({ [K]: 1 }) + adm([])); out.push('bigint ' + isRo(5n) + isRo(Symbol('z')) + adm(5n)); out.push('len ' + [len(new Proxy({ length: 'long' }, {})), len(new Proxy([], { get: function () { return 2.5; } })), len(new Proxy(function (a, b) {}, {})), len('four'), len({}), len({ length: 7 })].join(' '));
out.push('throws ' + attempt(function () { return len(new Proxy([], { get: function () { throw new RangeError('x'); } })); }) + ' ' + attempt(function () { return len(null); }) + ' ' + attempt(function () { return adm(new Proxy({}, { get: function () { throw new RangeError('x'); } })); }));
pa.push(9); out.push('grown ' + last(pa) + ' ' + len(pa)); var rv = Proxy.revocable([], {}); rv.revoke(); out.push('revoked ' + attempt(function () { return len(rv.proxy); })); out.push('after ' + run(24));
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
  grep -q "!= JS_TAG_UNDEFINED) { _o = JS_GetProperty" "$p/u.c" && grep -q "== JS_TAG_OBJECT) { _o = JS_GetProperty(ctx, v[0-9]*, [0-9]*u)" "$p/u.c" || { echo "FAIL $1: the reads are not made by the engine"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS primitive-receiver-read-test" || { echo "FAIL primitive-receiver-read-test"; exit 1; }
