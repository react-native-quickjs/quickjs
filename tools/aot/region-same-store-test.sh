#!/bin/bash
#

#
# A region store of the value a field already holds (same tag and bits) takes no count and drops none. Fiber fields copied onto
# an alternate that already holds them, stores that do change the value (fresh props objects, strings, doubles, -0, NaN), and a
# setter or a read-only field after training give the plain run's answer, and no object is leaked or freed early (the runtime's
# free at exit checks the counts).
#
#   tools/aot/region-same-store-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-same-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var NL = String.fromCharCode(10);
var mode = 0;
function FiberNode(tag, pendingProps, key, mode) {
  this.tag = tag;
  this.key = key;
  this.elementType = null;
  this.type = null;
  this.stateNode = null;
  this.return = null;
  this.child = null;
  this.sibling = null;
  this.index = 0;
  this.ref = null;
  this.refCleanup = null;
  this.pendingProps = pendingProps;
  this.memoizedProps = null;
  this.updateQueue = null;
  this.memoizedState = null;
  this.dependencies = null;
  this.mode = mode;
  this.flags = 0;
  this.subtreeFlags = 0;
  this.deletions = null;
  this.lanes = 0;
  this.childLanes = 0;
  this.alternate = null;
}
function createFiber(tag, pendingProps, key, mode) {
  return new FiberNode(tag, pendingProps, key, mode);
}
function createWorkInProgress(current, pendingProps) {
  var workInProgress = current.alternate;
  if (workInProgress === null) {
    workInProgress = createFiber(current.tag, pendingProps, current.key, current.mode);
    workInProgress.elementType = current.elementType;
    workInProgress.type = current.type;
    workInProgress.stateNode = current.stateNode;
    workInProgress.alternate = current;
    current.alternate = workInProgress;
  } else {
    workInProgress.pendingProps = pendingProps;
    workInProgress.type = current.type;
    workInProgress.flags = 0;
    workInProgress.subtreeFlags = 0;
    workInProgress.deletions = null;
  }
  workInProgress.flags = current.flags & 65011712;
  workInProgress.childLanes = current.childLanes;
  workInProgress.lanes = current.lanes;
  workInProgress.child = current.child;
  workInProgress.memoizedProps = current.memoizedProps;
  workInProgress.memoizedState = current.memoizedState;
  workInProgress.updateQueue = current.updateQueue;
  pendingProps = current.dependencies;
  workInProgress.dependencies =
    pendingProps === null ? null : { lanes: pendingProps.lanes, firstContext: pendingProps.firstContext };
  workInProgress.sibling = current.sibling;
  workInProgress.index = current.index;
  workInProgress.ref = current.ref;
  workInProgress.refCleanup = current.refCleanup;
  return workInProgress;
}
var hits = 0;
function perturb(pool) {
  if (mode === 1) Object.defineProperty(pool[5], "type", { set: function (v) { hits++; }, get: function () { return kClone; } });
  if (mode === 2) Object.defineProperty(pool[9], "child", { writable: false });
  if (mode === 3) { pool[11].stateNode = "s" + 11; pool[12].lanes = 0.5; pool[13].lanes = -0; pool[14].lanes = NaN; }
}
function kClone(n) {
  var pool = [], i, h = 0, cur, wip, props, shared = { id: -1 };
  for (i = 0; i < 64; i++) {
    cur = createFiber(i & 3, { id: i }, "k" + i, 3);
    cur.elementType = kClone;
    cur.type = kClone;
    cur.memoizedProps = cur.pendingProps;
    cur.index = i;
    cur.lanes = 1 << (i & 7);
    if ((i & 3) === 0) cur.dependencies = { lanes: 2, firstContext: null };
    pool.push(cur);
  }
  if (mode) perturb(pool);
  for (i = 0; i < n; i++) {
    cur = pool[i & 63];
    props = (i & 7) === 0 ? { id: i, c: 1 } : shared;
    wip = createWorkInProgress(cur, props);
    wip.index = i & 63;
    wip.sibling = null;
    pool[i & 63] = wip;
    h = (h * 31 + wip.flags + wip.index + (wip.lanes | 0) + wip.pendingProps.id) | 0;
  }
  return h;
}
var out = ['train ' + kClone(20000)];
if (!TRAIN) {
  for (mode = 0; mode <= 3; mode++) { var t; try { t = kClone(20000); } catch (e) { t = e.name; } out.push(t + ' ' + hits); }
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
if ! grep -q "Q2_SAMEV(old_" "$W/u.c"; then echo "FAIL region same-value store: no same-value store emitted"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   region same-value store: result $(cat "$W/plain.txt")"
else
  echo "FAIL region same-value store"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
