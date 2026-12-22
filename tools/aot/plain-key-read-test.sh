#!/bin/bash
#
# plain-key-read-test.sh -- `map[key]` of a plain object by a computed string or a symbol is read without leaving the compiled function.
#
# A string made at run time is no atom's own string, and a symbol is no string: the key caches take neither. Both are read through the shape and the prototype chain. Accessors,
# proxies, arrays and index-like names go the usual way. The compiled run must print what the plain run prints.
#
#   tools/aot/plain-key-read-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/plain-key-read-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
var K = Symbol('k'), names = ['alpha', 'beta', 'gamma', 'delta'], map = Object.create(null), low = { alpha: 1, 7: 'seven' };
map.alpha = true; map.gamma = 3; map[K] = 'sym'; map[5] = 'five';
function has(m, k) { return !!m[k]; }
function read(m, k) { return m[k]; }
function key(i) { return names[i & 3].slice(0, 2) + names[i & 3].slice(2); }
function run(m, n) { var s = 0; for (var i = 0; i < n; i++) { var k = (i & 7) === 7 ? K : (i & 15) === 6 ? String(i % 9) : key(i); if (has(m, k)) s += 1; if (read(m, k) === undefined) s += 100; } return s; }
var out = [], t = 0;
for (var r = 0; r < 300; r++) t += run(map, 48) + run(low, 16);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return String(g()); } catch (e) { return e.name; } };
out.push('values ' + [read(map, key(0)), read(map, key(1)), read(map, key(2)), read(map, K), read(map, '' + 5), read(low, String(7)), read(low, 'to' + 'String') === Object.prototype.toString].join(' '));
var kid = Object.create(map); kid.beta = 'own'; out.push('chain ' + read(kid, key(0)) + read(kid, key(1)) + read(kid, K) + read(kid, '' + 5));
Object.defineProperty(map, 'delta', { configurable: true, get: function () { return 'got' + (this === kid); } }); out.push('getter ' + read(map, key(3)) + ' ' + read(kid, key(3)));
delete map.alpha; out.push('deleted ' + read(map, key(0)) + ' ' + read(kid, key(0)) + ' ' + run(map, 40)); map.alpha = ''; out.push('empty ' + has(map, key(0)));
out.push('proxy ' + read(new Proxy(map, { get: function (t, k) { return typeof k + String(k); } }), key(2)) + ' ' + has(new Proxy({}, {}), key(2)));
out.push('array ' + read([4, 5, 6], String(1)) + read([4, 5], 'len' + 'gth') + read([4], K) + read(new Uint8Array([9]), String(0)) + ' ' + read(new Uint8Array(1), '-' + '0'));
out.push('string ' + read('xyz', String(1)) + read('xyz', 'len' + 'gth')); out.push('null ' + attempt(function () { return read(null, key(0)); }) + attempt(function () { return read(undefined, K); }));
out.push('proto ' + (read({}, '__pro' + 'to__') === Object.prototype) + ' ' + read(map, '__pro' + 'to__')); out.push('ns ' + read(Math, 'P' + 'I') + ' ' + read(globalThis, 'NaN'.slice(0)));
var rope = ''; for (var i = 0; i < 300; i++) rope += 'ab'; var ro = {}; ro[rope] = 'rope'; out.push('rope ' + read(ro, rope) + ' ' + read(ro, rope + 'c')); out.push('odd ' + read({ 'null': 1 }, null) + read({ '1.5': 2 }, 1.5) + read({ '-1': 3 }, -1));
out.push('after ' + run(map, 60));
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
  grep -q "q2_key_plain(ctx, [a-z0-9_]*v[0-9]*, " "$p/u.c" || { echo "FAIL $1: the key is not read in place"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS plain-key-read-test" || { echo "FAIL plain-key-read-test"; exit 1; }
