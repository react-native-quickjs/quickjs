#!/bin/bash
#
# A callee whose only frame variable is the elided `arguments` slot is copied into its caller: `arguments.length` is the site's
# argument count and `arguments[i]` one of the site's arguments, picked by the index; any other index (out of range, past the
# arguments a copy holds, not an int) leaves. Callees that write a parameter are not copied (strict `arguments` would differ from
# the parameter). Trained on ints, then run with doubles, strings, objects, many arguments and indexed properties on
# Object.prototype: the compiled results must equal the interpreter's and node's (recorded below).
#
#   tools/aot/arguments-copy-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/arguments-copy-test}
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
cat > "$W/av.js" <<'JS'
var TRAIN = false;
function sum(a, b) {
  var n = arguments.length - 2, s = 0, i;
  if (n === 1) s = arguments[2];
  else if (n > 1) for (i = 0; i < n; i++) s += arguments[i + 2];
  return s + a + b;
}
function strictSum(a) { "use strict"; var s = 0, i; for (i = 0; i < arguments.length; i++) s += arguments[i]; return s * 10 + a; }
function pick(a, k) { return arguments[k]; }
function cnt() { return arguments.length; }
function writer(a, b) { a = 100; return arguments[0] + arguments.length; }
function swriter(a, b) { "use strict"; a = 100; return arguments[0] + arguments.length; }
var obj = { base: 7, m: function (x) { var t = this.base, i; for (i = 1; i < arguments.length; i++) t += arguments[i]; return t + x; } };
function r1(N, v) { var h = 0, i; for (i = 0; i < N; i++) h = (h + sum(i, 1) + sum(i, 2, 3)) | 0; return h; }
function r2(N, v) { var h = 0, i; for (i = 0; i < N; i++) { if (i % 3 === 1) h ^= i; h = (h + sum(i, v, 3, 4, 5)) | 0; } return h; }
function r3(N, v) { var h = 0, i; for (i = 0; i < N; i++) { if (i % 3 === 1) h ^= i; h = (h + strictSum(i, 1, 2)) | 0; } return h; }
function r4(N, v) { var h = 0, i; for (i = 0; i < N; i++) { if (i % 3 === 1) h ^= i; h = (h + pick(i, v, 2) + pick(i, 1, 2)) | 0; } return h; }
function r5(N, v) { var h = 0, i; for (i = 0; i < N; i++) h = (h + obj.m(i, 1, v)) | 0; return h; }
function r6(N, v) { var h = 0, i; for (i = 0; i < N; i++) { if (i % 3 === 1) h ^= i; h = (h + sum(i, 2, 3, 4, 5, 6, 7, 8, 9, v, 11, 12, 13)) | 0; } return h; }
function r7(N, v) { var h = 0, i; for (i = 0; i < N; i++) h = (h + writer(i, v) + swriter(i, 1) + cnt(1, v)) | 0; return h; }
function run(N, v) { return [r1(N, v), r2(N, v), r3(N, v), r4(N, v), r5(N, v), r6(N, v), r7(N, v)].join(":"); }
var out = [];
out.push(run(TRAIN ? 200000 : 300, 2));
if (!TRAIN) {
  out.push(pick(1, 0), pick(1, 1), pick(1, 5), pick(1, -1), pick(1, "1"), pick(1, 1.5), pick("a", 2, "z"));
  out.push(sum(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13), sum(1), sum(), cnt(), cnt(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11));
  out.push(sum(1.5, "x", 3), sum(1, 2, {}), strictSum(1, 2.5, "q"), obj.m(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12));
  out.push(writer(1, 2), swriter(1, 2), writer(1));
  Object.prototype[5] = "proto5"; Object.prototype[1] = "proto1";
  out.push(pick(1, 5), pick(1, 6), pick(9));
  delete Object.prototype[5]; delete Object.prototype[1];
  out.push(pick(1, 5), pick(9));
  out.push(run(50, 1.5), run(50, "s"), run(5, {}));
  Object.prototype[3] = "p3"; out.push(run(3, 2)); delete Object.prototype[3];
}
print(out.join(","));
JS
one av '91500:49584:501300:1320:47850:69512:76650,1,1,,,1,,z,91,NaN,NaN,0,11,4.5x,[object Object]12,NaN,85,102,3,101,proto5,,,,,2750:1802:14792:0:1675:5074:6525,2750:0:14792:0:0:0:6525,50:0:265:0:0:0:540,24:46:124:8:33:250:321' 'switch (Q2_FORCE_MISS'
exit $fail
