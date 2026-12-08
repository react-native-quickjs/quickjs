#!/bin/bash
#
# typed-this-field-test.sh -- this.field reads of a class's methods are typed as ints where the profile saw only ints.
#
# A class hierarchy (a base, two derived, a deeper one with super calls) whose methods read this.a, this.b, this.x, this.y, this.z of objects made in the
# function that dispatches over them. After training with ints, the same program runs with constructor arguments that are a double, a string, an object whose
# valueOf runs code, and a number whose sum overflows an int: each gives the plain run's answers (a guard that fails leaves for the generic code).
#
#   tools/aot/typed-this-field-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/typed-this-field-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.tmpl" <<'JS'
var K1 = @K@;
class ShBase {
  constructor(a) { this.a = a; this.b = a + 1; }
  sum() { return this.a + this.b; }
  scale(k) { return this.a * k + this.b; }
}
class ShDerX extends ShBase {
  constructor(a) { super(a); this.x = a * 2; }
  sum() { return super.sum() + this.x; }
}
class ShDerY extends ShBase {
  constructor(a) { super(a); this.y = 3; this.z = a; }
  sum() { return this.y + this.z + this.a; }
}
class ShDerXY extends ShDerX {
  constructor(a) { super(a); this.y = 1; }
  scale(k) { return super.scale(k) + this.y + this.x; }
}
function k_class_this_fields(n) {
  var objs = [new ShBase(K1), new ShDerX(2), new ShDerY(3), new ShDerXY(4), new ShBase(5), new ShDerX(6)];
  var i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i % 6];
    h = (h + o.sum() + o.scale(i & 7)) | 0;
  }
  return h;
}
var r = [k_class_this_fields(30000), k_class_this_fields(30000), k_class_this_fields(7)];
var text = r.map(String).join(','), hsh = 0, j;
for (j = 0; j < text.length; j++) hsh = (hsh * 31 + text.charCodeAt(j)) | 0;
globalThis.result = hsh;
print(text);
JS
sed 's/@K@/1/' "$W/p.tmpl" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# the reads of this.field in the methods: 27 typed loads without them, 31 with
n=$(grep -c 'JS_VALUE_GET_INT(ldv' "$W/u.c")
[ "$n" -ge 31 ] || { echo "FAIL typed this field: $n typed int loads, want at least 31"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
bad=0
for K in 1 1.5 "'7'" "{ valueOf() { return 4; } }" 2147483646 1073741824; do
  sed "s/@K@/$K/" "$W/p.tmpl" > "$W/v.js"
  "$B/qjsc" --aot-input "$W/v.js" "$W/v.bc" > /dev/null || exit 2
  "$W/run-plain" "$W/v.bc" > "$W/plain.txt" 2>&1
  "$W/run-aot" "$W/v.bc" > "$W/aot.txt" 2>&1
  if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL typed this field with K1 = $K"; diff "$W/plain.txt" "$W/aot.txt" | head; bad=1; fi
done
[ $bad = 0 ] && echo "ok   typed this field: ints, a double, a string, an object, near-overflow sums equal the plain run"
exit $bad
