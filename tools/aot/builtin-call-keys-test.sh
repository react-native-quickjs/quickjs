#!/bin/bash
#

#
# The compiled read answers undefined for a receiver whose shape and prototype chain lack the name (arrays included, through
# Array.prototype), and must give the plain run's answer once the name is defined on Array.prototype, on Object.prototype or on the
# receiver itself, and for the names an array always has (length, an index).
#
#   tools/aot/builtin-call-keys-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/builtin-call-keys-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var hasOwn = Object.prototype.hasOwnProperty;
function eq(a, b) {
  var ka = Object.keys(a), kb = Object.keys(b), i;
  if (ka.length !== kb.length) return 0;
  for (i = 0; i < ka.length; i++) if (!hasOwn.call(b, ka[i])) return 0;
  return ka.length + 1;
}
function probe(o, k) { return hasOwn.call(o, k) ? 1 : 0; }
function run(n, objs) {
  var h = 0, i;
  for (i = 0; i < n; i++) h = (h * 31 + eq(objs[i % objs.length], objs[(i + 1) % objs.length]) + probe(objs[i % objs.length], "a")) | 0;
  return h;
}
var del = { a: 1, b: 2, c: 3 }; delete del.b;
var hid = { a: 1 }; Object.defineProperty(hid, "z", { value: 1, enumerable: false });
var sym = { a: 1 }; sym[Symbol("s")] = 2;
var objs = [{ a: 1, b: 2 }, { a: 1, b: 3 }, del, hid, sym, {}, { b: 1 }];
var out = ['train ' + run(6000, objs)];
if (!TRAIN) {
  out.push(run(6000, objs));
  out.push(JSON.stringify([Object.keys(del), Object.keys(hid), Object.keys(sym), Object.keys({}), Object.keys({ x: 1, 7: 2, y: 3 }), Object.keys([5, 6])]));
  out.push(run(900, [{ 3: 1, a: 1 }, { a: 1 }, objs[0]]));
  out.push(probe("str", "length") + probe(5, "x") + probe(objs[0], "b"));
  try { hasOwn.call(null, "a"); out.push("no throw"); } catch (e) { out.push(e.name); }
  try { out.push(String(hasOwn.call())); } catch (e) { out.push(e.name); }
  var orig = Function.prototype.call;
  Function.prototype.call = function (t, k) { return Reflect.apply(orig, this, [t, "zz"]); };
  out.push(run(900, objs));
  Function.prototype.call = orig;
  out.push(run(900, objs));
  var obj = { a: 1 };
  Object.defineProperty(obj, "q", { get: function () { delete obj.a; return 1; }, enumerable: true });
  out.push(JSON.stringify(Object.keys(obj)) + run(900, [obj, obj]));
}
var text = out.join('\n'), hsh = 0, i;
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
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   builtin call and keys: result $(cat "$W/plain.txt")"
else
  echo "FAIL builtin call and keys"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
