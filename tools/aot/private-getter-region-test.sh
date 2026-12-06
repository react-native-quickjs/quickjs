#!/bin/bash
#
# private-getter-region-test.sh -- private fields and accessor reads inside a compiled function.
#
# The profile sees a class with private fields and getters, used in a hot loop (a compiled region builds the objects, reads the private fields and inlines the getters). The unit is
# generated from that program alone. The program that is then run adds code that changes what the region assumed -- a getter redefined, an object of another class with the same
# private names, a plain object, null, a replaced method -- and the compiled run must print what the plain run prints.
#
#   tools/aot/private-getter-region-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/private-getter-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/base.js" <<'JS'
class PVec {
  #x; #y;
  constructor(x, y) { this.#x = x; this.#y = y; }
  get x() { return this.#x; }
  get y() { return this.#y; }
  dot(o) { return this.#x * o.#x + this.#y * o.#y; }
  add(o) { return new PVec(this.#x + o.#x, this.#y + o.#y); }
}
class POther {
  #x; #y;
  constructor(x, y) { this.#x = x; this.#y = y; }
  get x() { return this.#x; }
  get y() { return this.#y; }
}
var hook = function (i) { };
var mkB = function () { return new PVec(3, 4); };
function loop(n) {
  var a = new PVec(1, 2), b = mkB(), h = 0, i, p;
  for (i = 0; i < n; i++) {
    hook(i);
    p = a.add(b);
    h = (h + p.dot(b) + p.x + p.y) | 0;
  }
  return h;
}
var out = [], t = 0, i;
for (i = 0; i < 60; i++) t = (t + loop(3000)) | 0;
out.push('train ' + t);
JS
cat > "$W/mut.js" <<'JS'
function tr(f) { try { return f(); } catch (e) { return e.constructor.name; } }
out.push(loop(50));
hook = function (i) { if (i === 5) Object.defineProperty(PVec.prototype, 'x', { get: function () { return 1000; }, configurable: true }); };
out.push(loop(50));
hook = function (i) { };
mkB = function () { return new POther(3, 4); };
out.push(tr(function () { return loop(50); }));
mkB = function () { return { x: 1, y: 2 }; };
out.push(tr(function () { return loop(50); }));
mkB = function () { return null; };
out.push(tr(function () { return loop(50); }));
out.push(tr(function () { return Object.getOwnPropertyDescriptor(PVec.prototype, 'y').get.call({}); }));
hook = function (i) { if (i === 7) PVec.prototype.add = function (o) { return o; }; };
mkB = function () { return new PVec(3, 4); };
out.push(tr(function () { return loop(50); }));
JS
cat > "$W/end.js" <<'JS'
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
JS
cat "$W/base.js" "$W/end.js" > "$W/train.js"
cat "$W/base.js" "$W/mut.js" "$W/end.js" > "$W/p.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if [ "$(grep -c 'rg_init_' "$W/u.c")" = 0 ]; then echo "FAIL no region was generated"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   private fields and getters in a region: result $(cat "$W/plain.txt")"
else
  echo "FAIL private fields and getters in a region"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
