#!/bin/bash
#
# private-ctor-inline-test.sh -- a constructor with private fields and private methods, compiled into
# its caller, builds the object.
#
# Defining a private field or adding a private-method brand calls an engine stub with the running
# function's bytecode. A body compiled into its caller has no frame record to read it from, so the
# generated C named a variable that did not exist and clang rejected the unit. The unit must compile,
# and the compiled run must print what the plain run prints.
#
#   tools/aot/private-ctor-inline-test.sh <qjsaot> <bind-dir> [workdir]
#   bind-dir: the objects tools/aot/shared-bind-test.sh builds (qjsc, run-prof, run.c, eng.o, plain.o and the support objects).
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/private-ctor-inline-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
class Fields { #x; #y = 5; static #n = 0; constructor(x) { this.#x = x; Fields.#n++; } sum() { return this.#x + this.#y; } static n() { return Fields.#n; } }
class Methods { #v; constructor(v) { this.#v = v; } #twice() { return this.#v * 2; } get() { return this.#twice() + 1; } }
function run(n) {
  var t = 0, i, f, m;
  for (i = 0; i < n; i++) { f = new Fields(i); m = new Methods(i); t = (t + f.sum() + m.get()) | 0; }
  return t + Fields.n();
}
globalThis.result = run(5000);
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" 2> "$W/cc.err" || { echo "FAIL generated C does not compile"; head -5 "$W/cc.err"; exit 1; }
clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   private constructor: result $(cat "$W/plain.txt")"
else
  echo "FAIL compiled output differs"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1
fi
