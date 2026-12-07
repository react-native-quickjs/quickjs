#!/bin/bash
#

#
# A generator whose compiled body throws (in a parameter default before its first yield, after a resumption, through a finally) leaves its frame
# in the state the machinery can release: the compiled run must give the plain run's answers and not abort.
#
#   tools/aot/generator-throw-frame-test.sh <qjsaot> <bind-dir> [workdir]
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
function* badParam(a, { c } = { c: 7 }) { yield a + c; }
function* lateThrow(n) { yield n; if (n > 1) throw new Error("late" + n); yield n + 1; }
function* finallyThrow(n) { try { yield n; throw new Error("f" + n); } finally { LOG.push("fin" + n); } }
var LOG = [];
function run(n) {
  var h = 0, i, x, it, caught = 0;
  for (i = 0; i < n; i++) {
    try { for (x of badParam(i & 3, (i & 1) ? null : undefined)) h = (h * 31 + x) | 0; } catch (e) { caught++; }
    try { for (x of lateThrow(i & 3)) h = (h * 31 + x) | 0; } catch (e) { caught += 2; }
    try { for (x of finallyThrow(i & 3)) h = (h * 31 + x) | 0; } catch (e) { caught += 3; }
  }
  return h + ' ' + caught + ' ' + LOG.length;
}
var out = ['train ' + run(3000)];
if (!TRAIN) {
  out.push(run(3000));
  var g = lateThrow(5); var a = g.next(); var m = ''; try { g.next(); } catch (e) { m = e.message; } out.push(JSON.stringify([a, m, g.next()]));
  try { badParam(1, null).next(); } catch (e) { m = e.name; } out.push(m);
  out.push(LOG.length);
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
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   generator throw frame: result $(cat "$W/plain.txt")"
else
  echo "FAIL generator throw frame"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
