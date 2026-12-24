#!/bin/bash
#
# loop-interrupt-test.sh -- a compiled loop that runs for long can be interrupted, whatever its shape.
#
# The profile sees every loop end soon. The compiled run then makes one of them long or endless, and the host's interrupt handler asks to stop after
# a moment: the script must end with the interrupt, in the plain run and in the compiled one.
#
#   tools/aot/loop-interrupt-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/loop-interrupt-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the host: MODE is the number in the environment, the handler stops the script after 300 ms
sed -e 's/^int main(int argc, char \*\*argv)/#include <time.h>\nstatic double now_(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, \&t); return t.tv_sec + t.tv_nsec * 1e-9; }\nstatic double t0_;\nstatic int stop_(JSContext *c, void *o) { return now_() - t0_ > 0.3; }\n&/' \
    -e '0,/ctx = JS_NewContext(rt);/s//ctx = JS_NewContext(rt);\n    { JSValue g_ = JS_GetGlobalObject(ctx); JS_SetPropertyStr(ctx, g_, "MODE", JS_NewInt32(ctx, atoi(getenv("MODE") ? getenv("MODE") : "0"))); JS_FreeValue(ctx, g_); t0_ = now_(); if (getenv("MODE")) JS_SetInterruptHandler(rt, stop_, NULL); }/' "$B/run.c" > "$W/run.c"
grep -q 'JS_SetInterruptHandler(rt, stop_' "$W/run.c" || { echo "SKIP: the host's source changed"; exit 2; }
cat > "$W/t.js" <<'E'
const MODE_ = globalThis.MODE | 0;
const small = new Int32Array(64).fill(1), sd = new Int32Array(64), plain = Array.from({ length: 64 }, () => 1);
const N = MODE_ ? 200000 : 64, big = new Int32Array(N).fill(1), bd = new Int32Array(N), bp = Array.from({ length: N }, () => 1);
// two counted loops, one in the other, both bounded by the array
function nested(d, x, n) { let s = 0; for (let i = 0; i < n; i++) { d[i] = x[i]; for (let j = 0; j < n; j++) s = (s + x[j] * i) | 0; } return s; }
function nested3(d, x, n) { let s = 0; for (let i = 0; i < n; i++) { const a = x[i]; for (let j = 0; j < n; j++) s = (s + x[j] * a) | 0; d[i] = s; } return s; }
// a counted loop in an endless one
function around(d, x, n, k) { let s = 0; while (k !== 0) { for (let i = 0; i < n; i++) { d[i] = x[i]; } s = (s + d[0]) | 0; k = (k - 1) | 0; } return s; }
// the test is behind the body
function behind(x, k) { let s = 0; do { s = (s + x[k & 63]) | 0; k = (k - 1) | 0; } while (k !== 0); return s; }
function never(x, stop) { let s = 0, i = 0; do { s = (s + x[i & 63]) | 0; i = (i + 1) & 63; } while (i !== stop); return s; }
// the same in functions that are compiled into a loop of their caller
function sum(x, n) { let s = 0; for (let i = 0; i < n; i++) s = (s + x[i]) | 0; return s; }
function calls(x, n, m) { let s = 0; for (let i = 0; i < m; i++) s = (s + sum(x, n)) | 0; return s; }
function callsBehind(x, stop, m) { let s = 0; for (let i = 0; i < m; i++) s = (s + never(x, stop)) | 0; return s; }
let r = 0;
if (MODE_ === 0) for (let k = 0; k < 400; k++) {
    r += nested(sd, small, 64) + nested3(sd, small, 64) + nested(plain, plain, 64) + around(sd, small, 64, 4) + behind(small, 100) + never(small, 40) + calls(small, 64, 30) + calls(plain, 64, 30) + callsBehind(small, 40, 20);
}
if (MODE_ === 1) r = nested(bd, big, N);
if (MODE_ === 2) r = nested3(bd, big, N);
if (MODE_ === 3) r = nested(bp, bp, N);
if (MODE_ === 4) r = around(bd, big, N, -1);
if (MODE_ === 5) r = behind(small, -1);
if (MODE_ === 6) r = never(small, 64);
if (MODE_ === 7) r = calls(big, N, 1000000);
if (MODE_ === 8) r = calls(bp, N, 1000000);
if (MODE_ === 9) r = callsBehind(small, 64, 5);
print("ended " + r);
E
sed -i 's/^print(.*$/globalThis.result = "ended " + r; result;/' "$W/t.js"
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off "$W/run.c" "$B/eng.o" "$W/u.c" $L -o "$W/run-aot" || exit 2
bad=0
for m in 1 2 3 4 5 6 7 8 9; do
  for x in plain aot; do
    s=$(date +%s%N)
    MODE=$m timeout 10 "$W/run-$x" "$W/t.bc" > "$W/$x.$m.txt" 2>&1; rc=$?
    ms=$(( ($(date +%s%N) - s) / 1000000 ))
    [ $rc != 124 ] && [ $ms -lt 3000 ] && grep -q interrupted "$W/$x.$m.txt" || { echo "FAIL loop $m, $x run: $ms ms, exit $rc, $(head -1 "$W/$x.$m.txt" | cut -c1-100)"; bad=1; }
  done
done
[ $bad = 0 ] || exit 1
echo "ok loop interrupt"
