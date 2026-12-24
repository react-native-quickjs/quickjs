#!/bin/bash
#
# A closure the function makes and only calls through copies of it (passed to a copied helper that calls it) is not made: its copy
# reads the captured arguments from the function's own values. Trained on numbers, then run with a captured field that turns into a
# string or a float, so the closure's copy leaves (a resumed copy, which then needs the closure made) and a store follows the call; a
# closure called twice, and one whose function has an arguments object (not virtual): the compiled results must equal the
# interpreter's and node's.
#
#   tools/aot/virtual-closure-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/virtual-closure-test}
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
cat > "$W/vc.js" <<'JS'
var TRAIN = false;
var slots = [null, null, null, null, null, null, null, null], log = [];
function memo(create, k) {
  var cell = { v: null, k: k };
  slots[k & 7] = cell;
  var v = create();
  cell.v = v;
  return v;
}
function memo3(create, k) {
  var cell = { v: null, k: k };
  var v = create();
  cell.v = v;
  return v;
}
function twice(create) { return create() + create(); }
function Comp(props) {
  return memo(function () { return props.a * 3 + props.b; }, props.k);
}
function Comp2(props, n) {
  return twice(function () { return props.a + n; });
}
function Comp3(props) {
  var r = memo3(function () { return props.a - arguments.length; }, props.k);
  return r + arguments.length;
}
function run(n, odd) {
  var i, h = 0, p, r;
  for (i = 0; i < n; i++) {
    p = { a: i & 255, b: 1, k: i };
    if (odd && (i & 31) === 7) p.a = "s" + i;
    if (odd && (i & 63) === 9) p.b = 2.5;
    r = Comp(p);
    h = (h * 31 + (typeof r === "number" ? r : r.length)) | 0;
    r = Comp2(p, i & 3);
    h = (h * 31 + (typeof r === "number" ? r : r.length)) | 0;
    r = Comp3(p);
    h = (h * 31 + (typeof r === "number" ? r : r.length)) | 0;
  }
  var s = "";
  for (i = 0; i < 8; i++) s += slots[i].k + ":" + slots[i].v + ",";
  return h + " " + s;
}
var N = TRAIN ? 30000 : 3000, out = [];
out.push(run(N, false), run(N, !TRAIN));
(typeof print === "function" ? print : console.log)(out.join("\n"));
JS
one vc "$(cat <<'EXP'
2143428608 2992:529,2993:532,2994:535,2995:538,2996:541,2997:544,2998:547,2999:550,
141342720 2992:529,2993:532,2994:535,2995:538,2996:541,2997:544,2998:547,2999:550,
EXP
)" 'nco_1 = (JSObject \*)(void \*)vco_0;'
exit $fail
