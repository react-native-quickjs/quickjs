#!/bin/bash
#
# multi-ctx-global-test.sh -- a compiled site that reads and writes a global binding sees the binding of the context it runs in.
#
# The same compiled code runs in a context, in a second context of the runtime whose global has other values, and in a context made after the first
# was freed (possibly at its address): each must print what the plain run prints.
#
#   tools/aot/multi-ctx-global-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/multi-ctx-global-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var gA = typeof seed === 'number' ? seed : 1, gB = 0, gC = 0;
function s2(x) { gC = (gC + x + gA) | 0; return gC; }
function s1(x) { gB = (gB + 1) | 0; gA = (gA + s2(x)) | 0; return gA + gB; }
function drive(n) { var h = 0, i; for (i = 0; i < n; i++) h = (h + s1(i & 15)) | 0; return h; }
globalThis.result = drive(20000);
JS
cat > "$W/main.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include "quickjs.h"
static uint8_t *rd(const char *p, long *n) { FILE *f = fopen(p, "rb"); uint8_t *b; fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET); b = malloc(*n); if (fread(b, 1, *n, f) != (size_t)*n) exit(2); fclose(f); return b; }
static int run(JSRuntime *rt, JSContext *ctx, const uint8_t *b, long n, int seed) {
  JSValue g = JS_GetGlobalObject(ctx), v; int32_t r = -1;
  if (seed >= 0) JS_SetPropertyStr(ctx, g, "seed", JS_NewInt32(ctx, seed));
  v = JS_ReadObject(ctx, b + 12, n - 12, JS_READ_OBJ_BYTECODE);
  v = JS_EvalFunction(ctx, v);
  if (JS_IsException(v)) exit(1);
  JS_FreeValue(ctx, v);
  v = JS_GetPropertyStr(ctx, g, "result"); JS_ToInt32(ctx, &r, v); JS_FreeValue(ctx, v); JS_FreeValue(ctx, g);
  return r;
}
int main(int argc, char **argv) {
  long n; uint8_t *b = rd(argv[1], &n); int k;
  JSRuntime *rt = JS_NewRuntime();
  JSContext *a = JS_NewContext(rt), *c;
  printf("%d\n", run(rt, a, b, n, -1));
  c = JS_NewContext(rt);
  printf("%d\n", run(rt, c, b, n, 7));
  printf("%d\n", run(rt, a, b, n, 3));
  JS_FreeContext(c); JS_FreeContext(a);
  for (k = 0; k < 3; k++) { a = JS_NewContext(rt); printf("%d\n", run(rt, a, b, n, k * 5 + 2)); JS_FreeContext(a); }
  JS_FreeRuntime(rt);
  return 0;
}
C
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF -I"$S" "$W/main.c" $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -I"$S" -DQJS_AOT=1 "$W/main.c" $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
grep -q -e "Q2_GSITE_GET(ctx," -e "rggs_" "$W/u.c" || { echo "FAIL no region site compiled"; exit 1; }
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   global binding sites across contexts: $(tr '\n' ' ' < "$W/plain.txt")"
else
  echo "FAIL global binding sites across contexts"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
