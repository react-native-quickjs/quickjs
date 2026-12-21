#!/bin/bash
#
# A class with private methods gets objects built in their final shape, the brand symbol's property included. A brand
# check of an object that never got the brand (a TypeError), `#x in o` and `#m in o` on a foreign object must give the
# interpreter's answer.
#
# Checks stack VM, register VM, and AOT.
#
#   tools/aot/private-brand-construct-test.sh <qjsaot> [workdir]
set -euo pipefail
gen=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/private-brand-construct-test}
mkdir -p "$W"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S -w"

cat > "$W/repro.js" <<'JS'
class P {
  #x = 1;
  #y = 2;
  constructor(x, y) { this.#x = x; this.#y = y; }
  #mag() { return this.#x * this.#x + this.#y * this.#y; }
  mag() { return this.#mag(); }
  static brand(o) { return o.#mag(); }
  static has(o) { return #x in o; }
  static hasMag(o) { return #mag in o; }
  static add(a, b) { return new P(a.#x + b.#x, a.#y + b.#y); }
}
function run() {
  let s = 0, thrown = 0, has = 0;
  for (let i = 0; i < 30000; i++) {
    const a = new P(i & 7, 1), b = new P(2, i & 3);
    const c = P.add(a, b);
    s += c.mag() + P.brand(a);
    if (P.has(c)) has++;
    if (i % 1000 === 999) {
      try { P.brand({}); } catch (e) { if (e instanceof TypeError) thrown++; }
      try { P.brand({ mag() { return 1; } }); } catch (e) { if (e instanceof TypeError) thrown++; }
      if (!P.has({}) && !P.hasMag({})) has += 1000;
    }
  }
  return s + ":" + thrown + ":" + has;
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
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$W/run-prof" "$W/repro-reg.bc" > /dev/null
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/repro-reg.bc" > "$W/gen.log" 2>&1
clang $CF -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-aot" "$W/run.c" "$W/aot.o" "$W/u.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-aot" "$W/repro-reg.bc" > "$W/aot.out"
grep -q qjs_aot_brand_atom "$W/u.c" || { echo "FAIL: the unit builds no object in the brand-carrying shape"; exit 1; }
WANT=$(cat "$W/stk.out")
case "$WANT" in *:60:*) ;; *) echo "FAIL stk: got '$WANT', want a result with 60 TypeErrors"; exit 1;; esac

for m in stk reg aot; do
  got=$(cat "$W/$m.out")
  if [ "$got" != "$WANT" ]; then
    echo "FAIL $m: got '$got', want '$WANT'"
    exit 1
  fi
  echo "ok   $m ($got)"
done
echo "PASS private-brand-construct-test"
