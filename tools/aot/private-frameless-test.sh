#!/bin/bash
#
# private-frameless-test.sh -- a compiled method that reads private fields and calls a private method, run with receivers the profile never saw.
#
# The method has no loop, so its compiled body leaves for the generic body on a missed brand check or private-site cache. The run must print what the plain
# run prints for: instances of one class, instances of a subclass with more fields, a receiver without the brand (TypeError), a receiver that gained the
# brand through a return-override base, and a Proxy.
#
#   tools/aot/private-frameless-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/private-frameless-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
class P {
  #x; #y = 5;
  constructor(x) { this.#x = x; }
  #inc(d) { this.#x = (this.#x + d) | 0; return this.#y; }
  step(d) { return this.#inc(d) + this.#x; }
  get x() { return this.#x; }
}
class Q extends P { constructor(x) { super(x); this.e = 1; this.f = 2; } }
class Base { constructor(o) { return o; } }
class Stamp extends Base { #x = 1; #y = 2; #inc(d) { return d; } }
function drive(objs, n) {
  var i, h = 0;
  for (i = 0; i < n; i++) { var p = objs[i % objs.length]; h = (h + p.step(i & 7) + p.x) | 0; }
  return h;
}
var out = [], i, ps = [];
for (i = 0; i < 4; i++) ps.push(new P(i));
out.push('train ' + drive(ps, 4000));
if (!TRAIN) {
  function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name; } }
  out.push(show(function () { return drive(ps, 3000); }));
  out.push(show(function () { return drive([new Q(1), new Q(2), new P(3)], 3000); }));
  out.push(show(function () { return P.prototype.step.call({}, 1); }));
  out.push(show(function () { return P.prototype.step.call(new Stamp({}), 1); }));
  out.push(show(function () { return drive([new P(1), {}, new P(2)], 3000); }));
  out.push(show(function () { return drive([new P(1), new Proxy(new P(2), {})], 100); }));
  out.push(show(function () { return drive(ps, 3000); }));
}
var text = out.join('\n'), hsh = 0;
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
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   private frameless: result $(cat "$W/plain.txt")"
else
  echo "FAIL private frameless"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
