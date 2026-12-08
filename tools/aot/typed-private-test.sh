#!/bin/bash
#
# typed-private-test.sh -- a private field read the profile saw as a number is a typed local.
#
# Vector math on a class with private fields and accessors, trained with an int and a double vector. The same program then runs with fields that are
# strings, objects whose valueOf runs code, null, a BigInt-free mix of doubles near the int range, and values that overflow an int: each gives the
# plain run's answers (a read whose tag differs from the profile leaves for the generic code).
#
#   tools/aot/typed-private-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/typed-private-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.tmpl" <<'JS'
class PvVec {
  #x; #y; #z;
  constructor(x, y, z) { this.#x = x; this.#y = y; this.#z = z; }
  get x() { return this.#x; } get y() { return this.#y; } get z() { return this.#z; }
  dot(o) { return this.#x * o.#x + this.#y * o.#y + this.#z * o.#z; }
  add(o) { return new PvVec(this.#x + o.#x, this.#y + o.#y, this.#z + o.#z); }
  scale(k) { return new PvVec(this.#x * k, this.#y * k, this.#z * k); }
}
class PvRay { constructor(o, d) { this.o = o; this.d = d; } at(t) { return this.o.add(this.d.scale(t)); } }
function k_private_vec(n) {
  var r = new PvRay(new PvVec(0, 0, 0), new PvVec(@X@, @Y@, @Z@)), i, h = 0, p;
  for (i = 0; i < n; i++) {
    p = r.at(i & 15);
    h = (h + (p.dot(r.d) * 8 | 0) + p.x + p.y) | 0;
  }
  return h;
}
var r = [k_private_vec(30000), k_private_vec(30000), k_private_vec(7)];
var text = r.map(String).join(','), hsh = 0, j;
for (j = 0; j < text.length; j++) hsh = (hsh * 31 + text.charCodeAt(j)) | 0;
globalThis.result = hsh;
print(text);
JS
mk() { sed -e "s/@X@/$1/" -e "s/@Y@/$2/" -e "s/@Z@/$3/" "$W/p.tmpl"; }
mk 1 0.5 0.25 > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# a private read is converted to an int or a double local right after the read (none without the typing)
n=$(grep -cE 'JS_VALUE_GET_(INT|FLOAT64)\(ldv0_\)' "$W/u.c")
[ "$n" -ge 6 ] || { echo "FAIL typed private: $n typed private reads, want at least 6"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
bad=0
while read -r X_ Y_ Z_; do
  mk "$X_" "$Y_" "$Z_" > "$W/v.js"
  "$B/qjsc" --aot-input "$W/v.js" "$W/v.bc" > /dev/null || exit 2
  "$W/run-plain" "$W/v.bc" > "$W/plain.txt" 2>&1
  "$W/run-aot" "$W/v.bc" > "$W/aot.txt" 2>&1
  if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL typed private with $X_ $Y_ $Z_"; diff "$W/plain.txt" "$W/aot.txt" | head -4; bad=1; fi
done <<'CASES'
1 0.5 0.25
1 2 3
0.5 0.5 0.5
'1' 2 3
1 '2' 3
1 2 '3'
{valueOf(){return(2)}} 2 3
null 2 3
undefined 2 3
true 2 3
2147483647 2147483647 2147483647
1073741824 1073741824 1073741824
1e300 -1e300 0
-0 0 1
CASES
[ $bad = 0 ] && echo "ok   typed private: ints, doubles, strings, objects, null, overflowing and negative-zero fields equal the plain run"
exit $bad
