#!/bin/bash
#
# A constant string key fused into a by-name read (load_const + get_element) leaves the key's register dead, but the
# frame sync before a later call writes every register's current local. The fused load's local was never assigned, so
# the sync stored the stack's leftover bytes into the frame, and a root scan of that frame read a garbage reference.
# The generated C must assign every local it reads: clang's uninitialized-use warning is the check.
#
# Checks stack VM, register VM, AOT output, and the generated unit for uninitialized locals.
#
#   tools/aot/fused-key-sync-test.sh <qjsaot> [workdir]
set -euo pipefail
gen=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/fused-key-sync-test}
mkdir -p "$W"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S -w"

cat > "$W/repro.js" <<'JS'
function make() {
  var _a = { "default": function (n) { for (var j = 0; j < 3; j++) if (n.k === 1 + j * 100) return { c: "a" }; return null; } };
  var _b = { "default": function (n) { for (var j = 0; j < 3; j++) if (n.k === 2 + j * 100) return { c: "b" }; return null; } };
  var _c = { "default": function (n) { for (var j = 0; j < 3; j++) if (n.k === 3 + j * 100) return { c: "c" }; return null; } };
  var seen = {};
  var a0 = _a["default"], a1 = function (n) { for (var j = 0; j < 3; j++) if (n.k === 1 + j * 100) return { c: "a" }; return null; };
  function swap(i) { _a["default"] = (i & 1) ? a1 : a0; }
  function enter(node, parent) {
    var m;
    if (m = (0, _a["default"])(node)) {
      seen[m.c] = { node: node, parent: parent };
    } else if (m = (0, _b["default"])(node)) {
      seen[m.c] = { node: node, parent: parent };
    } else if (m = (0, _c["default"])(node)) {
      seen[m.c] = { node: node, parent: parent };
    }
    return m ? 1 : 0;
  }
  return { enter: enter, seen: seen, swap: swap };
}

function run() {
  var v = make();
  var s = 0;
  for (var i = 0; i < 30000; i++) {
    v.swap(i);
    var junk = [i, { x: i }, "s" + (i & 7)];
    s += v.enter({ k: i % 7 === 0 ? 3 : 0 }, junk);
  }
  return s + ":" + Object.keys(v.seen).join(",");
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
WANT="4286:c"

"$W/run-stk" "$W/repro-stk.bc" > "$W/stk.out"
"$W/run-reg" "$W/repro-reg.bc" > "$W/reg.out"
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$W/run-prof" "$W/repro-reg.bc" > /dev/null
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/repro-reg.bc" > "$W/gen.log" 2>&1
clang ${CF/-w/} -Wno-everything -Wuninitialized -Wsometimes-uninitialized -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 \
  -ffp-contract=off -c "$W/u.c" -o "$W/u.o" 2> "$W/cc.log"
if grep -q 'uninitialized' "$W/cc.log"; then
  echo "FAIL generated unit reads an unassigned local:"
  grep -m3 'uninitialized' "$W/cc.log"
  exit 1
fi
echo "ok   unit (no unassigned local is read)"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-aot" "$W/run.c" "$W/aot.o" "$W/u.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-aot" "$W/repro-reg.bc" > "$W/aot.out"

for m in stk reg aot; do
  got=$(cat "$W/$m.out")
  if [ "$got" != "$WANT" ]; then
    echo "FAIL $m: got '$got', want '$WANT'"
    exit 1
  fi
  echo "ok   $m ($got)"
done
echo "PASS fused-key-sync-test"
