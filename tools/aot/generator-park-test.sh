#!/bin/bash
#

#
# A generator whose body begins with its initial yield is parked at creation without entering the interpreter; one whose parameters run code
# first, generators over arguments, closures, delegation, early return and throw, and many unfinished generators must give the plain run's answers.
#
#   tools/aot/generator-park-test.sh <qjsaot> <bind-dir> [workdir]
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
function* plain(n) { yield n; yield n + 1; return n + 2; }
function* withDefault(a, b = a * 2) { yield a; yield b; }
function* withArgs() { var s = 0, i; for (i = 0; i < arguments.length; i++) s += arguments[i]; yield s; yield arguments.length; }
function* closure(p) { var f = function () { return p * 3; }; yield f; p = 5; yield f(); }
function* thrower(n) { if (n > 1) throw new Error("t" + n); yield n; }
function* destructured([a, b], c = 7) { yield a + b + c; }
function* inner(n) { try { yield n; yield n + 1; } finally { LOG.push("fin" + n); } }
function* delegating(n) { yield* plain(n); yield* [n, n]; yield* "ab"; }
var LOG = [];
class K { *gen(n) { yield this.v + n; } constructor() { this.v = 10; } }
function run(n) {
  var h = 0, i, x, g, k = new K();
  for (i = 0; i < n; i++) {
    for (x of plain(i & 3)) h = (h * 31 + x) | 0;
    for (x of withDefault(i & 3)) h = (h * 31 + x) | 0;
    for (x of withArgs(1, 2, i & 3)) h = (h * 31 + x) | 0;
    g = closure(i & 3); h = (h * 31 + g.next().value() + g.next().value) | 0;
    for (x of destructured([i & 3, 2])) h = (h * 31 + x) | 0;
    for (x of delegating(i & 3)) h = (h * 31 + x) | 0;
    for (x of k.gen(i & 3)) h = (h * 31 + x) | 0;
    g = inner(i & 3); g.next(); if ((i & 7) === 0) g.return(9);
    g = plain(1); if ((i & 3) === 0) g.return(5); else if ((i & 3) === 1) { try { g.throw(new Error("e")); } catch (e) { h ^= 1; } } else g.next();
    h = (h * 31 + [...plain(2)].length) | 0;
  }
  return h;
}
var out = ['train ' + run(3000)];
if (!TRAIN) {
  out.push(run(3000));
  out.push(thrower(1).next().value + ' ' + (function () { try { return thrower(2).next(); } catch (e) { return e.message; } })());
  var g = plain(1); out.push(JSON.stringify([g.return(7), g.next()]));
  g = plain(1); try { g.throw(new Error("early")); } catch (e) { out.push(e.message); } out.push(JSON.stringify(g.next()));
  var many = [], i; for (i = 0; i < 20000; i++) many.push(plain(i));
  out.push(many[19999].next().value + ' ' + many.length);
  many = null;
  g = withDefault(1); out.push(JSON.stringify([g.next(), g.next(), g.next()]));
  out.push(LOG.length + ' ' + LOG.slice(0, 4).join());
  out.push(Object.prototype.toString.call(plain(1)) + ' ' + (plain(1)[Symbol.iterator]() !== undefined));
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
  echo "ok   generator park: result $(cat "$W/plain.txt")"
else
  echo "FAIL generator park"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
