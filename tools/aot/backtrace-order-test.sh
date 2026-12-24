#!/bin/bash
#
# backtrace-order-test.sh -- a stack trace lists compiled functions without a frame in the order of the calls.
#
# Such a function leaves an activation record on the C stack instead of a frame. When the C compiler puts two functions into one, the addresses of
# a record and of a frame say nothing about which was called first.
#
#   tools/aot/backtrace-order-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/backtrace-order-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
function frames(e) { return e.stack.split("\n").filter((l) => /\(/.test(l)).map((l) => l.trim().replace(/^at (.*?) \(.*?:(\d+):\d+\)$/, "$1@$2")).join(" "); }
function boom() { throw new Error("boom"); }
var getter = { get x() { return boom(); } }, setter = { set x(v) { boom(); } };
var conv = { valueOf() { return boom(); }, toString() { return boom(); } };
var direct = { get x() { throw new Error("getter"); }, set x(v) { throw new Error("setter"); }, valueOf() { throw new Error("valueOf"); } };
function readX(o) { return o.x; }
function writeX(o) { o.x = 1; }
function addOne(o) { return o + 1; }
function toText(o) { return `${o}`; }
function less(o) { return o < 3; }
function elem(o) { var k = "x"; return o[k]; }
function storeElem(o) { var k = "x"; o[k] = 2; }
function inner(o) { return addOne(o) + 1; }
function outer(o) { return inner(o) * 2; }
function getterCase() { return readX(direct); }
function setterCase() { return writeX(direct); }
function valueOfCase() { return addOne(direct); }
function nestedCase() { return outer(direct); }
function callbackCase() { return [1].map(function each() { return inner(conv); }); }
class A { constructor(o) { this.v = readX(o); } }
class B extends A { constructor(o) { super(o); } }
function newCase() { return new B(getter); }
var cases = [[readX, getter], [writeX, setter], [addOne, conv], [toText, conv], [less, conv], [elem, getter], [storeElem, setter], [outer, conv],
  [getterCase], [setterCase], [valueOfCase], [nestedCase], [callbackCase], [newCase]];
for (var c of cases) {
  var seen = [];
  for (var i = 0; i < 30; i++) {
    try { c[0](c[1]); } catch (e) { var t = frames(e); if (!seen.includes(t)) seen.push(t); }
  }
  print(c[0].name, seen.length, seen.join(" / "));
}
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL backtrace-order-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL backtrace-order-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL backtrace-order-test: nothing printed"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL backtrace-order-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL backtrace-order-test: no compiled code ran"; exit 1; }
echo "PASS backtrace-order-test"
