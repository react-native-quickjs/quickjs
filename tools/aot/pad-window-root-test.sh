#!/bin/bash
#
# An inlined body that calls a function with fewer arguments than its formals publishes a window padded to the formal
# count, through the record of the frameless body it is inlined into. The padding slots were written only on the
# compiled-callee path; the engine-call path (a callee the profile does not name: the site sees five) published the same
# range with those slots unwritten, and a root scan read whatever the C stack held there. The outermost frameless body is
# a map callback, entered from the engine. The unit is built with QJS_AOT_RANGE_CHECK, which traps when a published slot
# is unwritten.
#
# Checks stack VM, register VM, and AOT (range-checked).
#
#   tools/aot/pad-window-root-test.sh <qjsaot> [workdir]
set -euo pipefail
gen=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/pad-window-root-test}
mkdir -p "$W"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S -w"

cat > "$W/repro.js" <<'JS'
function leaf0(a, b) { return (b === undefined ? 1 : 2) + (a & 3); }
function leaf1(a, b) { return (b === undefined ? 10 : 20) + (a & 1); }
function leaf2(a, b) { return (b === undefined ? 100 : 200) + (a & 7); }
function leaf3(a, b) { return (b === undefined ? 1000 : 2000) + (a & 15); }
function leaf4(a, b) { return (b === undefined ? 5 : 6) + (a & 31); }
var leaves = [leaf0, leaf1, leaf2, leaf3, leaf4];
function make() {
  var K = leaf0;
  function setK(g) { K = g; }
  function mid(x) { return K(x) | 0; }
  function outer(x) { return mid(x) + 1; }
  return { setK: setK, outer: outer };
}

var M = make();
function step(m, i) { m.setK(leaves[i % 5]); return m.outer(i) + 1; }
function each(i) { return step(M, i); }

function run() {
  var idx = [];
  for (var i = 0; i < 1000; i++) idx.push(i);
  var s = 0;
  for (var r = 0; r < 50; r++) {
    var out = idx.map(each);
    for (var j = 0; j < out.length; j++) s += out[j];
  }
  return s;
}

print(run());
JS

cat > "$W/run.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include "quickjs.h"
static JSValue js_print(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  for (int i = 0; i < argc; i++) {
    const char *s = JS_ToCString(ctx, argv[i]);
    if (!s) return JS_EXCEPTION;
    fputs(s, stdout);
    JS_FreeCString(ctx, s);
  }
  fputc('\n', stdout);
  return JS_UNDEFINED;
}
int main(int argc, char **argv) {
  FILE *f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 2; }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = malloc((size_t)sz);
  if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) return 2;
  fclose(f);
  JSRuntime *rt = JS_NewRuntime();
  JSContext *ctx = JS_NewContext(rt);
  JSValue g = JS_GetGlobalObject(ctx);
  JS_SetPropertyStr(ctx, g, "print", JS_NewCFunction(ctx, js_print, "print", 1));
  JS_FreeValue(ctx, g);
  size_t off = (sz > 12 && buf[0] == 'N' && buf[1] == 'S' && buf[2] == 'B' && buf[3] == 'C') ? 12 : 0;
  JSValue obj = JS_ReadObject(ctx, buf + off, (size_t)sz - off, JS_READ_OBJ_BYTECODE);
  free(buf);
  JSValue r = JS_EvalFunction(ctx, obj);
  int rc = 0;
  if (JS_IsException(r)) {
    JSValue ex = JS_GetException(ctx);
    const char *s = JS_ToCString(ctx, ex);
    fprintf(stderr, "exception: %s\n", s ? s : "?");
    if (s) JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, ex);
    rc = 1;
  }
  JS_FreeValue(ctx, r);
  JS_FreeContext(ctx);
  JS_FreeRuntime(rt);
  return rc;
}
C

LIBS="-lm -lpthread"
[ -f "$W/libregexp.o" ] || clang $CF -c "$S/libregexp.c" -o "$W/libregexp.o"
[ -f "$W/libunicode.o" ] || clang $CF -c "$S/libunicode.c" -o "$W/libunicode.o"
[ -f "$W/dtoa.o" ] || clang $CF -c "$S/dtoa.c" -o "$W/dtoa.o"
[ -f "$W/stack.o" ] || clang $CF -c "$S/quickjs.c" -o "$W/stack.o"
[ -f "$W/regvm.o" ] || clang $CF -DQJS_REGVM=1 -c "$S/quickjs.c" -o "$W/regvm.o"
[ -f "$W/aot.o" ] || clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -c "$S/quickjs.c" -o "$W/aot.o"
[ -f "$W/prof.o" ] || clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -DQJS_AOT_PROFILE=1 -c "$S/quickjs.c" -o "$W/prof.o"
clang $CF -DQJS_REGVM=1 -c "$ROOT/tools/bytecode/qjsc.c" -o "$W/qjsc-reg.o"
clang $CF -c "$ROOT/tools/bytecode/qjsc.c" -o "$W/qjsc-stk.o"
clang $CF -o "$W/qjsc-reg" "$W/qjsc-reg.o" "$W/regvm.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
clang $CF -o "$W/qjsc-stk" "$W/qjsc-stk.o" "$W/stack.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
clang $CF -o "$W/run-stk" "$W/run.c" "$W/stack.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
clang $CF -DQJS_REGVM=1 -o "$W/run-reg" "$W/run.c" "$W/regvm.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -DQJS_AOT_PROFILE=1 -o "$W/run-prof" "$W/run.c" "$W/prof.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS

"$W/qjsc-stk" "$W/repro.js" "$W/repro-stk.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/repro.js" "$W/repro-reg.bc" > /dev/null

"$W/run-stk" "$W/repro-stk.bc" > "$W/stk.out"
"$W/run-reg" "$W/repro-reg.bc" > "$W/reg.out"
WANT=$(cat "$W/stk.out")
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$W/run-prof" "$W/repro-reg.bc" > /dev/null
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/repro-reg.bc" > "$W/gen.log" 2>&1
clang $CF -DQJS_AOT_RANGE_CHECK=1 -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-aot" "$W/run.c" "$W/aot.o" "$W/u.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-aot" "$W/repro-reg.bc" > "$W/aot.out" || { echo "FAIL aot: exit $?"; exit 1; }

for m in stk reg aot; do
  got=$(cat "$W/$m.out")
  if [ "$got" != "$WANT" ]; then
    echo "FAIL $m: got '$got', want '$WANT'"
    exit 1
  fi
  echo "ok   $m ($got)"
done
echo "PASS pad-window-root-test"
