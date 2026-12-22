#!/bin/bash
#
# array-subclass-fill-test.sh -- `new Array(n)` filled in order, elements appended to an array of a class that extends Array, and fields added to it.
#
# An append is plain when no prototype below the realm's own Array.prototype has the index; a named field added to an array is replayed from the shared table of
# added properties while no prototype intercepts it. The compiled run must print what the plain run prints, also with an index setter or a read-only index on the
# subclass prototype, one added after the function is hot, a changed prototype, a proxy in the chain, a frozen or non-extensible array, a setter or a read-only property of the
# field's name, and lengths and arguments the constructor refuses or takes as an element.
#
#   tools/aot/array-subclass-fill-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/array-subclass-fill-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
class Base extends Array { sum() { var s = 0; for (var i = 0; i < this.length; i++) for (var k = 0; k < this[i].length; k++) s += this[i][k]; return s; } }
class Grid extends Base {
  constructor(r, c) { super(r); for (var i = 0; i < r; i++) this[i] = new Array(c); this.rows = r; this.columns = c; }
  set(i, j, v) { this[i][j] = v; return this; }
}
function build(C, r, c) { var g = new C(r, c); for (var i = 0; i < r; i++) for (var j = 0; j < c; j++) g.set(i, j, i * j + 1); return g; }
function row(n, v) { var a = new Array(n); for (var i = 0; i < n; i++) a[i] = v; return a; }
function append(a, n) { for (var i = 0; i < n; i++) a[i] = i; return a; }
function name(a, v) { a.rows = v; a.late = v; return a; }
var out = [], t = 0;
for (var r = 0; r < 1500; r++) { var g = build(Grid, 2 + r % 5, 1 + r % 9); t += g.sum() + g.rows * g.columns + g.length + row(r % 70, 2).length; t += append(new Base(3), 6).length + name(new Base(2), r).late; }
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (f) { try { return f(); } catch (e) { return e.name + ':' + e.message; } }, show = function (a) { return a.length + '[' + Object.keys(a) + ']' + JSON.stringify(Array.from(a)) + a.rows + ',' + a.columns; };
for (var n of [0, 1, 4, 5, 17, 64, 65, 300]) out.push('row ' + n + ' ' + row(n, 'x').join('').length + ' ' + show(row(n, n)).length + ' ' + show(build(Grid, n % 7, n)).length);
for (var v of [-1, 1.5, 4294967295, 4294967296, NaN, '3', undefined, null, {}, 2147483648]) out.push('length ' + String(v) + ' ' + attempt(function () { var a = new Array(v); return a.length + ' ' + (0 in a) + ' ' + typeof a[0]; }) + ' ' + attempt(function () { return row(typeof v === 'number' && v > 9 ? -2 : v, 1).length; }));
var sparse = new Array(100000); sparse[0] = 1; sparse[1] = 2; sparse[5] = 3; out.push('sparse ' + sparse.length + ' ' + Object.keys(sparse)); sparse.length = 3; sparse.push(9); out.push('cut ' + show(sparse));
var log = []; class Hook extends Base {} Object.defineProperty(Hook.prototype, 1, { set: function (v) { log.push('set' + v); }, get: function () { return 'got'; }, configurable: true });
out.push('hook ' + show(append(new Hook(3), 5)) + log); delete Hook.prototype[1]; out.push('unhook ' + show(append(new Hook(3), 5)));
class Fixed extends Base {} Object.defineProperty(Fixed.prototype, 2, { value: 'f', writable: false }); out.push('fixed ' + show(append(new Fixed(3), 5)) + attempt(function () { 'use strict'; var a = new Fixed(2); a[0] = a[1] = 0; a[2] = 1; return a.length; }));
class Data extends Base {} Data.prototype[1] = 'd'; out.push('data ' + show(append(new Data(3), 4)) + Data.prototype[1]);
Object.defineProperty(Base.prototype, 0, { set: function (v) { log.push('late' + v); }, get: function () { return [7]; }, configurable: true }); log = []; out.push('late ' + show(append(new Base(2), 3)) + log + ' ' + attempt(function () { return build(Grid, 2, 2).sum(); }) + log.length); delete Base.prototype[0]; out.push('gone ' + show(build(Grid, 2, 2)));
class Prox extends Base {} Object.setPrototypeOf(Prox.prototype, new Proxy(Base.prototype, { set: function (o, k, v, rcv) { log.push('trap' + String(k)); return Reflect.set(o, k, v, rcv); } })); log = []; out.push('proxy ' + show(append(new Prox(2), 3)) + log + show(name(new Prox(1), 4)) + log);
var a = new Base(2); Object.setPrototypeOf(a, null); out.push('null ' + append(a, 3).length + Object.keys(a)); a = new Base(2); Object.setPrototypeOf(a, []); out.push('array ' + append(a, 3).length); a = Object.create(new Base(2)); out.push('heir ' + show(Object.assign(append(a, 3), { length: 3 })));
out.push('frozen ' + show(append(Object.freeze(new Base(3)), 3)) + show(name(Object.preventExtensions(new Base(1)), 3)) + show(append(Object.preventExtensions(new Base(3)), 3)));
a = new Base(5); Object.defineProperty(a, 'length', { writable: false }); out.push('fixed length ' + show(append(a, 7)));
class Named extends Base { set late(v) { log.push('late=' + v); } get late() { return 'getter'; } } log = []; out.push('setter ' + show(name(new Named(1), 5)) + log + Object.keys(name(new Named(1), 6)));
Object.defineProperty(Base.prototype, 'late', { value: 1, writable: false, configurable: true }); out.push('read-only ' + name(new Base(1), 8).late + Object.keys(name(new Base(1), 8)) + attempt(function () { 'use strict'; new Base(1).late = 2; })); delete Base.prototype.late;
Object.defineProperty(Array.prototype, 'rows', { set: function (v) { log.push('rows' + v); }, configurable: true }); log = []; out.push('array setter ' + Object.keys(name(new Base(1), 9)) + log + Object.keys(build(Grid, 1, 1)) + log); delete Array.prototype.rows; out.push('restored ' + show(name(new Base(1), 9)) + show(build(Grid, 1, 2)));
var big = new Base(0); big['4294967294'] = 1; big['4294967295'] = 2; out.push('index name ' + big.length + Object.keys(big)); big = new Base(0); big['3000000000'] = 1; out.push('index ' + big.length + Object.keys(big));
var KeepArray = Array; Array = function (n) { return { length: n, mine: true }; }; out.push('replaced ' + JSON.stringify(row(2, 3))); Array = KeepArray; class Sub extends Array {} Array = Sub; a = row(3, 1); out.push('subclass ' + (a instanceof Sub) + a.length); Array = KeepArray; out.push('back ' + show(row(3, 1)));
Array.prototype[3] = 'p'; out.push('inherited ' + show(append(new Base(2), 5)) + row(5, 0)[3]); delete Array.prototype[3]; out.push('after ' + show(append(new Base(2), 5)) + show(build(Grid, 2, 3)));
`);
globalThis.result = out.join('\n');
JS
one() {
  local p="$W/$1" rc=0
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  grep -q 'q2_step_new_arr(code_' "$p/u.c" || { echo "FAIL $1: no array is made in place"; rc=1; }
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p-train.bc" > /dev/null 2> "$p/stats.txt"
  awk '/^unit-stats fn=(build|row|append|name) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       END { exit !(n > 2 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: a compiled body is switched off"; grep "^unit-stats fn=" "$p/stats.txt" | cut -c1-160; rc=1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; return ${rc:-0}; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS array-subclass-fill-test" || { echo "FAIL array-subclass-fill-test"; exit 1; }
