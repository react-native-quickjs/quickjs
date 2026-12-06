#!/bin/bash
#
# for-of-finally-test.sh -- for-of loops whose body has try/finally or try/catch.
#
# The loops run long enough to be compiled; the control records of the try blocks come and go inside the loop, and the loop's own state (the
# iterator, its next method) must survive each of them, along both the break, continue, return and throw exits.
#
#   tools/aot/for-of-finally-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/for-of-finally-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var out = [];
function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name + ':' + e.message; } }
function fa(a) { var s = ''; for (var x of a) { try { s += x; } finally { s += 'f'; } } return s; }
function fb(a) { var s = ''; for (var x of a) { try { if (x === 2) break; s += x; } finally { s += 'f'; } } return s; }
function fc(a) { var s = ''; for (var x of a) { try { if (x === 2) continue; s += x; } finally { s += 'f'; } } return s; }
function fd(a) { var s = ''; for (var x of a) { try { s += x; } catch (e) { s += 'c'; } } return s; }
function fe(a) { var s = ''; for (var x of a) { try { if (x === 2) throw 1; s += x; } catch (e) { s += 'c'; } finally { s += 'f'; } } return s; }
function ff(a) { for (var x of a) { try { if (x === 2) return 'r' + x; } finally { LOG.push(x); } } return 'end'; }
function fg(a) { var s = ''; for (var x of a) { for (var y of a) { try { s += x + '' + y; } finally { s += ','; } } } return s; }
function fh(a) { var s = ''; try { for (var x of a) { try { s += x; if (x === 2) throw new Error('t'); } finally { s += 'f'; } } } catch (e) { s += 'C'; } return s; }
var LOG = [], i, t = 0;
for (i = 0; i < 3000; i++) t = (t + fa([1, 2, 3]).length + fb([1, 2, 3]).length + fc([1, 2, 3]).length + fd([1, 2, 3]).length + fe([1, 2, 3]).length + ff([1, 2, 3]).length + fg([1, 2]).length + fh([1, 2, 3]).length) | 0;
out.push('train ' + t);
LOG = [];
out.push(show(function () { return fa([1, 2, 3]); }));
out.push(show(function () { return fb([1, 2, 3]); }));
out.push(show(function () { return fc([1, 2, 3]); }));
out.push(show(function () { return fd([1, 2, 3]); }));
out.push(show(function () { return fe([1, 2, 3]); }));
out.push(show(function () { return ff([1, 2, 3]) + ':' + LOG.join(); }));
out.push(show(function () { return fg([1, 2]); }));
out.push(show(function () { return fh([1, 2, 3]); }));
out.push(show(function () { return fa('abc') + fa(new Set([7, 8])); }));
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   for-of with try: result $(cat "$W/plain.txt")"
else
  echo "FAIL for-of with try"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
