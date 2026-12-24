#!/bin/bash
#
# typeof answers are predefined string atoms, loaded without a type test, and two different string atoms compare unequal without
# their bytes being read. Atom strings meet equal strings built at run time (not atoms), wide strings and every typeof answer: the
# compiled results must equal the interpreter's and node's (recorded below).
#
#   tools/aot/typeof-atom-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/typeof-atom-test}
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
cat > "$W/ta.js" <<'JS'
var TRAIN = false;
function kind(v) {
  if (typeof v === "object") return v === null ? 1 : 2;
  if (typeof v === "string") return 3;
  if (typeof v === "function") return 4;
  if (typeof v === "number") return 5;
  if (typeof v === "undefined") return 6;
  if (typeof v !== "boolean") return 7;
  return 8;
}
function same(a, b) { return (a === b ? 1 : 0) + (a == b ? 2 : 0) + (a !== b ? 4 : 0); }
var vals = ["a", 3, null, {}, [1], undefined, true, 2.5, function () {}, "", 10n, Symbol("s")];
var keys = Object.keys({ alpha: 1, beta: 2, gamma: 3 });
var out = [], h = 0, i;
for (i = 0; i < 400; i++) { h += kind(vals[i % 12]); h += same(keys[i % 3], keys[(i + 1) % 3]); h += same(typeof vals[i % 12], "number"); }
out.push(h);
if (!TRAIN) {
  var built = ["al", "pha"].join(""), tb = "obj" + "ect".slice(0);
  out.push(same(keys[0], built), same(built, keys[0]), same(keys[0], "alpha"), same(keys[1], "gamma"));
  out.push(same(typeof {}, tb), same(tb, typeof {}), same(typeof 1, tb), same(typeof "x", "str" + "ing"));
  out.push(same("été", ["é", "té"].join("")), same(keys[2], "gam" + "ma"), same("gamma", "gamma"));
  for (i = 0; i < 12; i++) out.push(kind(vals[i]));
  out.push(typeof document, typeof 10n === "bigint", typeof Symbol() === "symbol");
}
print(out.join(","));
JS
one ta '4893,3,3,3,4,3,3,4,3,3,3,3,3,5,1,2,2,6,8,5,4,3,7,7,undefined,true,true' 'q2_atom_str_pre'
exit $fail
