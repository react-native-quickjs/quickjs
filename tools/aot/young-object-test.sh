#!/bin/bash
#
# `{}` in compiled code is a nursery cell with room for the names the function adds to it, its adds and its stores to existing
# properties stay in place (a site that adds to some receivers and overwrites on others caches both), and a wide `{}` takes the
# engine's sized allocation. Trained on plain objects, then run with frozen, non-writable, non-extensible and accessor properties, a
# setter and a data property of the same name on Object.prototype, objects kept in arrays, a Map and a global across collections:
# the compiled results must equal the interpreter's and node's.
#
#   tools/aot/young-object-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/young-object-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
[ "$W/run-plain" -nt "$B/plain.o" ] || clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
fail=0
# one(name, expected, marker): generate, compile and compare the program in $W/name.js
one() {
  local n=$1 exp=$2 mark=$3 d=$W/$1
  mkdir -p "$d"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/$n.js" > "$d/train.js"
  "$B/qjsc" --aot-input "$W/$n.js" "$d/p.bc" > /dev/null && "$B/qjsc" --aot-input "$d/train.js" "$d/train.bc" > /dev/null || exit 2
  QJS_AOT_PROFILE_OUT="$d/p.qjsprof" "$B/run-prof" "$d/train.bc" > /dev/null || exit 2
  "$gen" --out "$d/u.c" --layout-header "$d/u-l.h" --profile "$d/p.qjsprof" \
    --min-calls 100 --min-loop-iters 100 "$d/p.bc" > "$d/gen.log" 2>&1 || { echo "FAIL $n: generator"; fail=1; return; }
  clang $CF -I"$d" -DQJS_AOT=1 -ffp-contract=off -c "$d/u.c" -o "$d/u.o" &&
    clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$d/u.o" $L -o "$d/run-aot" || exit 2
  "$W/run-plain" "$d/p.bc" > "$d/plain.txt" 2>&1
  "$d/run-aot" "$d/p.bc" > "$d/aot.txt" 2>&1
  if ! grep -q "$mark" "$d/u.c"; then echo "FAIL $n: '$mark' not emitted"; fail=1; return; fi
  if ! cmp -s "$d/plain.txt" "$d/aot.txt"; then echo "FAIL $n: compiled differs"; diff "$d/plain.txt" "$d/aot.txt" | head -4; fail=1; return; fi
  if [ "$(cat "$d/plain.txt")" != "$exp" ]; then echo "FAIL $n: differs from node"; echo "  got  $(cat "$d/plain.txt")"; echo "  want $exp"; fail=1; return; fi
  echo "ok   $n"
}
cat > "$W/yo.js" <<'JS'
var TRAIN = false;
var keep = [], map = new Map(), gl = null;
function build(i, v) {
  var k = i & 7, o = {};
  o.a = i;
  if (k & 1) o.b = v;
  if (k & 2) o.c = "s" + i;
  if (k & 4) o.d = { inner: i };
  o.e = k;
  o.a = o.a + 1;
  if (k === 3) o.b = o.c;
  if (k === 5) o.d = [i, v];
  return o;
}
function sum(o) { return o.a + "/" + o.b + "/" + o.c + "/" + (o.d && (o.d.inner !== undefined ? o.d.inner : o.d.join("+"))) + "/" + o.e; }
function run(n, tag) {
  var h = "", i, o;
  for (i = 0; i < n; i++) {
    o = build(i, tag);
    if ((i & 255) === 7) keep.push(o);
    if ((i & 511) === 9) map.set(i, o);
    if ((i & 1023) === 11) gl = o;
    h = sum(o);
  }
  return h;
}
function wide(n) {
  var h = 0, i, o, j;
  for (i = 0; i < n; i++) {
    o = {};
    o.f0 = i; o.f1 = 1; o.f2 = 2; o.f3 = 3; o.f4 = 4; o.f5 = 5; o.f6 = 6; o.f7 = 7; o.f8 = 8; o.f9 = 9;
    o.f10 = 10; o.f11 = 11; o.f12 = 12; o.f13 = 13; o.f14 = 14; o.f15 = 15; o.f16 = 16; o.f17 = { x: i };
    o.f0 = o.f17.x + o.f16;
    h = (h + o.f0 + o.f15) | 0;
    if ((i & 1023) === 1) keep.push(o);
  }
  return h;
}
function frozen(n, src) {
  var h = "", i, o;
  for (i = 0; i < n; i++) {
    o = src(i);
    try { o.a = i + 100; o.z = 1; } catch (e) { h += "E"; }
    h = h.slice(-20) + o.a + "," + o.z + ";";
  }
  return h;
}
var N = TRAIN ? 30000 : 3000, out = [];
out.push(run(N, "t"));
out.push(wide(N));
out.push(frozen(TRAIN ? 3000 : 4, function (i) { var o = {}; o.a = i; return o; }));
if (!TRAIN) {
  out.push(frozen(4, function (i) { var o = {}; o.a = i; return Object.freeze(o); }));
  out.push(frozen(4, function (i) { var o = {}; Object.defineProperty(o, "a", { value: i, writable: false }); return o; }));
  out.push(frozen(4, function (i) { var o = {}; o.a = i; Object.preventExtensions(o); return o; }));
  out.push(frozen(4, function (i) { var o = {}; var v = i; Object.defineProperty(o, "a", { get: function () { return v; }, set: function (x) { v = x * 2; } }); return o; }));
  var log = [];
  Object.defineProperty(Object.prototype, "c", { set: function (x) { log.push("set c " + x); }, get: function () { return "protoC"; }, configurable: true });
  out.push(run(16, "p"), log.length + ":" + log.slice(0, 2).join(","));
  delete Object.prototype.c;
  Object.prototype.b = "inheritedB";
  out.push(run(16, "q"));
  delete Object.prototype.b;
  out.push(run(16, "r"));
}
var s = 0, j;
for (j = 0; j < keep.length; j++) s += String(sum(keep[j])).length + (keep[j].f17 ? keep[j].f0 : 0);
out.push(keep.length, s, map.size, sum(map.get(9)), gl && sum(gl));
(typeof print === "function" ? print : console.log)(out.join("\n"));
JS
one yo "$(cat <<'EXP'
3000/t/s2999/2999/7
4591500
100,1;101,1;102,1;103,1;
defined;2,undefined;3,undefined;
0,1;1,1;2,1;3,1;
fined;102,undefined;103,undefined;
200,1;202,1;204,1;206,1;
16/p/protoC/15/7
8:set c s2,set c s3
16/q/s15/15/7
16/r/s15/15/7
18
3517
6
10/r/undefined/undefined/1
12/s11/s11/undefined/3
EXP
)" 'q2_new_obj(ctx'
exit $fail
