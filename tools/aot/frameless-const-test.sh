#!/bin/bash
#
# frameless-const-test.sh -- string constants (atoms, the empty string, long constant-pool strings) in frameless functions.
#
# A frameless body loads the constant and compares it; the result must equal the plain run.
#
#   tools/aot/frameless-const-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/frameless-const-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var LONG = "a long constant string that does not fit the short string forms of the constant pool, repeated: " + "xyz".repeat(40);
function kind(v) { return v === "" ? 0 : v === "key" ? 1 : v == "n" ? 2 : v === LONG ? 3 : 4; }
function label(i) { return i % 5 === 0 ? "" : i % 5 === 1 ? "key" : i % 5 === 2 ? "n" : "other" + (i & 3); }
function tagOf(i) {
  var s = "", t = "";
  s = i & 1 ? "a long constant string that does not fit the short string forms of the constant pool, repeated: xyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyzxyz" : "";
  t = i & 2 ? "" : "key";
  return s.length + t.length + kind(label(i)) + (kind(s) === 3 ? 100 : 0);
}
function drive(n) { var i, h = 0; for (i = 0; i < n; i++) h = (h * 31 + tagOf(i)) | 0; return h; }
var out = ['train ' + drive(6000)];
if (!TRAIN) { out.push(drive(6000)); out.push(kind(5)); out.push(kind(null)); out.push(kind(undefined)); out.push(kind(0)); out.push(kind(LONG)); out.push(kind("n")); out.push(kind(new String("key"))); out.push(kind({ toString: function () { return "n"; } })); }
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
  echo "ok   frameless const: result $(cat "$W/plain.txt")"
else
  echo "FAIL frameless const"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
