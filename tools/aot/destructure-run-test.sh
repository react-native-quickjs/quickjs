#!/bin/bash
#
# Array destructuring in compiled code. An assignment pattern (`[a, b] = arr`) over a plain dense Array with the original iteration
# methods runs without a control record, and an exit inside the run rebuilds it; a binding pattern (`var [a, b] = arr`) whose result is
# only read at its indices takes the source array as its result. Trained on int arrays, then run with doubles, strings, short, long and
# holey arrays, other iterables, replaced iteration methods and an added `return`: the compiled results must equal the interpreter's
# and node's (recorded below). A for-of over Map entries that destructures each pair at once takes the key and value without the pair;
# exits in the destructuring build it.
#
#   tools/aot/destructure-run-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/destructure-run-test}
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
cat > "$W/assign.js" <<'JS'
var TRAIN = false;
// exits inside the run: trained on ints, then doubles, strings, objects reach the typed locals
function a(arr) { var p, q, r; [p, q, r] = arr; return (p + q) * 2 + (r === undefined ? 7 : r); }
function b(arr) { var [x, y] = arr; return x + "|" + y; }
function c(n, mk) { var s = 0, i, u, v; for (i = 0; i < n; i++) { [u, v] = mk(i); s = (s + u * 3 + v) | 0; } return s; }
function d(arr) { try { var [x, y] = arr; return x - y; } finally { d.n = (d.n | 0) + 1; } }
function e(arr) { for (var i = 0; i < 3; i++) { var [x, y] = arr; if (x > 1) break; if (y > 0) continue; } return [x, y].join(); }
function* g(arr) { var [x, y] = arr; yield x; yield y; }
var out = [];
var N = TRAIN ? 300 : 300;
for (var i = 0; i < N; i++) { a([i, i + 1, i + 2]); b([i, 2]); d([i, 1]); e([i, 0]); }
c(N, function (i) { return [i & 7, i & 3]; });
for (var j of g([1, 2])) out.push(j);
if (!TRAIN) {
  out.push(a([1.5, 2, 3]), a([1, 2]), a([1]), a([]), a([1, 2, 3, 4]), a(["s", 1, 2]), a([{}, 1, 2]));
  out.push(b([1.25, "z"]), b([1]), b("ab"), b(new Set([5, 6])), b(new Map([[1, 2]])), b(new Int8Array([3, 4])));
  var hole = [1, , 3]; out.push(b(hole));
  class Sub extends Array {} var sa = Sub.from([8, 9]); out.push(b(sa));
  var own = [1, 2]; own[Symbol.iterator] = function* () { yield "o1"; yield "o2"; }; out.push(b(own));
  out.push(c(50, function (i) { return i & 1 ? [i / 3, 0.5] : [i, 1]; }));
  out.push(d([2.5, 1]), d.n, e([2.5, 0]), e([0, 1]));
  for (var j2 of g([1.5, "w"])) out.push(j2);
  var ai = Object.getPrototypeOf([][Symbol.iterator]());
  var on = ai.next; ai.next = function () { var r = on.call(this); if (!r.done) r.value = typeof r.value === "number" ? r.value * 10 : r.value; return r; };
  out.push(a([1, 2, 3]), b([4, 5]));
  ai.next = on;
  var closed = 0; ai.return = function () { closed++; return {}; };
  out.push(a([1, 2, 3, 4]), b([1, 2, 3]), closed);
  delete ai.return;
  var ap = Array.prototype[Symbol.iterator]; Array.prototype[Symbol.iterator] = function* () { yield 100; yield 200; };
  out.push(a([1, 2, 3]), b([1, 2]));
  Array.prototype[Symbol.iterator] = ap;
  out.push(a([1, 2, 3]), b([1, 2]));
}
print(out.join(","));
JS
cat > "$W/alias.js" <<'JS'
var TRAIN = false;
function f(n) { var s = 0, i, x, arr; for (i = 0; i < n; i++) { arr = [i, [i + 1, 7], i + 2]; [x, arr] = arr; s = (s + x + arr[0]) | 0; } return s; }
function g(n) { var s = 0, i, x, y, a; for (i = 0; i < n; i++) { a = [{ v: i }, i * 2, 3]; [a, x, y] = a; s = (s + a.v + x + y) | 0; } return s; }
function h(n) { var s = 0, i, x, a; for (i = 0; i < n; i++) { a = [i, 1.5, "q"]; [x, a, s] = a; } return [x, a, s].join(); }
print(f(TRAIN ? 300 : 3000), g(TRAIN ? 300 : 3000), h(TRAIN ? 300 : 3000));
JS
cat > "$W/binding.js" <<'JS'
var TRAIN = false;
var out = [];
function a(src) { var [x, y] = src; return x + "|" + y; }
function b(src) { let [x, y, z] = src; return [x, y, z].join("/"); }
function c(src) { const [x] = src; return typeof x + ":" + x; }
function cl(src) { var [x, y] = src; return function () { return x + y; }; }
function sw(src) { var [src2, y] = src; return src2 + y; }
var N = 400;
for (var i = 0; i < N; i++) { a([i, 2]); b([1, 2, 3, 4]); c([i]); cl([1, 2])(); sw([1, 2]); }
if (!TRAIN) {
  out.push(a([1]), a([]), a([1.5, "s", 3]), a([, 2]), a([1, , 3]), a("xy"), a(new Set([7, 8])), a(new Map([[1, 2], [3, 4]])));
  out.push(a({ length: 2, 0: 1, 1: 2, [Symbol.iterator]: Array.prototype[Symbol.iterator] }), a(new Int16Array([5, 6])));
  class Sub extends Array {} out.push(a(Sub.from([3, 4])));
  var own = [1, 2]; own[Symbol.iterator] = function* () { yield "o"; }; out.push(a(own));
  var lenx = [1, 2]; Object.defineProperty(lenx, "1", { get: function () { return "g"; } }); out.push(a(lenx));
  out.push(b([9]), b([1, 2, 3]), c([]), c([undefined, 1]), cl([3, 4])(), sw([[5], 6]));
  var ai = Object.getPrototypeOf([][Symbol.iterator]()), closed = 0;
  ai.return = function () { closed++; return {}; };
  out.push(a([1, 2, 3]), b([1, 2, 3, 4]), c([1, 2]), closed);
  delete ai.return;
  var on = ai.next; ai.next = function () { var r = on.call(this); if (!r.done) r.value = r.value * 10; return r; };
  out.push(a([1, 2]), c([4]));
  ai.next = on;
  var ap = Array.prototype[Symbol.iterator]; Array.prototype[Symbol.iterator] = function* () { yield "p"; yield "q"; };
  out.push(a([1, 2]), b([1, 2, 3]));
  Array.prototype[Symbol.iterator] = ap;
  Array.prototype[1] = "proto"; out.push(a([1]), a([1, 2])); delete Array.prototype[1];
  out.push(a([1, 2]), b([7, 8, 9]), c([0]));
}
print(out.join(","));
JS
one assign '1,2,10,13,NaN,NaN,9,NaN,NaN,1.25|z,1|undefined,a|b,5|6,1,2|undefined,3|4,1|undefined,8|9,o1|o2,2450,1.5,301,2.5,0,0,1,1.5,w,90,40|50,9,1|2,2,607,100|200,9,1|2' 'dsF_'
one alias '9000000 13504500 2999,1.5,q' 'dsF_'
one binding '1|undefined,undefined|undefined,1.5|s,undefined|2,1|undefined,x|y,7|8,1,2|3,4,1|2,5|6,3|4,o|undefined,1|g,9//,1/2/3,undefined:undefined,undefined:undefined,7,56,1|2,1/2/3,number:1,3,10|20,number:40,p|q,p/q/,1|undefined,1|2,1|2,7/8/9,number:0' ', 260, &_o)'
cat > "$W/pair.js" <<'JS'
var TRAIN = false;
var out = [];
function sum(m) { var h = 0, k, v; for ([k, v] of m) h = (h * 31 + v + String(k).length) | 0; return h; }
function last(m) { var k, v; for ([k, v] of m) ; return [k, v].join(":"); }
function del(m) { var k, v, s = []; for ([k, v] of m) { s.push(k); if (k === "a") { m.delete("b"); m.set("z", 26); } } return s.join(""); }
function brk(m) { var k, v, s = 0; for ([k, v] of m) { if (v > 2) break; if (v === 1) continue; s += v; } return s + ":" + k; }
function* gen(m) { var k, v; for ([k, v] of m) yield k + v; }
function nest(m) { var k, v, k2, v2, s = 0; for ([k, v] of m) for ([k2, v2] of m) s = (s + v * v2) | 0; return s; }
function three(m) { var a, b, c; for ([a, b, c] of m) ; return String(c); }
function one(m) { var a; for ([a] of m) ; return a; }
var M = new Map([["a", 1], ["b", 2], ["c", 3]]);
for (var i = 0; i < 400; i++) { sum(M); last(M); brk(M); nest(M); three(M); one(M); for (var g of gen(M)) ; del(new Map([["a", 1], ["b", 2], ["c", 3]])); }
if (!TRAIN) {
  out.push(sum(M), last(M), brk(M), nest(M), three(M), one(M), [...gen(M)].join());
  out.push(del(new Map([["a", 1], ["b", 2], ["c", 3]])));
  var mx = new Map([[1, 1.5], [2.5, "s"], [{}, null], ["x", undefined]]);
  out.push(sum(mx), last(mx), brk(mx), nest(new Map([[1, 0.5], [2, 2]])), [...gen(mx)].join());
  out.push(sum(new Set([1, 2, 3]).entries()), last(new Set(["p", "q"]).entries()), sum([[1, 2], [3, 4]]), last([[5, 6]]), last(new Map()));
  out.push(sum(M.entries()), last(M.keys()), last(new Map([[1, [7, 8]]]).values()));
  class MM extends Map {} out.push(sum(new MM([["u", 9]])));
  var MI = Object.getPrototypeOf(new Map().entries()), on = MI.next;
  MI.next = function () { var r = on.call(this); if (!r.done) r.value = [r.value[0] + "!", r.value[1] * 2]; return r; };
  out.push(sum(M), last(M));
  MI.next = on;
  var ai = Object.getPrototypeOf([][Symbol.iterator]()), cl = 0; ai.return = function () { cl++; return {}; };
  out.push(three(M), one(M), cl);
  delete ai.return;
  out.push(sum(M), last(M), one(M));
}
print(out.join(","));
JS
one pair '2019,c:3,2:c,36,undefined,c,a1,b2,c3,acz,0,x:,1.5snullundefined:x,6,2.5,2.5s,[object Object]null,xundefined,2019,q:q,98,5:6,:,2019,c:,7:8,10,4038,c!:6,undefined,c,3,2019,c:3,c' 'qjs_aot_map_pair_next'
exit $fail
