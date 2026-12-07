#!/bin/bash
#

#
# An object made from a constructor's field shape whose property array is larger than an inline capacity can name (23 fields,
# array of 32) takes a field added after the constructor in an out-of-line array, not past its block: the compiled run must
# give the plain run's answers and not abort in the collector.
#
#   tools/aot/large-shape-add-test.sh <qjsaot> <bind-dir> [workdir]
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
function Node23(tag, pendingProps, key, mode) {
  this.tag = tag;
  this.key = key;
  this.elementType = null;
  this.type = null;
  this.stateNode = null;
  this.return = null;
  this.child = null;
  this.sibling = null;
  this.index = null;
  this.ref = null;
  this.refCleanup = null;
  this.pendingProps = pendingProps;
  this.memoizedProps = null;
  this.updateQueue = null;
  this.memoizedState = null;
  this.dependencies = null;
  this.mode = mode;
  this.flags = null;
  this.subtreeFlags = null;
  this.deletions = null;
  this.lanes = null;
  this.childLanes = null;
  this.alternate = null;
}
function make(tag, pendingProps, key, mode) { return new Node23(tag, pendingProps, key, mode); }
function build(depth, fanout) {
  var root = make(0, null, null, 3), level = [root], next, i, j, p, c, seq = 0, count = 1;
  for (i = 0; i < depth; i++) {
    next = [];
    for (j = 0; j < level.length; j++) {
      p = level[j];
      var prev = null;
      for (var k = 0; k < fanout; k++) {
        seq++;
        c = make((seq * 7) % 5, null, "k" + k, 3);
        c.return = p; c.index = k;
        c.pendingProps = { id: seq }; c.memoizedProps = c.pendingProps;
        if (prev === null) p.child = c; else prev.sibling = c;
        prev = c; next.push(c); count++;
      }
    }
    level = next;
  }
  root.extra = count;
  return root;
}
function run(n) { var h = 0, i, r; for (i = 0; i < n; i++) { r = build(4, 4); h = (h + r.extra + r.child.sibling.index) | 0; } return h; }
var out = ['train ' + run(40)];
if (!TRAIN) { out.push(run(400)); var r = build(2, 3); out.push(JSON.stringify([r.extra, Object.keys(r).length, r.child.sibling.return === r])); }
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
  echo "ok   large shape add: result $(cat "$W/plain.txt")"
else
  echo "FAIL generator throw frame"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
