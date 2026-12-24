#!/bin/bash
#
# object-room-test.sh -- an object of a compiled constructor gets more fields than an object has room for in itself.
#
# Fields are kept in the object's own block up to a limit. An object made with fewer places than the property array of its shape names is
# written past its end by the next field added.
#
#   tools/aot/object-room-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/object-room-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
function Big(i) {
  this.a = i; this.b = 1; this.c = 2; this.d = 3; this.e = 4; this.f = 5; this.g = 6; this.h = 7; this.i = 8; this.j = 9; this.k = 10; this.l = 11;
}
function more(n) {
  let s = 0, o;
  for (let i = 0; i < n; i++) { o = new Big(i); o.m = 12; o.n = 13; o.o = 14; o.p = 15; o.q = 16; o.r = 17; s += o.a + o.l + o.r; }
  return s;
}
function Half(i) { this.a = i; this.b = 1; this.c = 2; this.d = 3; this.e = "e" + i; this.f = 5; }
const kept = [];
function keep(n) {
  for (let i = 0; i < n; i++) {
    const o = new Half(i); o.g = 1; o.h = 2; o.i = "i" + i; o.j = 4; o.k = 5; o.l = 6; o.m = 7; o.n = 8; o.o = 9; o.p = 10; o.q = "q" + i; o.r = 12; o.s = 13; o.t = "t" + i;
    if (i % 7 === 0) kept.push(o);
  }
  return kept.length;
}
let t = 0;
for (let k = 0; k < 40; k++) t += more(100) + keep(20);
print(t, kept.length, kept.every((o) => Object.keys(o).length === 20 && o.e === "e" + o.a && o.i === "i" + o.a && o.q === "q" + o.a && o.t === "t" + o.a && o.p === 10));
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL object-room-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL object-room-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL object-room-test: nothing printed"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL object-room-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL object-room-test: no compiled code ran"; exit 1; }
echo "PASS object-room-test"
