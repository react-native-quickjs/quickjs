#!/bin/bash
#
# plain-call-digest-test.sh -- a function expanded at a plain call through a global path runs only while the path holds that function.
#
# The unit is compiled from a program whose global function (and one in a field of a global object) does nothing; the program that runs has the same code around the calls and other functions
# there, as when code made at run time replaces a function before the compiled code first runs. The compiled run must print what the plain run prints.
#
#   tools/aot/plain-call-digest-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/plain-call-digest-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/train.js" <<'JS'
var hook = function (o, f) { return f ? 1 : 0; };
var NS = { hook: function (o, f) { return f ? 2 : 0; } };
var objs = [{ v: 1 }, { v: 2 }, { v: 3 }, { v: 4 }];
function a(n) { var s = 0, i, o; for (i = 0; i < n; i++) { o = objs[i & 3]; hook(o, i % 50 === 49); s = (s + o.v) | 0; } return s; }
function b(n) { var s = 0, i, o; for (i = 0; i < n; i++) { o = objs[i & 3]; NS.hook(o, i % 50 === 49); s = (s + o.v) | 0; } return s; }
var x = 0, y = 0, j;
for (j = 0; j < 400; j++) { x = (x + a(100)) | 0; y = (y + b(100)) | 0; }
globalThis.result = x * 3 + y;
print(x, y);
JS
sed 's/^var hook = .*/var hook = function (o, f) { if (f) o.v += 1000; };/; s/^var NS = .*/var NS = { hook: function (o, f) { if (f) o.v += 70000; } };/' "$W/train.js" > "$W/p.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q "hook() inlined at pc" "$W/u.c" || { echo "FAIL no region expands the global function"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "PASS plain-call-digest-test: $(head -1 "$W/plain.txt")"; else echo "FAIL plain-call-digest-test"; diff "$W/plain.txt" "$W/aot.txt"; exit 1; fi
