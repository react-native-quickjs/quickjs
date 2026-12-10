#!/bin/bash
#
# inline-cold-arm-test.sh -- a call-site body inlined into its caller that leaves at an arm the profile never ran, after a call that had an effect,
# does not run that call again.
#
# `parseConditional` calls `this.eat(1)`, which counts calls and answers by their parity; the taken arm (`eat` true) never ran in the training run.
# The compiled body leaves at that arm after `eat` ran. The exit must hand the function over mid-body: an exit that has the caller make the whole
# call again runs `eat` twice, the second answer is the other parity, and the wrong arm is taken.
#
#   tools/aot/inline-cold-arm-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/inline-cold-arm-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function Parser() { this.state = { start: 3, startLoc: 4 }; this.n = 0; }
var pp = Parser.prototype;
var LIM = 1000;
pp.eat = function (t) { if (t !== 1) return false; var k = this.n++; return k >= LIM && (k & 1) === 0; };
pp.startNodeAt = function (a, b) { return { type: 'N', start: a, loc: b }; };
pp.parseMaybeAssign = function (x) { return { v: x === undefined ? 0 : x }; };
pp.parseExprOps = function (noIn, ref) { return { e: noIn ? 1 : 2 }; };
pp.finishNode = function (n, t) { n.type = t; return n; };
pp.parseMaybeConditional = function (noIn, ref, arrow) {
  const startPos = this.state.start;
  const startLoc = this.state.startLoc;
  const expr = this.parseExprOps(noIn, ref);
  if (ref && ref.start) return expr;
  return this.parseConditional(expr, noIn, startPos, startLoc, arrow);
};
pp.parseConditional = function (expr, noIn, startPos, startLoc) {
  if (this.eat(1)) {
    const node = this.startNodeAt(startPos, startLoc);
    node.test = expr;
    node.consequent = this.parseMaybeAssign();
    node.alternate = this.parseMaybeAssign(noIn);
    return this.finishNode(node, 'Cond');
  }
  return expr;
};
var p = new Parser(), h = 0, i;
for (i = 0; i < 3000; i++) {
  var r = p.parseMaybeConditional(i & 1, i % 3 === 0 ? { start: 0 } : undefined, i);
  h = (h * 31 + (r.e || 0) + (r.type === 'Cond' ? 7 + r.start + r.loc + r.alternate.v : 1)) | 0;
}
globalThis.result = h;
JS
sed 's/^var LIM = 1000;$/var LIM = Infinity;/' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q 'ei_[0-9a-f]*_n(ctx, ' "$W/u.c" || { echo "FAIL inline cold arm: no body is inlined into its caller (the test checks nothing)"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
(cat "$W/p.js"; echo 'console.log(globalThis.result);') | node > "$W/node.txt"
if [ "$(head -1 "$W/plain.txt")" = "$(cat "$W/node.txt")" ] && [ "$(head -1 "$W/aot.txt")" = "$(cat "$W/node.txt")" ]; then
  echo "ok   inline cold arm: $(cat "$W/node.txt")"
else
  echo "FAIL inline cold arm"; head -1 "$W/plain.txt" "$W/aot.txt" "$W/node.txt"
  exit 1
fi
