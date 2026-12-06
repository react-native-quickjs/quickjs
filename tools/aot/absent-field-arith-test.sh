#!/bin/bash
#
# absent-field-arith-test.sh -- a method that reads a field absent from some of its receivers and does arithmetic on it.
#
# An absent field reads as undefined and the arithmetic gives NaN; a string, an own field set later and a prototype field added later
# must read as the plain run does.
#
#   tools/aot/absent-field-arith-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/absent-field-arith-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function A(v) { this.pad = 1; this.v = v; this.n = null; }
A.prototype.get = function () { return this.v + this.pad; };
A.prototype.mul = function () { return this.v * this.pad - this.pad / this.v + this.v % this.pad; };
function B(v) { this.q = 0; this.v = v; }
B.prototype = Object.create(A.prototype);
function C(v) { this.v = v; this.pad = 2; }
C.prototype = Object.create(A.prototype);
function D(v) { this.pad = "s"; this.v = v; }
D.prototype = Object.create(A.prototype);
function E() { this.pad = 5; }
E.prototype = Object.create(A.prototype);
function run(n, os) {
  var h = 0, i, r;
  for (i = 0; i < n; i++) { r = os[i % os.length].get() + os[i % os.length].mul(); h = (h + (r !== r ? 7 : typeof r === "string" ? r.length : r)) | 0; }
  return h;
}
var out = [], base = [new A(1), new B(2), new C(3), new A(4)];
out.push('train ' + run(6000, base));
if (!TRAIN) {
  out.push(run(6000, base));
  out.push(run(900, [new A(1), new D(2), new E(), new B(3), new C(4)]));
  A.prototype.pad = 10;
  out.push(run(900, base));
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
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   absent field arith: result $(cat "$W/plain.txt")"
else
  echo "FAIL absent field arith"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
