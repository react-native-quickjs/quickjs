#!/bin/bash
# diff.sh SEED WORK : one differential round. Modes: stack interpreter, register interpreter, the GC stress builds of both
# (when built: tools/fuzz/build-refs.sh; each with and without QJS_GC_STRESS_POLL), the register VM with its compiler
# (jit-rel), compiling on a thread of its own as an app does and at once. Exit 0 = all outputs equal.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CK=${CK:-$ROOT/.local/scratch/ck}
seed=$1; W=$2/s$seed; mkdir -p "$W"
for v in stack-rel reg-rel; do  # the two reference interpreters: Release CMake builds (reg-rel with -DQJS_REGVM=ON), target qjs-run
  [ -x "$CK/$v/tests/qjs-run" ] || { echo "diff.sh: no $CK/$v/tests/qjs-run; build it first" >&2; exit 8; }
done
export TMPDIR=$ROOT/.local/scratch/tmp; mkdir -p "$TMPDIR"
node $ROOT/tools/fuzz/gen.mjs $seed "$W/g" || exit 9
run() { # label binary args... : stdout plus the exit class
  local lab=$1; shift
  timeout ${RUN_TIMEOUT:-30} "$@" > "$W/$lab.out" 2> "$W/$lab.err"; local rc=$?
  [ $rc -ge 124 ] && echo "TIMEOUT/CRASH rc=$rc" >> "$W/$lab.out"
  [ $rc -ne 0 ] && [ $rc -lt 124 ] && echo "EXIT-NONZERO" >> "$W/$lab.out"
}
# The register VM compiles the source with the optimising compiler (reg) and with the fast compile mode (regf).
run stack $CK/stack-rel/tests/qjs-run "$W/g/run.js"
run reg   $CK/reg-rel/tests/qjs-run --optimize-compile "$W/g/run.js"
run regf  $CK/reg-rel/tests/qjs-run "$W/g/run.js"
bad=0
cmpm() { cmp -s "$W/stack.out" "$W/$1.out" || { echo "seed $seed: $1 differs from stack"; bad=1; }; }
cmpm reg; cmpm regf
# GC stress: a missed young root aborts (an exit class the stack run does not have) instead of corrupting a later value
for v in stack-gcs reg-gcs; do
  [ -x "$CK/$v/tests/qjs-run" ] || continue
  run $v "$CK/$v/tests/qjs-run" --optimize-compile "$W/g/run.js"; cmpm $v
  QJS_GC_STRESS_POLL=1 run ${v}p "$CK/$v/tests/qjs-run" --optimize-compile "$W/g/run.js"; cmpm ${v}p
done
J=$CK/jit-rel/tests/qjs-run
if [ -x "$J" ]; then
  run jit "$J" "$W/g/run.js"; cmpm jit
  QJS_JIT_SYNC=1 QJS_JIT_EXIT_EVERY=${EXIT_EVERY:-101} run jits "$J" "$W/g/run.js"; cmpm jits
fi
[ $bad = 0 ] && [ -z "$KEEP" ] && rm -rf "$W"
exit $bad
