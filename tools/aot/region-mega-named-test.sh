#!/bin/bash
#

#
# A loop that reads `o.name` over objects of more shapes than the region inlines reads a plain object's data property through
# a per-site shape cache. A getter (own, on the prototype, or a data property redefined as one on the same object), a deleted
# and re-added property, a prototype value, an array, a primitive and a null receiver still give the plain run's answer.
#
#   tools/aot/region-mega-named-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-mega-named-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
var mode = 0;
var KA = "a", KB = "b";
function makeShapes() {
  var r = [], i, o;
  for (i = 0; i < 16; i++) {
    o = {};
    if (i & 1) o.pre1 = i;
    if (i & 2) o.pre2 = i;
    o.a = i;
    if (i & 4) o.mid = i;
    o.b = i * 2;
    if (i & 8) o.post = i;
    r.push(o);
  }
  return r;
}
function perturb(r) {
  if (mode === 1) Object.defineProperty(r[3], "a", { get: function () { return 1000; } });
  if (mode === 2) { delete r[5][KA]; r[5][KA] = 77; delete r[6][KB]; }
  if (mode === 3) { r[7] = Object.create({ a: 500, b: 3 }); var gp = {}; Object.defineProperty(gp, "a", { get: function () { return 600; } }); r[8] = Object.create(gp); }
  if (mode === 4) { r[9] = [1, 2]; r[9][KA] = 4; r[10] = "str"; r[11] = 12; r[12] = function () {}; r[12][KB] = 8; }
  if (mode === 5) r[13] = null;
}
function kMega(n) {
  var objs = makeShapes(), i, h = 0, o;
  if (mode) perturb(objs);
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + o.a + o.b) | 0;
  }
  return h;
}
var out = ['train ' + kMega(20000)];
if (!TRAIN) {
  for (mode = 0; mode <= 4; mode++) out.push(kMega(20000));
  mode = 5; var t = ''; try { kMega(100); } catch (e) { t = e.name; }
  out.push(t);
}
var text = out.join(NL), hsh = 0, i;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
print(text);
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if ! grep -q "static Q2NC nc_" "$W/u.c"; then echo "FAIL region megamorphic named read: no shape-cache read emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   region megamorphic named read: result $(cat "$W/plain.txt")"
else
  echo "FAIL region megamorphic named read"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
