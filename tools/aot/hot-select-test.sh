#!/bin/bash
#
# hot-select-test.sh -- qjsaot --min-calls / --min-loop-iters.
#
# A function is hot when the profile saw it called at least --min-calls times
# or saw one of its loops run --min-loop-iters iterations, and every hot
# function is compiled. Here `called` runs 2000 times, `looping` runs once with
# a 5000-iteration loop, and `rare` runs 10 times: with both thresholds at
# 1000, the unit must compile `called` and `looping` and not `rare`.
#
#   tools/aot/hot-select-test.sh <qjsaot> <qjsc> <run-prof> [workdir]
#   qjsc: register-VM qjsc (--aot-input); run-prof: a QJS_AOT_PROFILE=1 runner of qjsc bytecode.
set -u
gen=$1; qjsc=$2; prof=$3
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${4:-$ROOT/.local/scratch/hot-select-test}
mkdir -p "$W"
cat > "$W/p.js" <<'JS'
function called(n) { return (n * 7) & 15; }
function looping() { var s = 0; for (var k = 0; k < 5000; k++) s += k & 3; return s; }
function rare(n) { var s = 0; for (var k = 0; k < 20; k++) s += n ^ k; return s; }
var t = 0;
for (var i = 0; i < 2000; i++) t += called(i);
t += looping();
for (var j = 0; j < 10; j++) t += rare(j);
JS
"$qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --list-functions "$W/fns.txt" "$W/p.bc" || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1000 --min-loop-iters 1000 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
fail=0
for want in called:1 looping:1 rare:0; do
  name=${want%:*}; expect=${want#*:}
  d=$(awk -v n="$name" '$5 == n {print $1}' "$W/fns.txt")
  [ -n "$d" ] || { echo "FAIL no function $name"; fail=1; continue; }
  # a compiled function has a body; a call site may name any callee's entry
  # under #ifdef, compiled or not
  if grep -q "^E_TEXT static JSValue aot_f_$d(" "$W/u.c"; then got=1; else got=0; fi
  if [ "$got" = "$expect" ]; then echo "ok   $name compiled=$got"; else echo "FAIL $name compiled=$got, want $expect"; fail=1; fi
done
exit $fail
