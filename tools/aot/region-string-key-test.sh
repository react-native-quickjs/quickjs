#!/bin/bash
#

#
# A loop that reads `o[key]` with string keys over objects of many shapes stays compiled: the keyed read of a plain object (own
# value, prototype chain, absent) is served inline and a getter, an array, a numeric-string key or a missing key still gives the
# plain run's answer.
#
#   tools/aot/region-string-key-test.sh <qjsaot> <bind-dir> [workdir]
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
function makeShapes() {
  var r = [], i, o;
  for (i = 0; i < 16; i++) {
    o = {};
    if (i & 1) o.pre1 = i;
    if (i & 2) o.mid = i * 2;
    o.a = i; o.b = i + 1; o.c = i + 2;
    if (i & 4) o.post = i * 3;
    if (i & 8) o.zz = 1;
    r.push(o);
  }
  return r;
}
var mixedMode = 0;
function makeMixed() {
  var acc = { get a() { return 40; }, b: 2, c: 3 };
  var proto = Object.create({ a: 9, pre1: 4 }); proto.b = 1;
  var arr = [10, 20, 30]; arr.a = 7;
  var base = makeShapes();
  if (mixedMode === 0) return base;
  return [acc, proto, arr, "str", 5, { 1: 11, a: 2 }, { a: 1, b: 2, c: 3 }, acc, proto, arr, base[0], base[1], base[2], base[3], base[4], base[5]];
}
function makeSym() { var sy = Symbol.for("s"); var os = { a: 1 }; os[sy] = 99; var r = [], i; for (i = 0; i < 16; i++) r.push(os); return r; }
function makeNull() { var r = [], i; for (i = 0; i < 16; i++) r.push(i < 15 ? { a: i } : null); return r; }
function kPlain(n) {
  var objs = makeShapes(), keys = ["a", "b", "c", "pre1", "mid", "post"], i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + (o[keys[i % keys.length]] | 0)) | 0;
  }
  return h;
}

function kMixed(n) {
  var objs = makeMixed(), keys = ["a", "b", "c", "length", "1", "0", "missing", "pre1"], i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + (o[keys[i % keys.length]] | 0)) | 0;
  }
  return h;
}

function kSym(n) {
  var objs = makeSym(), keys = ["a", Symbol.for("s")], i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + (o[keys[i % keys.length]] | 0)) | 0;
  }
  return h;
}

function kInt(n) {
  var objs = makeShapes(), keys = ["a", 1, "b", 0], i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + (o[keys[i % keys.length]] | 0)) | 0;
  }
  return h;
}

function kNull(n) {
  var objs = makeNull(), keys = ["a"], i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + (o[keys[i % keys.length]] | 0)) | 0;
  }
  return h;
}

var out = ['train ' + kPlain(6000) + ' ' + kMixed(6000) + ' ' + kSym(3000) + ' ' + kInt(3000)];
if (!TRAIN) {
  out.push(kPlain(6000));
  mixedMode = 1;
  out.push(kMixed(6000));
  out.push(kSym(3000));
  out.push(kInt(3000));
  var t = ''; try { kNull(100); } catch (e) { t = e.name; }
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
if ! grep -q "static Q2KC kc_" "$W/u.c"; then echo "FAIL region string key read: no inline keyed read emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   region string key read: result $(cat "$W/plain.txt")"
else
  echo "FAIL generator throw frame"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
