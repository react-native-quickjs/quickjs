#!/bin/bash
#
# nursery-slot-store-test.sh -- a store into a slot of a nursery cell promotes the cell that owns the slot.
#
# A nursery chunk is reused for cells of another size without being cleared, so the unwritten tail
# slots of a cell can hold the image of a dead cell of the chunk's earlier use. Finding the owner of
# a slot by searching backwards for something that looks like a cell matched such an image, read a
# garbage site index from it and wrote outside the site table. The owner is now computed from the
# chunk's cell stride. The rows below are parsers that crashed the engine with the search; the
# runs must finish and print a score.
#
#   tools/aot/nursery-slot-store-test.sh <bind-dir> [workdir]
#   bind-dir: the objects tools/aot/shared-bind-test.sh builds.
set -u
B=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/nursery-slot-store-test}
J=$ROOT/tools/benchmark/jetstream3
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -I$ROOT/tools/benchmark -w"
[ -d "$J/JetStream/workloads" ] || { echo "skip: JetStream submodule not checked out"; exit 0; }
clang $CF "$ROOT/tools/benchmark/qjs-bench.c" "$B/plain.o" $L -o "$W/bench" || exit 2
fail=0
cd "$J/JetStream" || exit 2
for row in acorn-wtb espree-wtb babel-wtb typescript-lib; do
  timeout 900 "$W/bench" --shell "$J/shell-qjs.js" -- --js3-assets="$J/build/assets" --no-prefetch \
    --iteration-count=2 --worst-case-count=1 --test="$row" > "$W/$row.out" 2>&1
  rc=$?
  if [ $rc -eq 0 ] && grep -q '^Overall Score' "$W/$row.out"; then
    echo "ok   $row"
  else
    echo "FAIL $row (exit $rc)"; fail=1
  fi
done
exit $fail
