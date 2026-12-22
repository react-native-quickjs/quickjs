#!/bin/bash
#
# region-named-ctor-test.sh -- `new C(...)` called out of line constructs the class the expression names, not a global that has the same name.
#
# The classes have more fields than a region builds itself, so each construct is a call of the engine. One is held in a closure variable, one in a field of a global object; a global of the same
# name holds another class. A third is a global itself.
#
#   tools/aot/region-named-ctor-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-named-ctor-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
fields() { for i in $(seq 1 40); do printf 'this.f%d = k + %d; ' "$i" "$1"; done; }
cat > "$W/p.js" <<JS
function Wide(k) { $(fields 1000) }
function Deep(k) { $(fields 2000) }
function Glob(k) { $(fields 3) }
function look(o, d) { return d > 0 ? look(o, d - 1) : o.f1 + o.f40; }   /* out of line: it calls itself */
var NS = { Deep: function (k) { $(fields 2) } };
var cell = (function () {
  function Wide(k) { $(fields 1) }
  return function (n) { var s = 0, i, o; for (i = 0; i < n; i++) { o = new Wide(i); s = (s + look(o, 1)) | 0; } return s; };
})();
function path(n) { var s = 0, i, o; for (i = 0; i < n; i++) { o = new NS.Deep(i); s = (s + look(o, 1)) | 0; } return s; }
function glob(n) { var s = 0, i, o; for (i = 0; i < n; i++) { o = new Glob(i); s = (s + look(o, 1)) | 0; } return s; }
var out = [], j, a = 0, b = 0, c = 0;
for (j = 0; j < 300; j++) { a = (a + cell(20)) | 0; b = (b + path(20)) | 0; c = (c + glob(20)) | 0; }
new Wide(1); new Deep(1);
globalThis.result = a * 7 + b * 11 + c * 13;
print(a, b, c);
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q "new Wide(...) at pc" "$W/u.c" || { echo "FAIL no region calls the closure's class out of line"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "PASS region-named-ctor-test: $(head -1 "$W/plain.txt")"; else echo "FAIL region-named-ctor-test"; diff "$W/plain.txt" "$W/aot.txt"; exit 1; fi
