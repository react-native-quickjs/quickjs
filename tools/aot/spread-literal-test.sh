#!/bin/bash
#
# An array literal with spreads, `[x, ...a, 0, ...b]`, is built by one helper call in compiled code: at its final size when every iterable is a
# pristine packed Array and it is short, otherwise as the bytecode builds it. Trained on arrays, then run with empty and long arrays, holes
# (with and without an indexed Array.prototype property), a Set, strings, non-iterables, an array-like, a generator, an array with its own
# iterator, a patched ArrayIterator next and Array.prototype[Symbol.iterator], and an iterator that throws: the compiled results must equal
# the interpreter's and node's.
#
#   tools/aot/spread-literal-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/spread-literal-test}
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
cat > "$W/sl.js" <<'JS'
var TRAIN = false;
function m2(a, b) { return [...a, ...b]; }
function m3(x, a, b) { return [x, ...a, 0, ...b]; }
function mlen(a, b) { var r = [...a, ...b]; r.push("p"); return r.length + ":" + r.join(","); }
function mone(a) { var r = [...a]; r[0] = "c"; return r; }
function h(n, a, b) { var s = "", i, r; for (i = 0; i < n; i++) { r = m2(a, b); s = r.length + "=" + r.join(","); } return s; }
function h3(n, a, b) { var s = "", i, r; for (i = 0; i < n; i++) { r = m3(i & 1, a, b); s = r.length + "=" + r.join(","); } return s; }
function hl(n, a, b) { var s = "", i; for (i = 0; i < n; i++) s = mlen(a, b); return s; }
function ho(n, a) { var s = "", i, r; for (i = 0; i < n; i++) { r = mone(a); s = r.join(",") + "|" + a.join(","); } return s; }
var N = TRAIN ? 20000 : 3, out = [];
function all(tag, a, b) {
  var fs = [function () { return h(N, a, b); }, function () { return h3(N, a, b); }, function () { return hl(N, a, b); },
            function () { return ho(N, a); }], res = [], k;
  for (k = 0; k < fs.length; k++) { try { res.push(fs[k]()); } catch (e) { res.push("E:" + e.constructor.name); } }
  out.push(tag + ":" + res.join(" ; "));
}
all("base", [1, 2, 3], [4, 5]);
if (!TRAIN) {
  all("empty", [], []);
  all("objs", [{}, "s"], [null, undefined]);
  all("long", [1, 2, 3, 4, 5, 6], [7, 8, 9, 10]);
  var holey = [1, , 3];
  all("holey", holey, [, 5]);
  Array.prototype[1] = "AP1";
  all("holeyproto", holey, [, 5]);
  delete Array.prototype[1];
  all("set", [1, 2], new Set([7, 8]));
  all("str", "abc", "xy");
  all("num", [1], 5);
  all("undef", [1], undefined);
  all("arraylike", [1], { length: 2, 0: "a", 1: "b" });
  var g = function* () { yield "g1"; yield "g2"; };
  all("gen", [1], { [Symbol.iterator]: g });
  var arrx = [1, 2, 3]; arrx.foo = 1; all("prop", arrx, [4, 5]);
  var own = [1, 2]; own[Symbol.iterator] = function* () { yield "own"; }; all("ownit", own, [4]);
  var ip = Object.getPrototypeOf([][Symbol.iterator]()), onext = ip.next;
  ip.next = function () { var r = onext.call(this); if (!r.done) r.value = "N" + r.value; return r; };
  all("next", [1, 2, 3], [4, 5]);
  ip.next = onext;
  all("restored", [1, 2, 3], [4, 5]);
  var oit = Array.prototype[Symbol.iterator];
  Array.prototype[Symbol.iterator] = function* () { yield "I"; };
  all("iter", [1, 2, 3], [4, 5]);
  Array.prototype[Symbol.iterator] = oit;
  var thr = { [Symbol.iterator]: function () { return { next: function () { throw new RangeError("it"); } }; } };
  all("throws", [1], thr);
  all("end", [1, 2, 3], [4, 5]);
}
(typeof print === "function" ? print : console.log)(out.join("\n"));
JS
one sl "$(cat <<'EXP'
base:5=1,2,3,4,5 ; 7=0,1,2,3,0,4,5 ; 6:1,2,3,4,5,p ; c,2,3|1,2,3
empty:0= ; 2=0,0 ; 1:p ; c|
objs:4=[object Object],s,, ; 6=0,[object Object],s,0,, ; 5:[object Object],s,,,p ; c,s|[object Object],s
long:10=1,2,3,4,5,6,7,8,9,10 ; 12=0,1,2,3,4,5,6,0,7,8,9,10 ; 11:1,2,3,4,5,6,7,8,9,10,p ; c,2,3,4,5,6|1,2,3,4,5,6
holey:5=1,,3,,5 ; 7=0,1,,3,0,,5 ; 6:1,,3,,5,p ; c,,3|1,,3
holeyproto:5=1,AP1,3,,5 ; 7=0,1,AP1,3,0,,5 ; 6:1,AP1,3,,5,p ; c,AP1,3|1,AP1,3
set:4=1,2,7,8 ; 6=0,1,2,0,7,8 ; 5:1,2,7,8,p ; c,2|1,2
str:5=a,b,c,x,y ; 7=0,a,b,c,0,x,y ; 6:a,b,c,x,y,p ; E:TypeError
num:E:TypeError ; E:TypeError ; E:TypeError ; c|1
undef:E:TypeError ; E:TypeError ; E:TypeError ; c|1
arraylike:E:TypeError ; E:TypeError ; E:TypeError ; c|1
gen:3=1,g1,g2 ; 5=0,1,0,g1,g2 ; 4:1,g1,g2,p ; c|1
prop:5=1,2,3,4,5 ; 7=0,1,2,3,0,4,5 ; 6:1,2,3,4,5,p ; c,2,3|1,2,3
ownit:2=own,4 ; 4=0,own,0,4 ; 3:own,4,p ; c|1,2
next:5=N1,N2,N3,N4,N5 ; 7=0,N1,N2,N3,0,N4,N5 ; 6:N1,N2,N3,N4,N5,p ; c,N2,N3|1,2,3
restored:5=1,2,3,4,5 ; 7=0,1,2,3,0,4,5 ; 6:1,2,3,4,5,p ; c,2,3|1,2,3
iter:2=I,I ; 4=0,I,0,I ; 3:I,I,p ; c|1,2,3
throws:E:RangeError ; E:RangeError ; E:RangeError ; c|1
end:5=1,2,3,4,5 ; 7=0,1,2,3,0,4,5 ; 6:1,2,3,4,5,p ; c,2,3|1,2,3
EXP
)" 'qjs_aot_spread_array'
exit $fail
