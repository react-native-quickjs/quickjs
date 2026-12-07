#!/bin/bash
#
# copied-elem-store-test.sh -- a small callee that stores into an array element, copied into its caller.
#
# The copy writes the way the interpreter's put_element does: reference values and numbers, a store that grows the array or fills
# a hole, an index setter on the prototype, a frozen array in strict code (the TypeError reaches the caller's handler) and a
# target that is not an array must all give the plain run's answers.
#
#   tools/aot/copied-elem-store-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/copied-elem-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
"use strict";
var TRAIN = false;
var stack = [], top = -1;
function push(cur, v) { top++; stack[top] = cur.current; cur.current = v; }
function pop(cur) { if (top < 0) return; cur.current = stack[top]; stack[top] = null; top--; }
function put(a, k, v) { a[k] = v; }
function run(n) {
  var c1 = { current: 0 }, c2 = { current: null }, o = { v: 2 }, h = 0, i;
  stack = []; top = -1;
  for (i = 0; i < n; i++) {
    push(c1, i); push(c2, o); push(c1, i + 0.5);
    h = (h * 31 + (c1.current | 0) + (c2.current === o ? 3 : 1)) | 0;
    pop(c1); pop(c2); pop(c1);
  }
  return h + top;
}
function fill(n, mk) {
  var a = mk(), i, h = 0;
  for (i = 0; i < n; i++) put(a, i % 8, i);
  for (i = 0; i < 8; i++) h = (h * 7 + (a[i] === undefined ? 1 : a[i])) | 0;
  return h;
}
var out = ['train ' + run(6000)];
if (!TRAIN) {
  out.push(run(6000));
  out.push(fill(900, function () { return []; }));
  out.push(fill(900, function () { var a = []; a[5] = 1; return a; }));
  out.push(fill(900, function () { return {}; }));
  var logn = 0;
  Object.defineProperty(Array.prototype, 3, { set: function (v) { logn += v + 1; }, configurable: true });
  out.push(fill(40, function () { return [1, 2]; }), logn);
  delete Array.prototype[3];
  try { out.push(fill(40, function () { return Object.freeze([1, 2, 3]); })); } catch (e) { out.push(e.name); }
  var r = [];
  for (var j = 0; j < 20; j++) { try { put(Object.freeze([1]), 0, j); r.push('no'); } catch (e) { r.push(e.name === 'TypeError' ? 't' : 'x'); } }
  out.push(r.join(''));
  out.push(run(900));
}
var text = out.join('\n'), hsh = 0, i;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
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
if [ -s "$W/plain.txt" ] && cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   copied element store: $(tail -1 "$W/plain.txt")"
else
  echo "FAIL copied element store"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
