#!/bin/bash
#
# prof-dump-test.sh -- an embedder enables the AOT profiler and dumps it while
# the program runs (JS_AotProfileEnable, JS_AotProfileDump). Builds
# prof-dump-test.c and the register-VM qjsc against the profiling engine,
# compiles a program to bytecode, and runs the checks in prof-dump-test.c.
#
#   tools/aot/prof-dump-test.sh [workdir]   (default .local/scratch/prof-dump-test)
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${1:-$ROOT/.local/scratch/prof-dump-test}
mkdir -p "$W"
CF="-std=gnu11 -D_GNU_SOURCE -O1 -DQJS_REGVM=1 -DQJS_AOT_PROFILE=1 -I$S"
ENG="$S/quickjs.c $S/libregexp.c $S/libunicode.c $S/dtoa.c"
for u in $ENG; do
  o=$W/$(basename "$u" .c).o
  [ "$o" -nt "$u" ] && [ "$o" -nt "$S/quickjs.h" ] || clang $CF -c "$u" -o "$o" || exit 2
done
OBJ="$W/quickjs.o $W/libregexp.o $W/libunicode.o $W/dtoa.o -lm -lpthread"
clang $CF "$ROOT/tools/aot/prof-dump-test.c" $OBJ -o "$W/prof-dump-test" || exit 2
clang $CF "$ROOT/tools/bytecode/qjsc.c" $OBJ -o "$W/qjsc" || exit 2
cat > "$W/p.js" <<'JS'
function hot(n) { var s = 0; for (var k = 0; k < 50; k++) s += (n * k) & 7; return s; }
JS
"$W/qjsc" "$W/p.js" "$W/p.bc" > /dev/null || exit 2
env -u QJS_AOT_PROFILE_OUT "$W/prof-dump-test" "$W/p.bc" "$W" 2> "$W/stderr.txt"
rc=$?
if [ -s "$W/stderr.txt" ]; then echo "FAIL teardown wrote to stderr: $(head -c 200 "$W/stderr.txt")"; rc=1; fi
exit $rc
