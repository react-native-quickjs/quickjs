#!/bin/bash
#
# The bundle analysis resolves the calls of a class program with private methods (brand-checked closure-cell callees),
# getters (read through this, a local, an argument or a fused chain) and derived constructors, so the region tier can
# expand them; the compiled program prints what the interpreters print.
#
# Checks stack VM, register VM, and AOT.
#
#   tools/aot/bundle-private-calls-test.sh <qjsaot> [workdir]
set -euo pipefail
gen=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/bundle-private-calls-test}
mkdir -p "$W"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S -w"

cat > "$W/repro.js" <<'JS'
class Vec {
  #x;
  #y;
  constructor(x, y) { this.#x = x; this.#y = y; }
  get x() { return this.#x; }
  get y() { return this.#y; }
  #dot(o) { return this.#x * o.#x + this.#y * o.#y; }
  #len2() { return this.#dot(this); }
  len2() { return this.#len2(); }
  static add(a, b) { return new Vec(a.x + b.x, a.y + b.y); }
}
class Base {
  #p;
  constructor(p) { this.#p = p; }
  get pos() { return this.#p; }
  area() { return 0; }
}
class Circle extends Base {
  #r;
  constructor(p, r) { super(p); this.#r = r; }
  area() { return this.pos.len2() * this.#r; }
}
class Box extends Base {
  #w;
  constructor(p, w) { super(p); this.#w = w; }
  area() { return this.pos.x * this.#w; }
}
class Scene {
  #shapes;
  constructor(shapes) { this.#shapes = shapes; }
  get shapes() { return this.#shapes; }
}
function run() {
  const scene = new Scene([new Circle(new Vec(1, 2), 3), new Box(new Vec(4, 5), 6)]);
  const o = { sc: scene };
  let s = 0;
  for (let i = 0; i < 30000; i++) {
    const v = Vec.add(new Vec(i, 1), new Vec(1, 2));
    s += v.len2() % 7;
    const sh = scene.shapes[i & 1];
    s += sh.area() + o.sc.shapes.length + sh.pos.x;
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
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$W/run-prof" "$W/repro-reg.bc" > /dev/null
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --facts "$W/facts.txt" --min-calls 100 --min-loop-iters 100 "$W/repro-reg.bc" > "$W/gen.log" 2>&1
clang $CF -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-aot" "$W/run.c" "$W/aot.o" "$W/u.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-aot" "$W/repro-reg.bc" > "$W/aot.out"
# the only call the analysis may leave unresolved is print: private-method calls, getter results read through
# this/local/argument/chained reads, and super() constructor calls all resolve to their functions
UNRES=$(sed -n 's/.*unresolved\/unknown: .*points-to *\([0-9]*\).*/\1/p' "$W/facts.txt" | head -1)
[ "${UNRES:-99}" -le 1 ] || { echo "FAIL: $UNRES unresolved call sites in the bundle analysis, want at most 1"; exit 1; }
WANT=$(cat "$W/stk.out")

for m in stk reg aot; do
  got=$(cat "$W/$m.out")
  if [ "$got" != "$WANT" ]; then
    echo "FAIL $m: got '$got', want '$WANT'"
    exit 1
  fi
  echo "ok   $m ($got)"
done
echo "PASS bundle-private-calls-test"
