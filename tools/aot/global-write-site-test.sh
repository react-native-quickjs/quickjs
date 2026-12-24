#!/bin/bash
#
# Global variable stores in compiled code keep a per-site entry (the slot found, for the context and cell generation it was found
# under). Trained on plain writable globals, then the globals turn read-only, are deleted, become accessors, are re-added and the
# global object is frozen: the compiled results must equal the interpreter's and node's (recorded below).
#
#   tools/aot/global-write-site-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/global-write-site-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
[ "$W/run-plain" -nt "$B/plain.o" ] || clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
fail=0
# one(name, expected, marker): generate, compile and compare the program in $W/name.js
one() {
  local n=$1 exp=$2 mark=$3 d=$W/$1
  mkdir -p "$d"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/$n.js" > "$d/train.js"
  "$B/qjsc" --aot-input "$W/$n.js" "$d/p.bc" > /dev/null && "$B/qjsc" --aot-input "$d/train.js" "$d/train.bc" > /dev/null || exit 2
  QJS_AOT_PROFILE_OUT="$d/p.qjsprof" "$B/run-prof" "$d/train.bc" > /dev/null || exit 2
  "$gen" --out "$d/u.c" --layout-header "$d/u-l.h" --profile "$d/p.qjsprof" \
    --min-calls 100 --min-loop-iters 100 "$d/p.bc" > "$d/gen.log" 2>&1 || { echo "FAIL $n: generator"; fail=1; return; }
  clang $CF -I"$d" -DQJS_AOT=1 -ffp-contract=off -c "$d/u.c" -o "$d/u.o" &&
    clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$d/u.o" $L -o "$d/run-aot" || exit 2
  "$W/run-plain" "$d/p.bc" > "$d/plain.txt" 2>&1
  "$d/run-aot" "$d/p.bc" > "$d/aot.txt" 2>&1
  if ! grep -q "$mark" "$d/u.c"; then echo "FAIL $n: '$mark' not emitted"; fail=1; return; fi
  if ! cmp -s "$d/plain.txt" "$d/aot.txt"; then echo "FAIL $n: compiled differs"; diff "$d/plain.txt" "$d/aot.txt" | head -4; fail=1; return; fi
  if [ "$(cat "$d/plain.txt")" != "$exp" ]; then echo "FAIL $n: differs from node"; echo "  got  $(cat "$d/plain.txt")"; echo "  want $exp"; fail=1; return; fi
  echo "ok   $n"
}
cat > "$W/gw.js" <<'JS'
var TRAIN = false;
globalThis.gx = 0; globalThis.gy = 0; var out = [];
function w(n) { for (var i = 0; i < n; i++) { gx = gx + 1; gy = i; } return gx + ":" + gy; }
function ws(n) { "use strict"; try { for (var i = 0; i < n; i++) gx = i; return "ok:" + gx; } catch (e) { return e.name; } }
for (var k = 0; k < 300; k++) { w(10); ws(10); }
if (!TRAIN) {
  gx = 0; out.push(w(100));
  Object.defineProperty(globalThis, "gx", { writable: false }); out.push(w(5), ws(5));
  Object.defineProperty(globalThis, "gx", { writable: true }); gx = 7; out.push(w(5), ws(5));
  delete globalThis.gy; out.push(w(3), typeof globalThis.gy, gy);
  var seen = 0; Object.defineProperty(globalThis, "gy", { configurable: true, get: function () { return -1; }, set: function (v) { seen += v; } });
  out.push(w(4), seen);
  delete globalThis.gy; globalThis.gy = 5; out.push(w(2));
  Object.freeze(globalThis); out.push(w(2), ws(2));
}
print(out.join(","));
JS
one gw '100:99,100:4,TypeError,12:4,ok:4,7:2,number,2,11:-1,6,13:1,13:1,TypeError' 'q2_put_global_site'
exit $fail
