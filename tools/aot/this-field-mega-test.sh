#!/bin/bash
#

#
# A method that reads `this.field` on receivers of more shapes than the site's cells hold (six constructors sharing one body) reads
# through the shape; a getter, a prototype field, a missing field, a Proxy, an array, a primitive `this` and a null receiver give the
# plain run's answers.
#
#   tools/aot/this-field-mega-test.sh <qjsaot> <bind-dir> [workdir]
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
function mkClass(extra) {
  function C(a) { this.a = a; this.pad = extra; }
  C.prototype.render = function (i) { return this.a + i + this.pad; };
  return C;
}
function mkObjs() {
  var cs = [], objs = [], i, o;
  for (i = 0; i < 6; i++) cs.push(mkClass(i * 3 + 1));
  for (i = 0; i < 6; i++) { o = new cs[i](i); if (i & 1) o["x" + i] = i; objs.push(o); }
  return objs;
}
var shared = function (i) { return this.a + i + this.pad; };
function kMega(n, objs) {
  var i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + objs[i % 6].render(i)) | 0;
  return h;
}
function kShared(n, objs) {
  var i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + shared.call(objs[i % objs.length], i)) | 0;
  return h;
}
var out = ['train ' + kMega(6000, mkObjs()) + ' ' + kShared(6000, mkObjs())];
if (!TRAIN) {
  out.push(kMega(6000, mkObjs()), kShared(6000, mkObjs()));
  /* receivers the profile never saw: a getter, a field on the prototype, a missing field, a Proxy, an array, a primitive string */
  var odd = [
    { get a() { return 5; }, pad: 1 },
    Object.create({ a: 2, pad: 3 }),
    { pad: 4 },
    new Proxy({ a: 7, pad: 8 }, {}),
    Object.assign([1, 2], { a: 9, pad: 10 }),
    new (mkClass(2))(3)
  ];
  out.push(kShared(6000, odd));
  var t = '';
  try { kShared(10, [null, null, null, null, null, null]); } catch (e) { t = e.name; }
  out.push(t);
  var str = ''; for (var j = 0; j < 20; j++) str += shared.call('ab', j);
  out.push(str);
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
if ! grep -q "qjs_aot_get_atom_plain(_t" "$W/u.c"; then echo "FAIL this field mega: no inline code emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   this field mega: result $(cat "$W/plain.txt")"
else
  echo "FAIL this field mega"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
