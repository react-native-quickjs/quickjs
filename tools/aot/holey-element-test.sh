#!/bin/bash
# Compiled reads and writes of the elements of arrays with holes: a hole is read through the prototype and written through a setter there,
# the elements that are present are read and written in place, and a method read on a string made of pieces is the prototype's current one.
# The answers are the plain run's.
#
#   tools/aot/holey-element-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/holey-element-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function words(s) { var bin = Array(), i; for (i = 0; i < s.length * 8; i += 8) bin[i >> 5] |= (s.charCodeAt(i / 8) & 255) << (i % 32); return bin; }
function sparse(n) { var a = [], i; for (i = 0; i < n; i++) if (i % 5 !== 3) a[i] = i * 3; return a; }
function sum(a, n) { var s = 0, i, x; for (i = 0; i < n; i++) { x = a[i]; s = (s * 31 + (x === undefined ? 7 : x)) | 0; } return s; }
function bits(a, n) { var s = 0, i; for (i = 0; i < n; i++) s = (s << 1 ^ a[i] & 0xffff) | 0; return s; }
function bump(a, n) { var i; for (i = 0; i < n; i++) if (i % 5 !== 3 || (i & 7) === 0) a[i] = a[i] + 1; return a; }
function put(a, n, v) { var i; for (i = 0; i < n; i++) a[i] = v; return a; }
function small(k) { var a = new Array(4), b = new Array(4), i; for (i = 0; i < 4; i++) { a[i] = k + i; b[i] = a[i] << 1; } return a[0] ^ b[3] ^ a.length ^ b[1]; }
function code(s, i) { return s.charCodeAt(i) + s.length; }
function loop(n) {
  var h = 0, i, a, s = '';
  for (i = 0; i < 300; i++) s += 'part ' + i + ',';
  for (i = 0; i < n; i++) {
    a = sparse(24 + (i & 3));
    h = (h * 31 + sum(a, 26)) | 0; h = (h * 31 + bits(a, 26)) | 0; bump(a, 24); h = (h * 31 + sum(a, 24) + a.length) | 0;
    put(a, 9, i); h = (h * 31 + sum(a, 24) + small(i)) | 0; h = (h * 31 + sum(words('some text ' + i), 4)) | 0; h = (h * 31 + code(s, i % 900)) | 0;
  }
  return h;
}
var out = ['train ' + loop(1500)];
if (!TRAIN) {
  out.push(loop(500));
  var log = 0, P = Array.prototype;
  Object.defineProperty(P, 3, { get: function () { log++; return 1000; }, set: function (v) { log += 100; }, configurable: true });
  P[8] = 77;
  out.push(sum(sparse(26), 26), bits(sparse(26), 26), sum(bump(sparse(26), 26), 26), sum(put(sparse(26), 9, 5), 26), log);
  out.push(loop(20), log); delete P[3]; delete P[8]; out.push(loop(20));
  var fz = Object.freeze(sparse(12)); put(fz, 9, 1); out.push(sum(fz, 12), Object.keys(sparse(12)).join());
  var old = String.prototype.charCodeAt; String.prototype.charCodeAt = function (i) { return old.call(this, i) + 1; }; out.push(loop(20));
  String.prototype.charCodeAt = old; out.push(loop(20));
  delete String.prototype.charCodeAt; try { loop(1); } catch (e) { out.push(e.name); } String.prototype.charCodeAt = old;
}
globalThis.result = out.join(' / ');
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF "$B/run.c" $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 "$B/run.c" $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if ! grep -q '^aot: unit=1 .*enter=[1-9]' <(QJS_AOT_STATS=1 "$W/run-aot" "$W/p.bc" 2>&1); then echo "FAIL holey elements: compiled code did not run"; exit 1; fi
if ! grep -q "TypeError" "$W/plain.txt"; then echo "FAIL holey elements: the program did not finish"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   holey elements"
else
  echo "FAIL holey elements"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
