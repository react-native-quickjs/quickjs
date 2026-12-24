#!/bin/bash
#
# region-absent-property-test.sh -- a compiled loop reads a property that its own new object does not have.
#
# The object lives on the C stack or only in local variables. A name that the constructor does not store is looked up by the engine and can reach
# a getter of the prototype, which can keep the object: such an object has to be an ordinary one.
#
#   tools/aot/region-absent-property-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-absent-property-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
(function () {
  for (i = 0; i < 200; i++) {
  }
})();
function Six(i) {
  this.g = 6; this.h = 7; this.i = 8; this.j = 9; this.k = 10; this.l = 11;
}
(function () {
  var s = 0, i, o;
  for (i = 0; i < 100; i++) {
    o = new Six(i);
    s += o.a + o.l + o.r;
  }
})();
print("the loops ended");
function Big(i) { this.g = 6; this.h = 7; this.i = 8; this.j = 9; this.k = 10; this.l = i; }
function f(n) { var s = 0, i, o; for (i = 0; i < n; i++) { o = new Big(i); s += o.l + (o.a === undefined ? 1 : 0); } return s; }
print(f(100), f(3000));
class P { constructor(x, y) { this.x = x; this.y = y; } }
function g(n) { var s = 0; for (var i = 0; i < n; i++) { var p = new P(i, 1); s += p.x + p.y; if (p.z !== undefined) s += p.z; } return s; }
print(g(3000));
var kept = [];
Object.defineProperty(P.prototype, "z", { get() { kept.push(this); return 1; }, configurable: true });
print(g(300), kept.length, kept.every((p, i) => p.x === i && p.y === 1));
delete P.prototype.z; P.prototype.z = 2; print(g(300));
class Q { constructor(x) { this.x = x; } get twice() { all.push(this); return this.x * 2; } }
var all = [];
function h(n) { var s = 0; for (var i = 0; i < n; i++) { var q = new Q(i); s += q.twice + q.x; } return s; }
print(h(200), all.length, all.every((q, i) => q.x === i));
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL region-absent-property-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL region-absent-property-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL region-absent-property-test: nothing printed"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL region-absent-property-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL region-absent-property-test: no compiled code ran"; exit 1; }
echo "PASS region-absent-property-test"
