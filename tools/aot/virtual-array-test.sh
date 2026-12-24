#!/bin/bash
#
# An array literal read only at constant indexes is not made: a copied `useState` returns `[state, setter]`, its setter made by
# `bind` (a builtin call that stays a call in the copy, through the engine's direct call), and the caller reads `a[0]`. The nests
# that store after a nested copy resume with the array made for the callee's frame. Trained on numbers, then run with a state that
# turns into a string and a key into a float (exits that make the array), with a setter read and called (`name`, `length`), and
# with an array that escapes into another array (made); a hook of another shape makes the second copy leave mid-way, resuming with
# the first array made. Comp takes seven parameters so that it is not copied into its caller (it runs its own body): the compiled
# results must equal the interpreter's and node's.
#
#   tools/aot/virtual-array-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/virtual-array-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
[ "$W/run-plain" -nt "$B/plain.o" ] || clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
fail=0
# one(name, expected, marker): generate, compile and compare the program in $W/name.js
one() {
  local n=$1 exp=$2 mark=$3 d=$W/$1
  mkdir -p "$d"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/$n.js" > "$d/train.js"
  "$B/qjsc" --aot-input "$W/$n.js" "$d/p.bc" > /dev/null && "$B/qjsc" --aot-input "$d/train.js" "$d/train.bc" > /dev/null || exit 2
  QJS_AOT_PROFILE_OUT="$d/p.qjsprof" "$B/run-prof" "$d/train.bc" > /dev/null || exit 2
  "$gen" --out "$d/u.c" --layout-header "$d/u-l.h" --profile "$d/p.qjsprof" \
    --min-calls 100 --min-loop-iters 100 "$d/p.bc" > "$d/gen.log" 2>&1 || { echo "FAIL $n: generator"; fail=1; return; }
  clang $CF -I"$d" -DQJS_AOT=1 -ffp-contract=off -c "$d/u.c" -o "$d/u.o" &&
    clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$d/u.o" $L -o "$d/run-aot" || exit 2
  "$W/run-plain" "$d/p.bc" > "$d/plain.txt" 2>&1
  "$d/run-aot" "$d/p.bc" > "$d/aot.txt" 2>&1
  if ! grep -q "$mark" "$d/u.c"; then echo "FAIL $n: '$mark' not emitted"; fail=1; return; fi
  if ! cmp -s "$d/plain.txt" "$d/aot.txt"; then echo "FAIL $n: compiled differs"; diff "$d/plain.txt" "$d/aot.txt" | head -4; fail=1; return; fi
  if [ "$(cat "$d/plain.txt")" != "$exp" ]; then echo "FAIL $n: differs from node"; echo "  got  $(cat "$d/plain.txt")"; echo "  want $exp"; fail=1; return; fi
  echo "ok   $n"
}
cat > "$W/va.js" <<'JS'
var TRAIN = false;
var fiber = null, hooks = null, prev = null;
function dispatch(f, q, action) { q.pending = action; f.lanes = (f.lanes + 1) | 0; return f.lanes; }
function nextHook() {
  var h = { state: null, queue: null, next: null };
  if (hooks === null) fiber.first = hooks = h;
  else hooks = hooks.next = h;
  return h;
}
function mountState(init) {
  var h = nextHook();
  h.state = init;
  h.queue = { pending: null };
  return [h.state, dispatch.bind(null, fiber, h.queue)];
}
function updateState(init) {
  var h = nextHook();
  h.state = (prev !== null && (init & 1) ? prev.state : init) - 1;
  h.queue = { pending: null };
  prev = prev !== null ? prev.next : null;
  return [h.state, dispatch.bind(null, fiber, h.queue)];
}
var OnMount = { useState: mountState }, OnUpdate = { useState: updateState }, H = null;
function Comp(p, keep, u1, u2, u3, u4, u5) {
  var a = H.useState(p.id);
  var b = H.useState(p.k);
  return a[0] + b[0];
}
function CompSet(p) {
  var a = H.useState(p.id);
  var set = a[1];
  return a[0] + set(p.k) * 2 + set.length + (set.name === "bound dispatch" ? 1 : 0);
}
function CompKeep(p, keep) {
  var a = H.useState(p.id);
  keep[p.k & 3] = a;
  return a[0] + a.length;
}
function CompX(p) { return p.id + 1; }
function CompY(p) { return p.k * 2; }
var prevs = [null, null, null, null, null];
function render(Cmp, p, i, keep, slot) {
  fiber = { lanes: 0, first: null };
  hooks = null;
  prev = prevs[slot];
  H = i < 4 ? OnMount : OnUpdate;
  var r = Cmp(p, keep);
  prevs[slot] = fiber.first;
  return r;
}
function run(n, odd) {
  var i, h = 0, keep = [null, null, null, null], p, r;
  prevs = [null, null, null, null, null];
  for (i = 0; i < n; i++) {
    p = { id: i & 255, k: (i >> 3) & 7 };
    if (odd && (i & 31) === 7) p.id = "s" + i;
    if (odd && (i & 63) === 9) p.k = 1.5;
    if (odd && (i & 15) === 13 && prevs[0] !== null && prevs[0].next !== null) prevs[0].next = { extra: i, state: "x" + i, queue: null, next: null };
    r = render(Comp, p, i, keep, 0);
    h = (h * 31 + (typeof r === "number" ? r : r.length)) | 0;
    r = render(CompSet, p, i, keep, 1);
    h = (h * 31 + (typeof r === "number" ? r | 0 : r.length)) | 0;
    r = render(CompKeep, p, i, keep, 2);
    h = (h * 31 + (typeof r === "number" ? r | 0 : r.length)) | 0;
    r = render(CompX, p, i, keep, 3) + render(CompY, p, i, keep, 4);
    h = (h * 31 + (typeof r === "number" ? r | 0 : r.length)) | 0;
  }
  return h + " " + keep.map(function (a) { return a === null ? "-" : a[0] + ":" + a.length + ":" + typeof a[1]; }).join(",");
}
var N = TRAIN ? 30000 : 3000, out = [];
out.push(run(N, false), run(N, !TRAIN));
(typeof print === "function" ? print : console.log)(out.join("\n"));
JS
one va "$(cat <<'EXP'
-979339696 164:2:function,172:2:function,180:2:function,156:2:function
-1749114660 NaN:2:function,172:2:function,180:2:function,156:2:function
EXP
)" 'qjs_aot_array_from(ctx, vv_, 2, &t_)'
exit $fail
