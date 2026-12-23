#!/bin/bash
#
# empty-block-test.sh -- a region whose function has a block with no instruction.
#
# A switch on typeof inlined into a hot caller leaves a block that holds bytecode but no
# instruction. The emitter reads the live set at a block's last instruction; an empty block has
# none, and reading it read before the start of the live-set array. The generator is built with
# AddressSanitizer here so that read fails every time instead of only when the heap layout makes it
# fault. The unit must build and its output must equal the interpreter's.
#
# Usage: tools/aot/empty-block-test.sh
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
CLANG=${CLANG:-clang}
LDX=; [ "$(uname)" = Darwin ] && LDX="-Wl,-undefined,dynamic_lookup"
S=engine/quickjs-ng
O=${AOT_OUT:-${TMPDIR:-$ROOT/.local/scratch}/qjs-aot-empty-block}
BASE="-g -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -I$S"
rm -rf "$O"; mkdir -p "$O/obj"
LIBS="$O/obj/libregexp.o $O/obj/libunicode.o $O/obj/dtoa.o -lm $LDX"

"$CLANG" -O1 -fsanitize=address $BASE -DQJS_REGVM=1 -DQJS_AOT_GEN=1 -o "$O/qjsaot" \
  tools/aot/qjsaot/*.c $S/quickjs.c $S/libregexp.c $S/libunicode.c $S/dtoa.c -lm || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT_PROFILE=1 -c $S/quickjs.c -o "$O/obj/prof.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -c $S/quickjs.c -o "$O/obj/plain.o" || exit 1
"$CLANG" -O2 $BASE -DQJS_REGVM=1 -DQJS_AOT=1 -c $S/quickjs.c -o "$O/obj/aot.o" || exit 1
for f in libregexp libunicode dtoa; do "$CLANG" -O2 $BASE -c $S/$f.c -o "$O/obj/$f.o" || exit 1; done
"$CLANG" -O2 $BASE -c tools/benchmark/qjs-bench.c -o "$O/obj/qjs-bench.o" || exit 1
"$CLANG" -O2 $BASE -c tools/bytecode/qjsc.c -o "$O/obj/qjsc.o" || exit 1
"$CLANG" -o "$O/run-prof" "$O/obj/qjs-bench.o" "$O/obj/prof.o" $LIBS || exit 1
"$CLANG" -o "$O/run-plain" "$O/obj/qjs-bench.o" "$O/obj/plain.o" $LIBS || exit 1
"$CLANG" -o "$O/qjsc" --aot-input "$O/obj/qjsc.o" "$O/obj/plain.o" $LIBS || exit 1

cat > "$O/t.js" <<'EOF'
function hashOf(key) {
  switch (typeof key) {
  case "undefined":
    return 0;
  case "object":
    if (!key)
      return 0;
  case "function":
    return key.hashCode();
  case "boolean":
    return key | 0;
  case "number":
    if ((key | 0) == key)
      return key;
    key = "" + key;
  case "string":
    var h = 0;
    for (var i = 0; i < key.length; i++)
      h = (((31 * h) | 0) + key.charCodeAt(i)) | 0;
    return h;
  default:
    throw new Error("bad type");
  }
}
function put(t, key) {
  var hash = hashOf(key);
  var index = hash & (t.length - 1);
  t[index] = (t[index] | 0) + 1;
  return index;
}
var t = new Array(64).fill(0), s = 0;
for (var n = 0; n < 200000; n++) s += put(t, n);
s += put(t, "key") + put(t, 1.5) + put(t, true) + put(t, undefined) + put(t, null);
print(s, t.join());
EOF
"$O/qjsc" --aot-input "$O/t.js" "$O/t.bc" > /dev/null || exit 1
QJS_BENCH_MAX_SECS=0 QJS_AOT_PROFILE_OUT="$O/p.qjsprof" "$O/run-prof" "$O/t.bc" > /dev/null 2>&1
ASAN_OPTIONS=detect_leaks=0 "$O/qjsaot" --out "$O/u.c" --layout-header "$O/u-l.h" --profile "$O/p.qjsprof" --hot-cover 0.99 "$O/t.bc" > "$O/gen.out" 2>&1 \
  || { echo "FAIL generator"; grep -m1 -A4 "ERROR" "$O/gen.out" || tail -5 "$O/gen.out"; exit 1; }
"$CLANG" -O2 $BASE -I"$O" -ffp-contract=off -DQJS_REGVM=1 -DQJS_AOT=1 -w -c "$O/u.c" -o "$O/u.o" || { echo "FAIL unit does not compile"; exit 1; }
"$CLANG" -o "$O/run" "$O/obj/qjs-bench.o" "$O/u.o" "$O/obj/aot.o" $LIBS || { echo "FAIL link"; exit 1; }
"$O/run-plain" "$O/t.bc" > "$O/plain.out" 2>&1
"$O/run" "$O/t.bc" > "$O/unit.out" 2>&1
fail=0
cmp -s "$O/plain.out" "$O/unit.out" && echo "PASS output equals the interpreter's" || { echo "FAIL output differs"; fail=1; }
echo "empty-block-test: $([ $fail = 0 ] && echo ok || echo FAILED)"
exit $fail
