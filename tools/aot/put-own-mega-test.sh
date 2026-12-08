#!/bin/bash
#

#
# A store to an existing property at a site that sees more receiver shapes than the cells hold is made in place for a plain object; a
# setter, a frozen object, an inherited field, an array, a prototype and a string value give the plain run's answers.
#
#   tools/aot/put-own-mega-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/string-cursor-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
function mkShapes() {
  var r = [], i, o;
  for (i = 0; i < 8; i++) {
    o = {};
    if (i & 1) o.p = i;
    if (i & 2) o.q = i;
    o.a = i;
    if (i & 4) o.z = i;
    r.push(o);
  }
  return r;
}
function kPut(n, objs) {
  var i, o, h = 0;
  for (i = 0; i < n; i++) {
    o = objs[i & 7];
    o.a = o.a + 1;
    h = (h * 31 + o.a) | 0;
  }
  return h;
}
function sum(objs) { var i, s = ''; for (i = 0; i < objs.length; i++) s += objs[i].a + ','; return s; }
var out = ['train ' + kPut(4000, mkShapes())];
if (!TRAIN) {
  var objs = mkShapes();
  out.push(kPut(4000, objs), sum(objs));
  /* a setter, a frozen object, a prototype holding the field, an array with the field, a value of every kind, a prototype object stored to */
  var log = [];
  var withSet = []; var j;
  for (j = 0; j < 8; j++) withSet.push(Object.defineProperty({ k: j }, 'a', { get: function () { return 1; }, set: function (v) { log.push(v); }, enumerable: true }));
  out.push(kPut(40, withSet), log.length + ':' + log[0] + ':' + log[39]);
  var fr = mkShapes(); fr[3] = Object.freeze({ a: 5 });
  var t = ''; try { out.push(kPut(40, fr)); } catch (e) { t = e.name; } out.push(t, sum(fr));
  var inh = []; for (j = 0; j < 8; j++) inh.push(Object.create({ a: j }));
  out.push(kPut(40, inh), sum(inh), Object.getPrototypeOf(inh[0]).a);
  var arr = []; for (j = 0; j < 8; j++) { var x = [j]; x.a = j; arr.push(x); }
  out.push(kPut(40, arr), sum(arr));
  var proto = []; for (j = 0; j < 8; j++) { var pp = { a: j }; Object.create(pp); proto.push(pp); }
  out.push(kPut(40, proto), sum(proto));
  var vals = mkShapes(); var o2 = vals[2];
  var strs = []; for (j = 0; j < 8; j++) strs.push({ a: 'x' + j, b: j });
  out.push(kPut(40, strs), sum(strs));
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
if ! grep -q "qjs_aot_put_own_plain" "$W/u.c"; then echo "FAIL put own mega: no inline code emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   put own mega: result $(cat "$W/plain.txt")"
else
  echo "FAIL put own mega"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
