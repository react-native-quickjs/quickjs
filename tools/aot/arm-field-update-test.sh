#!/bin/bash
#
# arm-field-update-test.sh -- `this.n++` in one of several inlined callees reads the object's own field.
#
# The instruction that reads a field and keeps its receiver serves a method call and an update alike. In a callee chosen among several it was always looked up as a method of the prototype,
# which an own field is not, so each call left the compiled caller. The caller must keep running, and the compiled run must print what the plain run prints.
#
#   tools/aot/arm-field-update-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/arm-field-update-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function A(d) { this.d = d; this.pos = 0; this.end = d.length; } function B(d) { this.buf = d; this.len = d.length; this.pos = 0; this.eof = false; }
A.prototype.get = function getA() { if (this.pos >= this.end) return -1; return this.d[this.pos++]; };
B.prototype.more = function more() { this.eof = true; };
B.prototype.get = function getB() { var pos = this.pos; while (this.len <= pos) { if (this.eof) return -1; this.more(); } return this.buf[this.pos++]; };
function read(s) { var t = 0, c, tag = ''; while ((c = s.get()) >= 0) { t = (t * 3 + c) % 65521; if (c % 8 === 1) tag = tag + 'ab'; } return t + tag.length; }
var d = []; for (var i = 0; i < 40; i++) d.push(i * 7 % 50);
function run(n) { var s = 0; for (var i = 0; i < n; i++) s += read(i & 1 ? new A(d) : new B(d)); return s; }
var out = [], t = 0;
for (var r = 0; r < 200; r++) t += run(20);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var o = new A(d); o.pos = 38.5; out.push('double ' + read(o) + ' ' + o.pos);
o = new A(d); o.pos = '3'; out.push('string ' + read(o) + ' ' + o.pos);
o = new A(d); Object.defineProperty(o, 'pos', { get: function () { return this.q | 0; }, set: function (v) { this.q = v; } }); out.push('accessor ' + read(o) + ' ' + o.q);
A.prototype.pos = 5; o = Object.create(A.prototype); o.d = d; o.end = 9; out.push('inherited ' + read(o) + ' ' + o.pos + ' ' + A.prototype.pos);
o = new B(d); Object.freeze(o); var c = 0; out.push('frozen ' + o.get() + o.get() + ' ' + o.pos);
out.push('after ' + run(20));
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
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p.bc" > "$p/aot.txt" 2> "$p/stats.txt"
  awk '/^unit-stats fn=(read) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
       /^aot region .*init-failures=[1-9]/ { bad = 1 } END { exit !(n > 0 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: the compiled body is left"; grep -E "fn=(read) |^aot region" "$p/stats.txt"; return 1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS arm-field-update-test" || { echo "FAIL arm-field-update-test"; exit 1; }
