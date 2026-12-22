#!/bin/bash
#
# symbol-field-layout-test.sh -- a class whose objects have a field under a symbol runs in its compiled bodies.
#
# The profile names a symbol by its description, so a shape built from the names has a string key no object has, and every body that expects it is left at each call. Such a
# shape, and one with a property that is not enumerable or not writable, is learned at run time instead. The functions that read the objects must stay switched on, and the compiled
# run must print what the plain run prints, also for objects that do have a string key of that text.
#
#   tools/aot/symbol-field-layout-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/symbol-field-layout-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
var K = Symbol('the admin key'), D = 'the admin';
function A(n) { this.name = n; this[K] = this; this.seen = 0; this.dirty = 1; }
A.prototype.read = function () { this.seen = this.seen + 1; return this.dirty + this.seen; };
A.prototype.admin = function () { return this[K].dirty; };
function H() { this.a = 1; Object.defineProperty(this, 'hid', { value: 4, writable: true, configurable: true, enumerable: false }); this.b = 2; }
H.prototype.sum = function () { return this.a + this.hid + this.b; };
function own(t, k) { return Reflect.ownKeys(t).length + (Reflect.has(t, k) ? 1 : 0); }
function run(as, hs, n) { var s = 0; for (var i = 0; i < n; i++) { var a = as[i % as.length]; s += a.read() + a.admin() + hs[i % hs.length].sum() + own(a, 'seen'); } return s; }
var as = [new A('x'), new A('y'), new A('z')], hs = [new H(), new H()], out = [], t = 0;
for (var r = 0; r < 300; r++) t += run(as, hs, 40);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return String(g()); } catch (e) { return e.name; } };
var f = Object.create(A.prototype); f.name = 's'; f[D + ' key'] = f; f.seen = 10; f.dirty = 5; f[K] = as[0]; out.push('string key ' + run([f], hs, 5));
var g = Object.create(A.prototype); g.name = 's'; g[Symbol('the admin key')] = g; g.seen = 10; g.dirty = 5; out.push('other symbol ' + attempt(function () { return run([g], hs, 5); }));
as[1].extra = 1; out.push('grown ' + run(as, hs, 9)); delete as[2].seen; out.push('deleted ' + run(as, hs, 9));
Object.defineProperty(hs[0], 'hid', { get: function () { return 100; } }); out.push('getter ' + run(as, hs, 9));
Object.freeze(as[0]); out.push('frozen ' + run(as, hs, 9));
out.push('keys ' + Object.keys(new A('q')) + ' ' + Object.keys(new H()));
out.push('after ' + run([new A('p')], [new H()], 50));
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
  ! sed -n '/q2_layout_fields\[Q2_LAYOUT_COUNT\]\[Q2_MAXF\] = /,/^};/p' "$p/u.c" | grep -q '"the admin key"\|"hid"\|"isExtensible"' || { echo "FAIL $1: a shape no object has is built"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS symbol-field-layout-test" || { echo "FAIL symbol-field-layout-test"; exit 1; }
