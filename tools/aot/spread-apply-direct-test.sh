#!/bin/bash
#
# A spread call `f(...a)` and `f.apply(t, a)` whose profile saw one compiled callee, always with one argument count, call that
# callee directly on the array's elements while the arrays are pristine packed arrays of that length (and, for apply, the callee
# is the builtin `apply`). Trained on one shape, then run with other lengths, holes, indexed properties on Array.prototype, other
# iterables, extra properties, a patched array iterator `next` or Symbol.iterator, a replaced `apply`, a replaced callee, a callee
# that empties the array it was applied to, and callees that throw: the compiled results must equal the interpreter's and node's.
#
#   tools/aot/spread-apply-direct-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/spread-apply-direct-test}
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
cat > "$W/sa.js" <<'JS'
var TRAIN = false;
function sum3(a, b, c) { return "" + a + "|" + b + "|" + c; }
function cnt() { return arguments.length + ":" + Array.prototype.join.call(arguments, ","); }
function mut(a, b, c) { box.arr.length = 0; box.arr.push(9); return [a, b, c, box.arr.join()].join("/"); }
function thrower(a, b) { if (a === "boom") throw new Error("boom " + b); return a + b; }
var box = { arr: null };
function r1(n, arr) { var h = "", i; for (i = 0; i < n; i++) { h = sum3.apply(null, arr); } return h; }
function r2(n, arr) { var h = "", i; for (i = 0; i < n; i++) { h = sum3(...arr); } return h; }
function r3(n, arr) { var h = "", i; for (i = 0; i < n; i++) { h = cnt(i & 1, ...arr); } return h; }
function r4(n, f, arr) { var h = "", i; for (i = 0; i < n; i++) { h = f.apply({}, arr); } return h; }
function r5(n, arr) { var h = "", i; for (i = 0; i < n; i++) { box.arr = arr.slice(); h = mut.apply(null, box.arr); } return h; }
function r6(n, arr) { var h = "", i; for (i = 0; i < n; i++) { box.arr = arr.slice(); h = mut(...box.arr); } return h; }
function r7(n, arr) { var h = "", i; for (i = 0; i < n; i++) { try { h = thrower(...arr); } catch (e) { h = "caught " + e.constructor.name + (e.message.indexOf("boom") === 0 ? " " + e.message : ""); } } return h; }
function r8(n, arr) { var h = "", i; for (i = 0; i < n; i++) { try { h = thrower.apply(null, arr); } catch (e) { h = "caught " + e.constructor.name + (e.message.indexOf("boom") === 0 ? " " + e.message : ""); } } return h; }
var N = TRAIN ? 20000 : 3, out = [];
function all(tag, a3, a2) {
  var fs = [function () { return r1(N, a3); }, function () { return r2(N, a3); }, function () { return r3(N, a2); },
            function () { return r4(N, sum3, a3); }, function () { return r5(N, a3); }, function () { return r6(N, a3); },
            function () { return r7(N, a2); }, function () { return r8(N, a2); }], res = [], k;
  for (k = 0; k < fs.length; k++) { try { res.push(fs[k]()); } catch (e) { res.push("E:" + e.constructor.name); } }
  out.push(tag + ":" + res.join(" ; "));
}
all("base", [1, 2, 3], [4, 5]);
if (!TRAIN) {
  all("len", [1, 2], [4, 5, 6]);
  all("long", [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19], [1]);
  var holey = [1, , 3];
  all("holey", holey, [, 5]);
  Array.prototype[1] = "AP1";
  all("holeyproto", holey, [, 5]);
  delete Array.prototype[1];
  all("set", [1, 2, 3], new Set([7, 8]));
  all("str", "abc", "xy");
  all("boom", ["x", "y", "z"], ["boom", "b"]);
  out.push(r4(N, cnt, [1, 2, 3]), r4(N, function () { return this === undefined ? "u" : typeof this; }, [1, 2, 3]));
  out.push(r4(N, sum3, { length: 3, 0: "o0", 1: "o1", 2: "o2" }));
  var arrx = [1, 2, 3]; arrx.foo = 1; all("prop", arrx, [4, 5]);
  var ip = Object.getPrototypeOf([][Symbol.iterator]()), onext = ip.next;
  ip.next = function () { var r = onext.call(this); if (!r.done) r.value = "N" + r.value; return r; };
  all("next", [1, 2, 3], [4, 5]);
  ip.next = onext;
  all("restored", [1, 2, 3], [4, 5]);
  var oit = Array.prototype[Symbol.iterator];
  Array.prototype[Symbol.iterator] = function* () { yield "I"; yield "J"; yield "K"; };
  all("iter", [1, 2, 3], [4, 5]);
  Array.prototype[Symbol.iterator] = oit;
  var oap = Function.prototype.apply;
  Function.prototype.apply = function (t, a) { return "APPLY(" + a.length + ")"; };
  all("apply", [1, 2, 3], [4, 5]);
  Function.prototype.apply = oap;
  var osum = sum3;
  sum3 = function (a, b, c) { return "new " + a + b + c; };
  all("callee", [1, 2, 3], [4, 5]);
  sum3 = osum;
  all("end", [1, 2, 3], [4, 5]);
}
(typeof print === "function" ? print : console.log)(out.join("\n"));
JS
one sa "$(cat <<'EXP'
base:1|2|3 ; 1|2|3 ; 3:0,4,5 ; 1|2|3 ; 1/2/3/9 ; 1/2/3/9 ; 9 ; 9
len:1|2|undefined ; 1|2|undefined ; 4:0,4,5,6 ; 1|2|undefined ; 1/2//9 ; 1/2//9 ; 9 ; 9
long:1|2|3 ; 1|2|3 ; 2:0,1 ; 1|2|3 ; 1/2/3/9 ; 1/2/3/9 ; NaN ; NaN
holey:1|undefined|3 ; 1|undefined|3 ; 3:0,,5 ; 1|undefined|3 ; 1//3/9 ; 1//3/9 ; NaN ; NaN
holeyproto:1|AP1|3 ; 1|AP1|3 ; 3:0,,5 ; 1|AP1|3 ; 1/AP1/3/9 ; 1/AP1/3/9 ; NaN ; NaN
set:1|2|3 ; 1|2|3 ; 3:0,7,8 ; 1|2|3 ; 1/2/3/9 ; 1/2/3/9 ; 15 ; NaN
str:E:TypeError ; a|b|c ; 3:0,x,y ; E:TypeError ; E:TypeError ; E:TypeError ; xy ; caught TypeError
boom:x|y|z ; x|y|z ; 3:0,boom,b ; x|y|z ; x/y/z/9 ; x/y/z/9 ; caught Error boom b ; caught Error boom b
3:1,2,3
object
o0|o1|o2
prop:1|2|3 ; 1|2|3 ; 3:0,4,5 ; 1|2|3 ; 1/2/3/9 ; 1/2/3/9 ; 9 ; 9
next:1|2|3 ; N1|N2|N3 ; 3:0,N4,N5 ; 1|2|3 ; 1/2/3/9 ; N1/N2/N3/9 ; N4N5 ; 9
restored:1|2|3 ; 1|2|3 ; 3:0,4,5 ; 1|2|3 ; 1/2/3/9 ; 1/2/3/9 ; 9 ; 9
iter:1|2|3 ; I|J|K ; 4:0,I,J,K ; 1|2|3 ; 1/2/3/9 ; I/J/K/9 ; IJ ; 9
apply:APPLY(3) ; 1|2|3 ; 3:0,4,5 ; APPLY(3) ; APPLY(3) ; 1/2/3/9 ; 9 ; APPLY(2)
callee:new 123 ; new 123 ; 3:0,4,5 ; new 123 ; 1/2/3/9 ; 1/2/3/9 ; 9 ; 9
end:1|2|3 ; 1|2|3 ; 3:0,4,5 ; 1|2|3 ; 1/2/3/9 ; 1/2/3/9 ; 9 ; 9
EXP
)" 'qjs_aot_spread_fill'
exit $fail
