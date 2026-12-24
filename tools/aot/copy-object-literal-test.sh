#!/bin/bash
#
# A copied callee that builds an object or array literal which escapes (linked into a global list) is kept: the literal is built by its
# helper with the copy's live values rooted in the body's frame. Bound functions keep their JSBoundFunction in the object's own
# block. Trained on one receiver shape, then run with a second shape that makes the copy leave after the literal, with collections
# in between, and with bound functions of 0..4 bound arguments, a bound constructor and a renamed target: the compiled results
# must equal the interpreter's and node's.
#
#   tools/aot/copy-object-literal-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/copy-object-literal-test}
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
cat > "$W/col.js" <<'JS'
var TRAIN = false;
var head = null, tail = null, cur = null, junk = [];
function link(prev) {
  var o = { a: prev.a, b: prev.b, tag: prev.tag, next: null, pair: [prev.b, prev.a, prev.tag] };
  if (tail === null) head = tail = o;
  else tail = tail.next = o;
  return tail;
}
function step(prev, k) {
  var h = link(prev);
  var f = function () { return h.a + k; };
  return [h.a + h.b, f.bind(null, k), h];
}
function churn(i) { var a = [], j; for (j = 0; j < 40; j++) a.push({ j: j, s: "x" + i }); junk[i & 7] = a; }
function run(n, odd) {
  var i, r, s = 0, src = { a: 1, b: 2, tag: "p" };
  head = tail = null;
  for (i = 0; i < n; i++) {
    src = (odd && (i & 15) === 5) ? { tag: "q", b: i, a: i * 2 } : { a: i, b: i & 3, tag: "p" };
    r = step(src, i & 7);
    s = (s + r[0] + r[1]() + (r[2] === tail ? 1 : 0)) | 0;
    if ((i & 63) === 0) churn(i);
    if ((i & 255) === 0) head = tail = null;
  }
  var c = 0, p = head, t = "";
  while (p !== null) { c++; t = p.tag + p.a + p.pair[2] + (p.pair[1] === p.a) + p.pair[0]; p = p.next; }
  return s + "/" + c + "/" + t;
}
function B() { this.v = arguments.length; }
function bounds(n) {
  var out = [], i, g, x = { m: 3 };
  function add(a, b, c) { return (this && this.m | 0) + a + (b | 0) + (c | 0); }
  for (i = 0; i < n; i++) {
    g = add.bind(x, i, i & 1);
    if (i < 3) out.push(g.name + ":" + g.length + ":" + g(5));
    if (i === n - 1) out.push(g(1, 2) + "," + add.bind(null).length + "," + add.bind(x, 1, 2, 3, 4).length);
  }
  var BB = B.bind(null, 1, 2), o = new BB(3);
  out.push(o.v, o instanceof B, o instanceof BB, BB.name, typeof BB.prototype);
  Object.defineProperty(add, "name", { value: "renamed" });
  out.push(add.bind(null).name);
  return out.join(" ");
}
var N = TRAIN ? 20000 : 3000, out = [];
out.push(run(N, false), run(N, !TRAIN), bounds(TRAIN ? 2000 : 50));
(typeof print === "function" ? print : console.log)(out.join("\n"));
JS
one col "$(cat <<'EXP'
9015000/183/p2999ptrue3
9861376/183/p2999ptrue3
bound add:1:8 bound add:1:10 bound add:1:10 54,3,0 3 true true bound B undefined bound renamed
EXP
)" '(const uint8_t \*)nco_0 + QJS_AOT_OFF_OBJECT_FUNC_BYTECODE), 0, &_o)'
exit $fail
