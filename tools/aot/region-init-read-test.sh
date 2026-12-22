#!/bin/bash
#
# A region's set-up reads the constants it binds (`G.f` of a global, a function bound with `bind`) without running a getter:
# a program whose global or namespace property is an accessor sees exactly the reads it makes itself.
#
# Checks stack VM, register VM, and AOT.
#
#   tools/aot/region-init-read-test.sh <qjsaot> [workdir]
set -euo pipefail
gen=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/region-init-read-test}
mkdir -p "$W"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S -w"

cat > "$W/repro.js" <<'JS'
CFG = null;
CFG = { n: 3 };
NS = null;
NS = { k: 5 };
let gets = 0;
var hook = function () { };
class P {
  constructor(a) { this.a = a; }
  get() { return this.a; }
}
function work(v) {
  let s = 0;
  for (let i = 0; i < 2000; i++) s += v.get() + new P(i & 1).get() + CFG.n + NS.k;
  return s;
}
hook();
let t = 0;
for (let k = 0; k < 100; k++) t += work(new P(1));
print(t + ":" + gets);
JS
# the unit is generated from the program as written; the one that runs makes the two properties counting accessors
sed 's/^var hook = function () { };/var hook = function () { const c = CFG; Object.defineProperty(globalThis, "CFG", { get() { gets++; return c; }, configurable: true }); Object.defineProperty(NS, "k", { get() { gets++; return 5; } }); };/' "$W/repro.js" > "$W/run.js"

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

"$W/qjsc-stk" "$W/run.js" "$W/run-stk.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/repro.js" "$W/train.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/run.js" "$W/run-reg.bc" > /dev/null
"$W/run-stk" "$W/run-stk.bc" > "$W/stk.out"
"$W/run-reg" "$W/run-reg.bc" > "$W/reg.out"
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$W/run-prof" "$W/train.bc" > /dev/null
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/train.bc" > "$W/gen.log" 2>&1
grep -q "static void rg_kfacts_" "$W/u.c" || { echo "FAIL: no region binds a constant at its set-up"; exit 1; }
clang $CF -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-aot" "$W/run.c" "$W/aot.o" "$W/u.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-aot" "$W/run-reg.bc" > "$W/aot.out" 2>&1 || true

WANT=$(cat "$W/stk.out")
case "$WANT" in *:400000) ;; *) echo "FAIL stk: got '$WANT', want 400000 getter calls"; exit 1;; esac
for m in stk reg aot; do
  got=$(head -3 "$W/$m.out")
  if [ "$got" != "$WANT" ]; then
    echo "FAIL $m: got '$got', want '$WANT'"
    exit 1
  fi
  echo "ok   $m ($got)"
done
# a function with a counting getter `bind` of its own, whose bound calls a region expands
cat > "$W/bind.js" <<'JS'
let gets = 0;
function target(f, q, a) { q.pending = a; f.lanes = (f.lanes + a) | 0; return f.lanes; }
var hook = function () { };
function loop(n) {
  var f = { lanes: 3 }, q = { pending: 0 }, h = 0;
  for (var i = 0; i < n; i++) { var d = target.bind(null, f, q); h = (h * 31 + d(i & 7)) | 0; }
  return (h + q.pending) | 0;
}
hook();
var t = 0;
for (var k = 0; k < 60; k++) t = (t + loop(3000)) | 0;
print(t + ":" + gets);
JS
sed 's/^var hook = function () { };/var hook = function () { Object.defineProperty(target, "bind", { get() { gets++; return Function.prototype.bind; } }); };/' "$W/bind.js" > "$W/bind-run.js"
"$W/qjsc-stk" "$W/bind-run.js" "$W/bind-stk.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/bind.js" "$W/bind-train.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/bind-run.js" "$W/bind-reg.bc" > /dev/null
"$W/run-stk" "$W/bind-stk.bc" > "$W/bind-stk.out"
QJS_AOT_PROFILE_OUT="$W/pb.qjsprof" "$W/run-prof" "$W/bind-train.bc" > /dev/null
"$gen" --out "$W/b.c" --layout-header "$W/b-l.h" --profile "$W/pb.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/bind-train.bc" > "$W/gen-b.log" 2>&1
grep -q "qjs_aot_is_function_bind" "$W/b.c" || { echo "FAIL: no region looks up bind at its set-up"; exit 1; }
clang $CF -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/b.c" -o "$W/b.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-bind" "$W/run.c" "$W/aot.o" "$W/b.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-bind" "$W/bind-reg.bc" > "$W/bind-aot.out" 2>&1 || true
if ! cmp -s "$W/bind-stk.out" "$W/bind-aot.out"; then
  echo "FAIL bind: got '$(head -3 "$W/bind-aot.out")', want '$(cat "$W/bind-stk.out")'"
  exit 1
fi
echo "ok   getter bind ($(cat "$W/bind-aot.out"))"
echo "PASS region-init-read-test"
