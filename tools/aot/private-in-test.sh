#!/bin/bash
#

#
# `#x in o` (a private field or a private method) is answered inline from the object's own shape or brand; objects of other
# classes, a Proxy, a frozen or derived instance and a non-object operand (a TypeError) give the plain run's answers.
#
#   tools/aot/private-in-test.sh <qjsaot> <bind-dir> [workdir]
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
class P {
  #x = 1; #m() { return 1; }
  static has(o) { return #x in o; }
  static hasM(o) { return #m in o; }
}
class Q { #x = 2; static has(o) { return #x in o; } }
function kField(n, objs) {
  var i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + (P.has(objs[i & 7]) ? 1 : 0)) | 0;
  return h;
}
function kMethod(n, objs) {
  var i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + (P.hasM(objs[i & 7]) ? 1 : 0)) | 0;
  return h;
}
function kOther(n, objs) {
  var i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + (Q.has(objs[i & 7]) ? 1 : 0)) | 0;
  return h;
}
var mk = function () { return [new P(), {}, new P(), { x: 1 }, new P(), [], new P(), function () {}]; };
var out = ['train ' + kField(4000, mk()) + ' ' + kMethod(4000, mk()) + ' ' + kOther(4000, mk())];
if (!TRAIN) {
  var objs = mk();
  out.push(kField(4000, objs), kMethod(4000, objs), kOther(4000, objs));
  /* an object of another class, a Proxy around an instance, a frozen instance, a subclass instance */
  class S extends P {}
  var frozen = Object.freeze(new P());
  var other = [new Q(), new Proxy(new P(), {}), frozen, new S(), new P(), Object.create(new P()), new Q(), new P()];
  out.push(kField(4000, other), kMethod(4000, other), kOther(4000, other));
  var t = '';
  try { kField(10, [1, 1, 1, 1, 1, 1, 1, 1]); } catch (e) { t = e.name; }
  out.push(t);
  t = '';
  try { kMethod(10, [null, 1, 1, 1, 1, 1, 1, 1]); } catch (e) { t = e.name; }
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
if ! grep -q "q2_priv_has" "$W/u.c"; then echo "FAIL private in: no inline code emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   private in: result $(cat "$W/plain.txt")"
else
  echo "FAIL private in"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
