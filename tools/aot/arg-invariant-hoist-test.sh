#!/bin/bash
#
# arg-invariant-hoist-test.sh -- the shape check of a loop's argument receiver is made once, at the region's entry.
#
# A loop that calls a method on an argument the function never replaces checks the receiver's shape once for the run, at the entry (a receiver of
# another shape sends the whole run to the generic body), instead of testing a per-site flag on every pass. The program trains the loop on one
# class, then runs it on receivers of other shapes, a getter and a changed field type: the compiled run must print
# what the plain run prints.
#
#   tools/aot/arg-invariant-hoist-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/arg-invariant-hoist-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
function Box(v) { this.v = v; }
Box.prototype.read = function () { return this.v; };
function run(n, b) { var s = 0, i; for (i = 0; i < n; i++) { s = b.read(); s = b.read(); } return s; }
var out = [], i, t = 0;
function drive(f, a, b, c, d) { var r = 0, i; for (i = 0; i < 5; i++) r = f(a, b, c, d); return r; }
t = drive(run, 500000, new Box(3));
out.push('train ' + t);
if (!TRAIN) {
  function show(f) { try { return String(f()); } catch (e) { return 'E:' + e.name; } }
  out.push(show(function () { return run(10, new Box(5)); }));
  out.push(show(function () { var b = new Box(6); b.extra = 1; return run(10, b); }));
  out.push(show(function () { var b = new Box(2); Object.defineProperty(b, 'v', { get: function () { return 11; } }); return run(10, b); }));
  out.push(show(function () { var b = new Box(2); b.v = 'x'; return run(10, b); }));
  out.push(show(function () { return run(0, new Box(1)); }));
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
# The receiver's shape is tested at the entry, from the argument read there; the loop has no flag test of a shape.
if ! grep -q 'JSValue rgarg_1 = E_SEL(1 < f_argc' "$W/u.c" || grep -q 'if (__builtin_expect(!rgmv_[0-9]*, 0)) { if (__builtin_expect(JS_VALUE_GET_TAG(r0_v[0-9]*) != JS_TAG_OBJECT || !(\*(const void \*const \*)' "$W/u.c"; then
  echo "FAIL argument receiver check: not made at the entry"; exit 1
fi
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   argument receiver checked at the entry: result $(cat "$W/plain.txt")"
else
  echo "FAIL argument receiver checked at the entry"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
