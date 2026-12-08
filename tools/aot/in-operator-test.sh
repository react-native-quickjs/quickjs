#!/bin/bash
#

#
# `k in o` of a plain object (string and integer keys, own and inherited) is answered from its shape and chain; an array, a function, a
# Proxy, a getter holder, a run-time built key, a negative, fractional or symbol key and a non-object operand give the plain run's answers.
#
#   tools/aot/in-operator-test.sh <qjsaot> <bind-dir> [workdir]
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
function kIn(n, o, keys) {
  var i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + (keys[i % keys.length] in o ? 1 : 0)) | 0;
  return h;
}
function kInV(n, o, keys) {
  var i, h = 0, r;
  for (i = 0; i < n; i++) { r = keys[i % keys.length] in o; h = (h * 31 + (r ? 3 : 5)) | 0; if (r === true) h ^= i; }
  return h;
}
function mk() { return { a: 1, b: 2, c: 3, 1: 4, 2: 5 }; }
var keys = ["a", "b", "c", 1, 2, "d", 7, "zz"];
var out = ['train ' + kIn(6000, mk(), keys) + ' ' + kInV(6000, mk(), keys)];
if (!TRAIN) {
  out.push(kIn(6000, mk(), keys), kInV(6000, mk(), keys));
  out.push(kInV(6000, [1, 2], [0, 1, 2, "length"]));
  /* a prototype chain, a getter, an array, a function, a Proxy, a string key built at run time, a negative and a fractional key, a symbol */
  var proto = { p: 1, 3: 3 }, ch = Object.create(proto); ch.own = 1;
  out.push(kIn(6000, ch, ["p", "own", 3, "q", 0, "toString", "hasOwnProperty"]));
  out.push(kIn(6000, { get a() { return 1; } }, ["a", "b"]));
  out.push(kIn(6000, [1, 2, 3], [0, 2, 3, "length", "1", "x", -1]));
  out.push(kIn(3000, function () {}, ["name", "length", "prototype", "call", 1]));
  out.push(kIn(6000, new Proxy({ a: 1 }, { has: function (t, k) { return k === "b"; } }), ["a", "b"]));
  out.push(kIn(6000, mk(), ["a" + "b", "c".repeat(1), 1.5, -1, 4294967296, "1", "01", Symbol.iterator]));
  var s = Symbol("s"), os = { a: 1 }; os[s] = 1;
  out.push(kIn(6000, os, [s, "a", Symbol("t")]));
  var t = ''; try { kIn(10, 5, ["a"]); } catch (e) { t = e.name; }
  out.push(t);
  t = ''; try { kIn(10, null, ["a"]); } catch (e) { t = e.name; }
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
if ! grep -q "qjs_aot_in_plain" "$W/u.c"; then echo "FAIL in operator: no inline code emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   in operator: result $(cat "$W/plain.txt")"
else
  echo "FAIL in operator"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
