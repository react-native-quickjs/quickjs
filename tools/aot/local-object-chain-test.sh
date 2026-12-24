#!/bin/bash
#
# local-object-chain-test.sh -- `o.v.x` reads the right object when `o` is a local object that is never made.
#
# The two reads are one instruction. When the second one cannot be done in compiled code the whole instruction runs again in the engine, so the
# outer object has to be made for it, also where the result goes into the register that held the object.
#
#   tools/aot/local-object-chain-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/local-object-chain-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
function A(x) { this.x = x; } A.prototype.get = function () { return this.x; };
function B(x) { this.y = 1; this.x = x; } B.prototype.get = function () { return this.x * 2; };
function f(v) { var o = { v: v, w: 1 }; var r = o.v.get(); o.w = r; return o.v.x + o.w; }
function g(v) { var o = { v: v }; return o.v.zz; }
function h(v) { var o = { v: v, k: 2 }; var t = o.v.x; if (t > 5) o.k = t; return o.v.x + o.k + o.v.x; }
var s = 0, l = [new A(1), new B(2), new A(3), { x: 9, get: function () { return 4; } }, { get x() { return 6; }, get: function () { return 7; } }, { q: 1, w: 2, x: 7, get() { return 8; } }];
for (var i = 0; i < 200; i++) { s += f(l[i % (i < 60 ? 1 : i < 120 ? 2 : 6)]) + h(l[i % (i < 60 ? 1 : i < 120 ? 2 : 6)]); s += g(l[i % 6]) === undefined ? 1 : 0; }
print(s);
function k(v) { var o = { v: v }; return o.v.length; }
for (var i = 0; i < 100; i++) s += k(i < 40 ? "abc" : i < 60 ? [1, 2] : i < 80 ? { length: 5 } : 7) || 0;
print(s);
try { f(null); } catch (e) { print(e.message); } try { h(undefined); } catch (e) { print(e.message); } try { g(null); } catch (e) { print(e.message); }
function g2(v) { var o = { v: v }; return o.v.zz; }
s = 0; for (var i = 0; i < 60; i++) s += g2(i % 2 ? new A(1) : { q: 1 }) === undefined ? 1 : 0; print(s);
function h3(v) { var o = { v: v }; return o.v.x; }
s = 0; for (var i = 0; i < 60; i++) s += h3(i % 3 ? i % 2 ? { x: 1 } : { q: 1, x: 2 } : { get x() { return 4; } }); print(s);
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL local-object-chain-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL local-object-chain-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL local-object-chain-test: nothing printed"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL local-object-chain-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL local-object-chain-test: no compiled code ran"; exit 1; }
echo "PASS local-object-chain-test"
