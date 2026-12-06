#!/bin/bash
#
# try-vars-region-test.sh -- a function with try/catch and many variable slots called from a hot recursive walk (a compiled region inlines it).
#
# The profile sees a callee that reads fields of its argument into eight locals and runs a try body that only computes. The same program then makes
# the try body throw (a getter, a null read), gives the argument other shapes and a field the profile never saw, and walks a cyclic list: the
# compiled run must print what the plain run prints.
#
#   tools/aot/try-vars-region-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/try-vars-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var TRAIN = false;
var acc = 0;
function Props(id) { this.id = id; }
function Props2(id) { this.extra = 1; this.id = id; }
function Node(f, alt, st, pr, ty, up, id, sib) { this.flags = f; this.alternate = alt; this.stateNode = st; this.memoizedProps = pr; this.type = ty; this.updateQueue = up; this.id = id; this.sibling = sib; this.child = null; this.tag = id & 3; }
function visit(w) {
  var flags = w.flags;
  var current = w.alternate;
  var instance = w.stateNode;
  var newProps = w.memoizedProps;
  var oldProps = current !== null ? current.memoizedProps : newProps;
  var type = w.type;
  var payload = w.updateQueue;
  var a = 0, b = 0, c = 0;
  try {
    if (flags & 4) {
      a = newProps !== null && newProps !== undefined ? newProps.id : 0;
      b = oldProps !== null && oldProps !== undefined ? oldProps.id : 0;
      if (payload !== null) c = 1;
      acc = (acc + a - b + c) | 0;
    }
    if (instance !== null) acc = (acc + 7) | 0;
    if (type !== null) acc = (acc + 11) | 0;
  } catch (error) {
    acc = (acc - 1 + a * 3 + b * 5 + c * 7 + flags) | 0;
  }
  return a + c;
}
function walk(p) {
  var ch = p.child;
  while (ch !== null) { onNode(ch); ch = ch.sibling; }
}
function onNode(w) {
  walk(w);
  switch (w.tag) {
    case 0: case 1: case 3: visit(w); break;
    case 2: if (w.flags & 2) acc = (acc + 2) | 0; break;
  }
}
function build(depth, id) {
  var n = new Node((id & 3) << 1 | (id & 4), null, (id & 1) ? {} : null, new Props(id), 'x', (id & 2) ? [] : null, id, null), prev = null, k;
  n.alternate = new Node(0, null, null, new Props(id + 1), 'x', null, id, null);
  if (depth > 0) for (k = 0; k < 3; k++) { var c = build(depth - 1, id * 3 + k); c.sibling = prev; prev = c; }
  n.child = prev;
  return n;
}
var out = [], t = 0, i;
for (i = 0; i < 40; i++) { acc = 0; walk(build(4, 1)); t = (t + acc) | 0; }
out.push('train ' + t);
function mark(n, depth, bits) { var ch = n.child; while (ch !== null) { if ((ch.id & 1) === bits) { ch.memoizedProps = new Props2(ch.id); ch.flags |= 4; if (ch.alternate !== null) ch.alternate.memoizedProps = new Props2(ch.id + 2); } mark(ch, depth + 1, bits); ch = ch.sibling; } }
function nullify(n) { var ch = n.child; while (ch !== null) { if ((ch.id & 2) === 2) ch.memoizedProps = null; if ((ch.id & 4) === 4) ch.alternate = null; nullify(ch); ch = ch.sibling; } }
if (!TRAIN) {
  var tree = build(4, 7);
  acc = 0; walk(tree); out.push('plain ' + acc);
  var t1 = build(4, 9); mark(t1, 0, 1);
  acc = 0; walk(t1); out.push('props2 ' + acc);
  var t2 = build(4, 11); mark(t2, 0, 0); nullify(t2);
  acc = 0; walk(t2); out.push('null ' + acc);
  var t3 = build(4, 13); nullify(t3);
  acc = 0; walk(t3); out.push('nulled ' + acc);
  var t4 = build(5, 2); mark(t4, 0, 0);
  acc = 0; walk(t4); out.push('big ' + acc);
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
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   try/catch with variable slots in a region: result $(cat "$W/plain.txt")"
else
  echo "FAIL try/catch with variable slots in a region"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
