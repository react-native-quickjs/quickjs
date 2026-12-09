#!/bin/bash
#
# `it.next()` of a Map or Set iterator called from compiled code steps the records and makes the result with no native frame.
# The results must equal the interpreter's while the collection changes under the iterator (deletes, adds, clear), after the end,
# for keys, values and entries, and a Set iterator's next applied to a Map iterator must still throw.
#
#   tools/aot/map-iter-next-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/map-iter-next-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
var setNext = Object.getPrototypeOf(new Set().values()).next;
function walk(it, limit) {
  var h = 0, r, n = 0;
  for (r = it.next(); !r.done && n < limit; r = it.next(), n++) {
    var v = r.value;
    h = (h * 31 + (Array.isArray(v) ? v[0] * 7 + v[1] : v)) | 0;
  }
  return (h * 3 + (r.done ? 1 : 0) + (r.value === undefined ? 2 : 0)) | 0;
}
function kIter(n, mode) {
  var m = new Map([[1, 2], [3, 4], [5, 6]]), s = new Set([1, 2, 3, 4]), i, h = 0, it, r;
  for (i = 0; i < n; i++) {
    h = (h + walk(m.entries(), 10) + walk(m.keys(), 10) + walk(m.values(), 10) + walk(s.values(), 10) + walk(s.entries(), 10)) | 0;
    if (mode === 1 && (i & 7) === 3) {
      it = m.entries(); r = it.next(); m.delete(3); m.set(7, 8); h = (h + walk(it, 10)) | 0; m.delete(7); m.set(3, 4);
      it = s.values(); it.next(); s.clear(); h = (h + walk(it, 10)) | 0; s.add(1); s.add(2); s.add(3); s.add(4);
      it = s.values(); while (!it.next().done) {} r = it.next(); h = (h + (r.done ? 5 : 0)) | 0;
    }
    if (mode === 2 && i === 5) {
      try { setNext.call(m.entries()); h = (h + 1) | 0; } catch (e) { h = (h + (e instanceof TypeError ? 100 : 200)) | 0; }
      try { m.entries().next.call({}); } catch (e) { h = (h + (e instanceof TypeError ? 1000 : 2000)) | 0; }
    }
  }
  return h;
}
var out = ['train ' + kIter(3000, 0)];
if (!TRAIN) { out.push(kIter(3000, 0)); out.push(kIter(3000, 1)); out.push(kIter(3000, 2)); out.push(kIter(3000, 0)); }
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
if ! grep -q "qjs_aot_call_c(" "$W/u.c"; then echo "FAIL map iter next: no builtin call emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   map iter next: result $(cat "$W/plain.txt")"
else
  echo "FAIL map iter next"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
