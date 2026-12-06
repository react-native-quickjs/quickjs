#!/bin/bash
#
# shared-bind-test.sh -- an AOT unit linked into a shared engine library runs.
#
# The unit calls the engine's stubs with clang's preserve_most convention, so
# generated code keeps live values in registers such as r10 across those calls.
# In a shared library the calls go through the PLT; a lazily bound entry runs
# the dynamic linker's resolver on its first call, which preserves only the
# argument registers, and the compiled function then reads a clobbered
# register. A shared engine with a unit is linked with `-z now`
# (desktop/CMakeLists.txt), which binds every entry at load time.
#
# This builds the engine and the unit of a Metro-style module loader into a
# shared library, linked as the desktop build links it (-z now), and requires
# the program to run with compiled code entered. It also runs the same library
# linked with lazy binding, which crashes on x86-64 Linux: if that run stops
# crashing, the test no longer reaches the hazard, and it says so.
#
#   tools/aot/shared-bind-test.sh <qjsaot> [workdir]
set -u
gen=${1:?usage: $0 <qjsaot> [workdir]}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/shared-bind-test}
mkdir -p "$W"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -fPIC -w"
build() { # object source defines...
  local o=$1 c=$2; shift 2
  [ "$W/$o" -nt "$c" ] && [ "$W/$o" -nt "$S/quickjs.h" ] || clang $CF "$@" -c "$c" -o "$W/$o" || exit 2
}
build eng.o "$S/quickjs.c" -DQJS_AOT=1 &
build prof.o "$S/quickjs.c" -DQJS_AOT_PROFILE=1 &
build plain.o "$S/quickjs.c" &
for f in libregexp libunicode dtoa; do build $f.o "$S/$f.c" & done
wait
LIBS="$W/libregexp.o $W/libunicode.o $W/dtoa.o -lm -lpthread"

cat > "$W/run.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quickjs.h"
/* Runs a qjsc container ("NSBCNGS\0", 4-byte version, object) and prints
   globalThis.result. */
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    long n;
    uint8_t *b;
    JSRuntime *rt;
    JSContext *ctx;
    JSValue v;
    int32_t r = -1;
    if (f == NULL) return 2;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc(n);
    if (fread(b, 1, n, f) != (size_t)n) return 2;
    fclose(f);
    rt = JS_NewRuntime();
    ctx = JS_NewContext(rt);
    v = JS_ReadObject(ctx, b + 12, n - 12, JS_READ_OBJ_BYTECODE);
    free(b);
    v = JS_EvalFunction(ctx, v);
    if (JS_IsException(v)) return 1;
    JS_FreeValue(ctx, v);
    {
        JSValue global = JS_GetGlobalObject(ctx);
        v = JS_GetPropertyStr(ctx, global, "result");
        JS_FreeValue(ctx, global);
    }
    JS_ToInt32(ctx, &r, v);
    printf("%d\n", r);
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 0;
}
C
cat > "$W/p.js" <<'JS'
(function (e) {
  var r = new Map(), s = [], v = new Map();
  function p(t) { return { localId: t, segmentId: 0 }; }
  e.__d = function (factory, id, deps) { r.set(id, { factory: factory, dependencyMap: deps, isInitialized: false, hasError: false, publicModule: { exports: {} } }); };
  e.__r = function (t) { var o = r.get(t); return o && o.isInitialized ? o.publicModule.exports : h(t, o); };
  var i = e.__r, a = null, l = null;
  function h(t, o) {
    if (!o && s.length > 0) { var n = v.get(t) ?? 0, u = s[n]; null != u && (u(t), o = r.get(t), v.delete(t)); }
    var d = e.nativeRequire;
    if (!o && d) { var f = p(t), c = f.segmentId; d(f.localId, c), o = r.get(t); }
    if (!o) throw Error('Requiring unknown module "' + t + '".');
    if (o.hasError) throw o.error;
    o.isInitialized = !0;
    var h = o, g = h.factory, m = h.dependencyMap;
    try { var _ = o.publicModule; return _.id = t, g(e, i, a, l, _, _.exports, m), o.factory = void 0, o.dependencyMap = void 0, _.exports; }
    catch (e) { throw o.hasError = !0, o.error = e, o.isInitialized = !1, o.publicModule.exports = void 0, e; }
  }
})(globalThis);
var N = 400;
for (var k = 0; k < N; k++) {
  (function (k) {
    __d(function (g, req, a, l, mod, exp, deps) {
      var sum = 0;
      for (var j = 0; j < deps.length; j++) sum += req(deps[j]).v;
      exp.v = sum + k;
    }, k, k > 0 ? [k - 1] : []);
  })(k);
}
globalThis.result = __r(N - 1).v;
JS

# qjsc: tools/bytecode/qjsc.c on the register VM, writing --aot-input bytecode
clang $CF "$ROOT/tools/bytecode/qjsc.c" "$W/plain.o" $LIBS -o "$W/qjsc" || exit 2
"$W/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
clang $CF "$W/run.c" "$W/prof.o" $LIBS -o "$W/run-prof" || exit 2
expect=$("$W/run-prof" "$W/p.bc")
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$W/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" || exit 2

run_lib() { # name link-flags
  clang -shared -o "$W/libq-$1.so" "$W/eng.o" "$W/u.o" $LIBS $2 || exit 2
  clang $CF -DQJS_AOT=1 "$W/run.c" -o "$W/run-$1" -L"$W" -lq-$1 -Wl,-rpath,"$W" || exit 2
  QJS_AOT_STATS=1 "$W/run-$1" "$W/p.bc" > "$W/$1.out" 2> "$W/$1.err"
}
run_lib now "-Wl,-z,now"; rc=$?
got=$(head -1 "$W/now.out")
enter=$(sed -n 's/.* enter=\([0-9]*\).*/\1/p' "$W/now.err")
if [ $rc -ne 0 ] || [ "$got" != "$expect" ] || [ "${enter:-0}" -eq 0 ]; then
  echo "FAIL -z now: exit $rc, result '$got' (interpreter '$expect'), compiled entries ${enter:-0}"
  exit 1
fi
echo "ok   -z now: result $got, compiled entries $enter"
run_lib lazy ""; lrc=$?
if [ $lrc -ge 128 ]; then
  echo "ok   lazy binding crashes (signal $((lrc - 128))): the test reaches the hazard"
else
  echo "note lazy binding did not crash (exit $lrc): this test may no longer reach the hazard"
fi
exit 0
