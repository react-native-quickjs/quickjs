#!/bin/bash
#
# `hasOwn.call(o, k)` from compiled code, the key a string from for-in or Object.keys: the call answers from the receiver's shape
# when the receiver is an ordinary object and the key an atom's own string, and takes the builtin otherwise. Trained on plain
# objects, then run on arrays, proxies, strings, arguments, objects with deleted and accessor properties and numeric keys: the
# results must equal the interpreter's.
#
#   tools/aot/has-own-call-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/has-own-call-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
var hasOwn = Object.prototype.hasOwnProperty;
function count(o, extra) {
  var k, c = 0;
  for (k in o) if (hasOwn.call(o, k) && k !== "key") c = (c * 3 + k.length) | 0;
  if (hasOwn.call(o, extra)) c = (c + 1000) | 0;
  return c;
}
function kOwn(n, mode) {
  var objs = [], i, h = 0, o;
  for (i = 0; i < 8; i++) { o = { a: i, key: 1, style: 2 }; if (i & 1) o.ref = 3; objs.push(o); }
  if (mode === 1) {
    objs[1] = [1, 2, 3];
    objs[2] = new Proxy({ a: 1 }, { getOwnPropertyDescriptor: function (t, k) { return k === "zz" ? undefined : Reflect.getOwnPropertyDescriptor(t, k); } });
    objs[3] = new String("str");
    objs[4] = (function () { return arguments; })(1, 2);
    delete objs[5].style;
    Object.defineProperty(objs[6], "acc", { get: function () { return 1; }, enumerable: true });
    objs[7] = Object.create({ inherited: 1 });
  }
  for (i = 0; i < n; i++) {
    o = objs[i & 7];
    h = (h * 31 + count(o, (i & 3) === 0 ? "style" : (i & 3) === 1 ? "0" : (i & 3) === 2 ? "length" : "inherited")) | 0;
  }
  return h;
}
var out = ['train ' + kOwn(20000, 0)];
if (!TRAIN) { out.push(kOwn(20000, 0)); out.push(kOwn(20000, 1)); out.push(kOwn(20000, 0)); }
print(out.join(NL));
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
if ! grep -q "qjs_aot_call_c\|qjs_aot_call_lean" "$W/u.c"; then echo "FAIL has-own call: no builtin call emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   has-own call: result $(cat "$W/plain.txt")"
else
  echo "FAIL has-own call"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
