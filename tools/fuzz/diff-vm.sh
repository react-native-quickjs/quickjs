#!/bin/bash
# diff-vm.sh SEED WORK : one VM differential round on a gen-vm.mjs program. Every mode must print what the stack
# interpreter prints: the register VM (optimising and fast compile), the Debug builds of both (engine assertions on),
# the GC stress builds (with and without QJS_GC_STRESS_POLL), and each VM running its own qjsc bytecode of the program.
# Node runs the same program as a reference for bugs both VMs share (approximated math compared to within 4 ulp); a node difference is reported apart (exit 2),
# since node may differ for reasons outside the engine. Exit 0 = all equal, 1 = VM modes differ, 2 = node only,
# 3 = the program is a syntax error everywhere (a generator slip).
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CK=${CK:-$ROOT/.local/scratch/ck}
seed=$1; W=$2/s$seed; mkdir -p "$W"
export TMPDIR=$ROOT/.local/scratch/tmp TZ=UTC; mkdir -p "$TMPDIR"
node $ROOT/tools/fuzz/gen-vm.mjs $seed "$W/p.js" || exit 9
run() { # label binary args... : stdout plus the exit class
  local lab=$1; shift
  timeout ${RUN_TIMEOUT:-30} "$@" > "$W/$lab.out" 2> "$W/$lab.err"; local rc=$?
  [ $rc -ge 124 ] && echo "TIMEOUT/CRASH rc=$rc" >> "$W/$lab.out"
  [ $rc -ne 0 ] && [ $rc -lt 124 ] && echo "EXIT-NONZERO" >> "$W/$lab.out"
}
bad=0
cmpm() { cmp -s "$W/stack.out" "$W/$1.out" || { echo "seed $seed: $1 differs from stack"; bad=1; }; }
run stack $CK/stack-rel/tests/qjs-run "$W/p.js"
run reg   $CK/reg-rel/tests/qjs-run --optimize-compile "$W/p.js"; cmpm reg
run regf  $CK/reg-rel/tests/qjs-run "$W/p.js"; cmpm regf
for v in stack-dbg reg-dbg; do
  [ -x "$CK/$v/tests/qjs-run" ] || continue
  run $v "$CK/$v/tests/qjs-run" --optimize-compile "$W/p.js"; cmpm $v
  # bytecode: the Debug build's qjsc serialises, the Release build of the same VM loads and runs it
  if "$CK/$v/qjsc" "$W/p.js" "$W/$v.bc" > /dev/null 2> "$W/$v.qjsc.err"; then
    rel=${v%-dbg}-rel; run ${v%-dbg}-bc "$CK/$rel/tests/qjs-run" "$W/$v.bc"; cmpm ${v%-dbg}-bc
  else
    echo "seed $seed: $v qjsc failed: $(head -1 $W/$v.qjsc.err)"; bad=1
  fi
done
for v in stack-gcs reg-gcs; do
  [ -x "$CK/$v/tests/qjs-run" ] || continue
  run $v "$CK/$v/tests/qjs-run" --optimize-compile "$W/p.js"; cmpm $v
  QJS_GC_STRESS_POLL=1 run ${v}p "$CK/$v/tests/qjs-run" --optimize-compile "$W/p.js"; cmpm ${v}p
done
# Node takes QuickJS's value for an approximated math result within 4 ulp of its own (tools/fuzz/node-ap.js).
run node node $ROOT/tools/fuzz/node-ap.js "$W/p.js" "$W/stack.out"
# A program every engine rejects is a generator slip, not a finding: it is kept apart (exit 3).
if grep -q "^uncaught: SyntaxError" "$W/stack.err" && grep -q "SyntaxError" "$W/node.err"; then echo "seed $seed: generator wrote a syntax error"; exit 3; fi
if [ $bad = 0 ] && ! cmp -s "$W/stack.out" "$W/node.out"; then echo "seed $seed: node differs from stack"; bad=2; fi
[ $bad = 0 ] && [ -z "$KEEP" ] && rm -rf "$W"
exit $bad
