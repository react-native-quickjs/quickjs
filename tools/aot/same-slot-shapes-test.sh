#!/bin/bash
#
# same-slot-shapes-test.sh -- objects of several shapes that hold each field in one slot are read after one test.
#
# Two objects of a class whose prototypes differ, or that differ in a later field, have different shapes with the same first slots. Every access of such an object searched
# the shapes the site knew. They form one group now: one test serves the accesses up to the next call, with a table of the shapes met. The function must stay on, and the
# compiled run must print what the plain run prints, with alternating shapes, a shape that has the field elsewhere, as an accessor, read-only or not at all, and with more shapes than the table holds.
#
#   tools/aot/same-slot-shapes-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/same-slot-shapes-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function make(v) { var C = function () { this.a = v; this.b = v + 1; this.c = 0; this.d = 0.5; this.e = 'e' + v; }; C.prototype.kind = v; return new C(); }
function step(o, n) { var i = 0, tag = ''; while (i < n) { o.c = (o.c + o.a * 3 + o.b) % 65521; o.d = o.d + 0.25; if (o.c % 7 === 1) tag = tag + 'ab'; o.a = (o.a + o.c) & 255; i++; } return o.c + o.d + tag.length + o.e.length; }
function Core(x) { this.lines = x; this.ime = true; this.req = 0; this.pc = 7; this.table = [low, high]; }
function low(o, a) { return o.pc + a; } function high(o, a) { return o.pc - a; }
Core.prototype.launch = function () { var bit = 0, test = 1; do { if ((test & this.lines) === test) { this.ime = false; this.req = this.req + test; this.lines = this.lines - test; this.pc = this.table[bit & 1](this, bit) & 255; return this.pc; } test = test << 1; bit++; } while (bit < 5); return this.req & 255; };
var one = make(1), two = make(2), out = [], t = 0;
for (var r = 0; r < 300; r++) t += step(r & 1 ? one : two, 20);
var c1 = new Core(3), c2 = new Core(9); c2.late = 1; for (r = 0; r < 900; r++) { var cc = r < 400 ? c1 : c2; cc.lines = r & 31; t += cc.launch(); }
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var show = function (o) { return [o.a, o.b, o.c, o.d, o.e].join(); }, attempt = function (g) { try { return String(g()); } catch (e) { return e.name; } };
var s = 0; for (r = 0; r < 200; r++) s += step(r % 3 ? one : two, 3); out.push('alternating ' + s);
var o = { b: 4, a: 9, c: 1, d: 2, e: 'moved' }; out.push('moved ' + step(o, 5) + ' ' + show(o));
o = make(3); var got = 0; Object.defineProperty(o, 'a', { get: function () { got++; return 6; }, set: function (v) { got += 100; }, configurable: true }); out.push('accessor ' + step(o, 5) + ' ' + got);
o = make(4); Object.defineProperty(o, 'c', { value: 3, writable: false }); out.push('read-only ' + step(o, 5) + ' ' + show(o));
o = make(5); delete o.b; out.push('deleted ' + step(o, 5) + ' ' + show(o));
delete one.e; one.e = 'back'; out.push('edited ' + step(one, 5) + ' ' + show(one));
Object.freeze(two); out.push('frozen ' + step(two, 5) + ' ' + show(two));
out.push('null ' + attempt(function () { return step(null, 3); }) + ' ' + attempt(function () { return step('text', 3); }));
var many = []; for (r = 0; r < 12; r++) many.push(make(r)); s = 0; for (r = 0; r < 60; r++) s += step(many[r % 12], 4); out.push('many ' + s);
many = null; one = make(7); var junk = []; for (r = 0; r < 20000; r++) junk[r % 50] = { x: r }; for (r = 0; r < 9; r++) { o = make(r); s += step(o, 9); } out.push('after ' + s + ' ' + step(one, 20));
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
  grep -q 'static Q2Lmt mg' "$p/u.c" || { echo "FAIL $1: the shapes make no group"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p.bc" > "$p/aot.txt" 2> "$p/stats.txt"
  awk '/^unit-stats fn=(step|<null>) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(step|<null>) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS same-slot-shapes-test" || { echo "FAIL same-slot-shapes-test"; exit 1; }
