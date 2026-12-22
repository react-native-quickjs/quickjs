#!/bin/bash
#
# Private fields, private methods and getters read inside fast regions give the interpreter's answer: a static private field
# as a field's initial value (also after a static method stores it), chained getter reads, a getter with a side effect
# run exactly once per read, and a private method called on a foreign object (a TypeError). The regions must run: entered,
# initialised and never bypassed.
#
# Checks stack VM, register VM, and AOT.
#
#   tools/aot/private-region-test.sh <qjsaot> [workdir]
set -euo pipefail
gen=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/private-region-test}
mkdir -p "$W"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S -w"

cat > "$W/repro.js" <<'JS'
let gets = 0;
class Mat {
  #gloss; #amb;
  static #def = 7;
  static #live = 1;
  #d = Mat.#def;
  #l = Mat.#live;
  constructor(g, a) { this.#gloss = g; this.#amb = a; }
  get gloss() { return this.#gloss; }
  get amb() { return this.#amb; }
  sum() { return this.#d + this.#l; }
  static bump() { Mat.#live = Mat.#live + 1; }
}
class Shape {
  #m;
  constructor(m) { this.#m = m; }
  get mat() { return this.#m; }
  get counted() { gets++; return this.#m; }
  #twice(v) { return v + v; }
  run(o) { return this.#twice(this.mat.gloss) + o.mat.amb + this.counted.gloss + Math.max(this.mat.gloss, o.mat.gloss); }
  static call(o) { return o.#twice(1); }
}
/* private names the constructor of the built class does not hold itself: inherited ones, and one only a method uses */
class Base { #p = null; constructor(p) { this.#p = p; } get p() { return this.#p; } }
class Sub extends Base { #r = 0; constructor(p, r) { super(p); this.#r = r; } get r() { return this.#r; } }
class Count { #n = 0; bump(v) { this.#n = this.#n + v; return this.#n; } }
/* private methods expanded at their calls: a builtin call after several private reads, an exit from inside the body (a field
   turns into a string), and a foreign receiver, whose TypeError comes before the argument is evaluated */
let sides = 0;
class Vec {
  #x; #y;
  constructor(x, y) { this.#x = x; this.#y = y; }
  set(x) { this.#x = x; }
  #mag() { return Math.sqrt((this.#x * this.#x) + (this.#y * this.#y)); }
  #plus(v) { return this.#x + v; }
  len() { return this.#mag(); }
  plus(v) { return this.#plus(v); }
  static plusOf(o) { return o.#plus(++sides); }
}
/* another class with the same field names and its own brand */
class Other { #x = 1; #y = 2; #mag() { return 0; } #plus(v) { return v; } len() { return this.#mag() + this.#plus(this.#x + this.#y); } }
function foreignPlain() { try { Vec.plusOf({}); } catch (e) { if (e instanceof TypeError) return 1; } return 0; }
function foreignBranded() { try { Vec.plusOf(new Other()); } catch (e) { if (e instanceof TypeError) return 1; } return 0; }
function vecs() {
  const v = new Vec(3, 4), w = new Vec(6, 8);
  let s = 0, t = "", thrown = 0;
  for (let i = 0; i < 2000; i++) {
    const x = i & 1 ? v : w;
    s += x.len() + x.plus(1) + Vec.plusOf(x);
    if (i % 500 === 499) {
      v.set("3"); s += v.len(); t += v.plus(1); v.set(3);
      thrown += foreignPlain() + foreignBranded();
    }
  }
  return [s, t, thrown, sides];
}
function run() {
  let s = 0, thrown = 0;
  const a = new Shape(new Mat(3, 1)), b = new Shape(new Mat(5, 2));
  /* a receiver whose second read is on an object of another shape: the region leaves at the second link */
  const odd = { mat: { extra: 0, gloss: 11, amb: 13 } };
  for (let i = 0; i < 40000; i++) {
    s += a.run(i % 500 === 499 ? odd : b) + Shape.call(a);
    const m = new Mat(i & 3, i & 1);
    s += m.sum();
    const x = new Sub(i & 7, 2), c = new Count();
    s += x.p + x.r + c.bump(i & 3);
    if (i % 1000 === 999) {
      Mat.bump();
      try { Shape.call(odd); } catch (e) { if (e instanceof TypeError) thrown++; }
    }
  }
  return s + ":" + thrown + ":" + gets;
}

print(run());
let vs;
for (let k = 0; k < 40; k++) vs = vecs();
print(vs.join(":"));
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
grep -q "#mag() inlined\|<null>() inlined\|() inlined at" "$W/u.c" || { echo "FAIL: no private method is expanded"; exit 1; }
grep -q "!rg_brand_" "$W/u.c" || { echo "FAIL: no region tests a private method's brand"; exit 1; }
# the regions run: each is entered, its init succeeds and no entry is bypassed
QJS_AOT_FASTSTATS=1 "$gen" --out "$W/s.c" --layout-header "$W/s-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/repro-reg.bc" > "$W/gen-stats.log" 2>&1
clang $CF -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/s.c" -o "$W/s.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-stats" "$W/run.c" "$W/aot.o" "$W/s.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
QJS_AOT_STATS=1 "$W/run-stats" "$W/repro-reg.bc" > /dev/null 2> "$W/stats.err"
grep -q "^region [0-9a-f]* entered [1-9]" "$W/stats.err" || { echo "FAIL: no region is entered"; exit 1; }
if grep -q "init-failures\|region init" "$W/stats.err"; then echo "FAIL: a region is bypassed"; grep "init" "$W/stats.err" | head -3; exit 1; fi

WANT=$(cat "$W/stk.out")
case "$(head -1 "$W/stk.out")" in *:40:40000) ;; *) echo "FAIL stk: got '$WANT', want 40 TypeErrors and 40000 counted reads"; exit 1;; esac

for m in stk reg aot; do
  got=$(cat "$W/$m.out")
  if [ "$got" != "$WANT" ]; then
    echo "FAIL $m: got '$got', want '$WANT'"
    exit 1
  fi
  echo "ok   $m ($got)"
done
# A class whose prototype chain holds a Proxy: the set-up of a region that reads its instances searches the class chain for private names, and must run no trap the program would not.
cat > "$W/proxy.js" <<'JS'
let traps = 0;
const counted = {
  get(t, k, r) { traps++; return Reflect.get(t, k, r); },
  getOwnPropertyDescriptor(t, k) { traps++; return Reflect.getOwnPropertyDescriptor(t, k); },
  getPrototypeOf(t) { traps++; return Reflect.getPrototypeOf(t); },
  ownKeys(t) { traps++; return Reflect.ownKeys(t); },
};
class Over { #u = 1; #o = 2; u() { return this.#u; } o() { return this.#o; } }
var hook = function () { };
function viaProxy(v, w) {
  let s = 0;
  for (let i = 0; i < 20000; i++) { const x = i & 1 ? v : w; s += x.u() + x.o(); }
  return s;
}
hook();
let t = 0;
for (let k = 0; k < 40; k++) t += viaProxy(new Over(), new Over());
print(t + ":" + traps);
JS
# the unit is generated from the program as written; the one that runs also gives Over a Proxy as its parent
sed 's/^var hook = function () { };/var hook = function () { Object.setPrototypeOf(Over, new Proxy(Function.prototype, counted)); };/' "$W/proxy.js" > "$W/proxy-run.js"
"$W/qjsc-stk" "$W/proxy-run.js" "$W/proxy-stk.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/proxy.js" "$W/proxy-train.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/proxy-run.js" "$W/proxy-reg.bc" > /dev/null
"$W/run-stk" "$W/proxy-stk.bc" > "$W/proxy-stk.out"
QJS_AOT_PROFILE_OUT="$W/px.qjsprof" "$W/run-prof" "$W/proxy-train.bc" > /dev/null
"$gen" --out "$W/px.c" --layout-header "$W/px-l.h" --profile "$W/px.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/proxy-train.bc" > "$W/gen-px.log" 2>&1
grep -q "rg_pn(ctx, " "$W/px.c" || { echo "FAIL: no region searches the Proxy-based class for its private names"; exit 1; }
clang $CF -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/px.c" -o "$W/px.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-px" "$W/run.c" "$W/aot.o" "$W/px.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-px" "$W/proxy-reg.bc" > "$W/proxy-aot.out" 2>&1 || true
if ! cmp -s "$W/proxy-stk.out" "$W/proxy-aot.out"; then
  echo "FAIL proxy: got '$(head -3 "$W/proxy-aot.out")', want '$(cat "$W/proxy-stk.out")'"
  exit 1
fi
echo "ok   proxy parent ($(cat "$W/proxy-aot.out"))"
# A receiver tested once is tested again after a call that can move its slots: trained with a class that never changes, run with a hook that deletes enough
# properties for the engine to compact the object, which moves the private field.
cat > "$W/shift.js" <<'JS'
var mutate = function (o, f) { for (let i = 0; i < 0; i++); };
class Shift {
  a = 1; b = 2; c = 3; d = 4; e = 5; f = 6; g = 7; h = 8; i = 9;
  #t = 20;
  u = 300;
  bump() { this.#t++; }
  change(f) { mutate(this, f); }
  read(f) { const x = this.#t; this.change(f); return x * 1000 + this.#t; }
}
function shifts() {
  let s = 0;
  for (let i = 0; i < 2000; i++) { const o = new Shift(), f = i % 250 === 249; s += o.read(f); }
  return s;
}
let t = 0;
for (let k = 0; k < 40; k++) t += shifts();
print(t);
JS
sed 's/^var mutate = .*/var mutate = function (o, f) { for (let i = 0; i < 0; i++); if (f) { delete o.a; delete o.b; delete o.c; delete o.d; delete o.e; delete o.f; delete o.g; delete o.h; delete o.i; o.bump(); } };/' "$W/shift.js" > "$W/shift-run.js"
"$W/qjsc-stk" "$W/shift-run.js" "$W/shift-stk.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/shift.js" "$W/shift-train.bc" > /dev/null
"$W/qjsc-reg" --aot-input "$W/shift-run.js" "$W/shift-reg.bc" > /dev/null
"$W/run-stk" "$W/shift-stk.bc" > "$W/shift-stk.out"
QJS_AOT_PROFILE_OUT="$W/ps.qjsprof" "$W/run-prof" "$W/shift-train.bc" > /dev/null
"$gen" --out "$W/h.c" --layout-header "$W/h-l.h" --profile "$W/ps.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/shift-train.bc" > "$W/gen-h.log" 2>&1
grep -q "!= rk_s_" "$W/h.c" || { echo "FAIL: no region tests a receiver's class shape around the call"; exit 1; }
clang $CF -I"$W" -DQJS_REGVM=1 -DQJS_AOT=1 -ffp-contract=off -c "$W/h.c" -o "$W/h.o"
clang $CF -DQJS_REGVM=1 -DQJS_AOT=1 -o "$W/run-shift" "$W/run.c" "$W/aot.o" "$W/h.o" "$W/libregexp.o" "$W/libunicode.o" "$W/dtoa.o" $LIBS
"$W/run-shift" "$W/shift-reg.bc" > "$W/shift-aot.out" 2>&1 || true
if ! cmp -s "$W/shift-stk.out" "$W/shift-aot.out"; then
  echo "FAIL shift: got '$(head -3 "$W/shift-aot.out")', want '$(cat "$W/shift-stk.out")'"
  exit 1
fi
echo "ok   moved slots ($(cat "$W/shift-aot.out"))"
echo "PASS private-region-test"
