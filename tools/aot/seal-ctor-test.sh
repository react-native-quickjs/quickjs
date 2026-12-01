#!/bin/bash
#
# seal-ctor-test.sh -- a class constructor's own instance does not make the objects it stores escape.
#
# Every `new` site of a small constructor gets its own instance in the bundle analysis; the constructor's own instance has an
# empty `this`. The profile counts the constructor's `this.o = ...` store per function, so the store looks executed there too.
# Sealing that empty receiver as a lost flow made `this` unknown, the Vec it stores escaped, and with it the Vec class, its
# prototype and every method, which left the calls on Vec unresolved. Whether it happened depended on the profile's sampled
# counts. The facts report must list no escaped object; QJS_AOT_BUNDLE_SEALANY=1 (the old rule) must list the Vec class, so the
# bundle still reproduces the case. The unit's output must equal the interpreter's.
#
# Usage: tools/aot/seal-ctor-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-seal-ctor}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
fail=0

log() { echo "== $* =="; }

cat > "$O/bundle.js" <<'EOF'
class Vec {
  constructor(x, y) { this.x = x; this.y = y; }
  static sub(a, b) { return new Vec(a.x - b.x, a.y - b.y); }
  dot(o) { return this.x * o.x + this.y * o.y; }
}
class Ray {
  constructor(p, d) { this.p = p; this.d = d; this.o = Vec.sub(d, d); }
}
function run(n) {
  let s = 0;
  for (let i = 0; i < n; i++) {
    const a = new Vec(i, 1), b = new Vec(2, i);
    const r = new Ray(a, Vec.sub(a, b));
    s += r.d.dot(r.p) + r.o.x;
  }
  return s;
}
print(run(300000));
EOF

log "build generator + engine + profiling engine"
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT_GEN=1 -o "$O/qjsaot" \
  tools/aot/qjsaot/*.c $S/quickjs.c $S/libregexp.c $S/libunicode.c $S/dtoa.c -lm || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -c $S/quickjs.c -o "$O/obj/quickjs.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -DQJS_AOT_PROFILE=1 -c $S/quickjs.c -o "$O/obj/quickjs-prof.o" || exit 1
for f in libregexp libunicode dtoa; do
  "$CLANG" -O2 $BASE -c $S/$f.c -o "$O/obj/$f.o" || exit 1
done
"$CLANG" -O2 $BASE -c tools/benchmark/qjs-bench.c -o "$O/obj/qjs-bench.o" || exit 1
LIBS="$O/obj/libregexp.o $O/obj/libunicode.o $O/obj/dtoa.o -lm $LDX"
"$CLANG" -o "$O/plain-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs.o" $LIBS || exit 1
"$CLANG" -o "$O/prof-run" "$O/obj/qjs-bench.o" "$O/obj/quickjs-prof.o" $LIBS || exit 1
"$CLANG" -O2 $BASE -c tools/bytecode/qjsc.c -o "$O/obj/qjsc.o" || exit 1
"$CLANG" -o "$O/qjsc" "$O/obj/qjsc.o" "$O/obj/quickjs.o" $LIBS || exit 1
"$O/qjsc" --aot-input "$O/bundle.js" "$O/bundle.bc" > /dev/null || exit 1

log "profile, then generate with the facts report (and once under the old seal rule)"
QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/prof-run" "$O/bundle.bc" > "$O/prof.out" 2>&1 || exit 1
[ -s "$O/p.qjsprof" ] || { echo "seal-ctor-test: no profile"; exit 1; }
"$O/qjsaot" --facts "$O/facts.txt" --out "$O/unit.c" --layout-header "$O/unit-layout.h" \
  --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/bundle.bc" 2>"$O/unit.census" || exit 1
QJS_AOT_BUNDLE_SEALANY=1 "$O/qjsaot" --facts "$O/facts-any.txt" --out "$O/unit-any.c" --layout-header "$O/unit-any-layout.h" \
  --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/bundle.bc" 2>/dev/null || exit 1
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -c "$O/unit.c" -o "$O/obj/unit.o" || exit 1
"$CLANG" -o "$O/bench" "$O/obj/qjs-bench.o" "$O/obj/unit.o" "$O/obj/quickjs.o" $LIBS || exit 1

escaped() { sed -n '/^objects that reach unknown code/,/^sites that/p' "$1" | sed '1d;$d'; }

if [ -z "$(escaped "$O/facts.txt")" ]; then
  echo "PASS facts: no object reaches unknown code"
else
  echo "FAIL facts: objects reach unknown code"; escaped "$O/facts.txt" | head; fail=1
fi
if escaped "$O/facts-any.txt" | grep -q "^  function class "; then
  echo "PASS old rule: sealing the constructor's own instance makes the class escape (the bundle reproduces the case)"
else
  echo "FAIL old rule: no class escapes; the bundle no longer reproduces the case"; fail=1
fi

log "run plain interpreter and the unit"
"$O/plain-run" "$O/bundle.bc" > "$O/plain.out" 2>&1
"$O/bench" "$O/bundle.bc" > "$O/aot.out" 2>&1
if diff -q "$O/plain.out" "$O/aot.out" > /dev/null 2>&1; then
  echo "PASS output identical ($(head -1 "$O/aot.out"))"
else
  echo "FAIL output differs"; diff "$O/plain.out" "$O/aot.out" | head; fail=1
fi

echo "seal-ctor-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
