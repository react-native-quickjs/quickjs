#!/bin/bash
#
# absent-array-field-test.sh -- a read of a name that is absent from an array and from plain objects.
#
# The compiled read answers undefined for a receiver whose shape and prototype chain lack the name (arrays included, through
# Array.prototype), and must give the plain run's answer once the name is defined on Array.prototype, on Object.prototype or on the
# receiver itself, and for the names an array always has (length, an index).
#
#   tools/aot/absent-array-field-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/absent-array-field-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function tag(v) {
  if (typeof v === "object" && v !== null) {
    if (v.$$typeof === 7) return 3;
    return Array.isArray(v) ? v.length + (v.kind === undefined ? 100 : v.kind) : 1;
  }
  return 0;
}
function run(n, vals) {
  var h = 0, i;
  for (i = 0; i < n; i++) h = (h * 31 + tag(vals[i % vals.length])) | 0;
  return h;
}
var vals = [[1, 2], { x: 1 }, { $$typeof: 7 }, "s", null, [3], { y: 2 }];
var out = ['train ' + run(6000, vals)];
if (!TRAIN) {
  out.push(run(6000, vals));
  Array.prototype.kind = 5;
  out.push(run(900, vals));
  delete Array.prototype.kind;
  out.push(run(900, vals));
  Object.prototype.$$typeof = 7;
  out.push(run(900, vals));
  delete Object.prototype.$$typeof;
  var a = [9]; a.$$typeof = 7;
  out.push(run(900, [a, [1, 2], { x: 1 }]));
  out.push(run(900, vals));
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
  echo "ok   absent array field: result $(cat "$W/plain.txt")"
else
  echo "FAIL absent array field"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
