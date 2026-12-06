#!/bin/bash
#
# global-slot-region-test.sh -- globals read and written in a region's loop through slots found once at its entry.
#
# The profile sees loops over plain writable global variables. The same program then makes one read-only, another an accessor, deletes one, stores
# objects and strings in them and replaces one with a binding the loop never saw: the compiled run must print what the plain run prints.
#
#   tools/aot/global-slot-region-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/global-slot-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
globalThis.gA = 1; globalThis.gB = 0.5; globalThis.gC = 7; globalThis.gD = 'x'; globalThis.gE = null; globalThis.gF = { k: 1 };
function bump(x) { gC = (gC ^ x) & 1023; return gC + gA; }
function loop(n) {
  var i, h = 0;
  for (i = 0; i < n; i++) {
    gA = (gA + i) | 0;
    gB = gB + 0.25;
    h = (h * 31 + bump(i) + (gB | 0)) | 0;
    if ((i & 15) === 0) gD = (i & 16) ? 'va' : 'vb';
    if ((i & 7) === 0) gE = i & 1 ? gF : null;
  }
  return h + ':' + gD + ':' + (gE === null ? 'n' : gE.k);
}
function loopStrict(n) {
  'use strict';
  var i, h = 0;
  for (i = 0; i < n; i++) { gA = (gA + 3) | 0; h = (h + bump(gA)) | 0; }
  return h;
}
var out = [], t = 0, i;
for (i = 0; i < 400; i++) t = (t + loop(200).length + loopStrict(200)) | 0;
out.push('train ' + t);
if (!TRAIN) {
  function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name; } }
  out.push(show(function () { return loop(300); }));
  Object.defineProperty(globalThis, 'gA', { writable: false });
  out.push(show(function () { return loop(300); }) + '|' + gA);
  out.push(show(function () { return loopStrict(300); }) + '|' + gA);
  Object.defineProperty(globalThis, 'gB', { get: function () { return 2.5; }, set: function (v) { out.push('set ' + v); }, configurable: true });
  out.push(show(function () { return loop(40); }));
  delete globalThis.gC;
  out.push(show(function () { return loop(40); }));
  out.push(show(function () { return loopStrict(40); }));
  globalThis.gC = 11;
  out.push(show(function () { return loop(40); }));
  gF = { k: 9 }; gD = 5;
  out.push(show(function () { return loop(40); }));
  globalThis.gA = 'str';
  out.push(show(function () { return loop(40); }));
  Object.defineProperty(globalThis, 'gE', { writable: false }); Object.defineProperty(globalThis, 'gD', { writable: false });
  out.push(show(function () { return loop(40); }) + '|' + show(function () { return loopStrict(40); }));
}
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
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
grep -q "rggs_" "$W/u.c" || { echo "FAIL globals held in slots: the region does not hold them"; exit 1; }
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   globals held in slots across a region's loop: result $(cat "$W/plain.txt")"
else
  echo "FAIL globals held in slots across a region's loop"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
