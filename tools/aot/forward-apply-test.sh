#!/bin/bash
#
# forward-apply-test.sh -- a call of `function f() { return G.apply(this, arguments); }` runs G in the caller's region.
#
# The loop calls a method that is the forwarder (and one that forwards with `call`). The same program then runs with a target that throws (its stack
# still names the forwarder), a target replaced after the profile, Function.prototype.apply replaced, an own `apply` on the target, more and fewer
# arguments than the target takes, a null receiver and a receiver that changes shape: each gives the plain run's answers.
#
#   tools/aot/forward-apply-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/forward-apply-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.tmpl" <<'JS'
function targetFn(a, b) { return (a * 3 + b + (this === null ? 0 : this.k)) | 0; }
function fwdCall(a, b) { return targetFn.call(this, a, b); }
function fwdApply() { return targetFn.apply(this, arguments); }
function k_forward_apply(n, o) {
  var self = o || { k: 5, fwdCall: fwdCall, fwdApply: fwdApply }, i, h = 0;
  for (i = 0; i < n; i++) {
    h = (h * 31 + self.fwdCall(i, 1) + self.fwdApply(i, 2)) | 0;
@LOOP@
  }
  return h;
}
var r = [k_forward_apply(30000), k_forward_apply(30000)];
@TAIL@
var text = r.map(String).join(','), hsh = 0, j;
for (j = 0; j < text.length; j++) hsh = (hsh * 31 + text.charCodeAt(j)) | 0;
globalThis.result = hsh;
print(text);
JS
mk() { sed -e "s&@LOOP@&$1&" -e "s&@TAIL@&$2&" "$W/p.tmpl"; }
mk "" "" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1 --min-loop-iters 1 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
n=$(grep -c 'forwarded at pc' "$W/u.c")
[ "$n" -ge 1 ] || { echo "FAIL forward apply: the forwarder is not expanded ($n)"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
bad=0
while IFS='|' read -r LP_ TL_; do
  mk "$LP_" "$TL_" > "$W/v.js"
  "$B/qjsc" --aot-input "$W/v.js" "$W/v.bc" > /dev/null || exit 2
  "$W/run-plain" "$W/v.bc" > "$W/plain.txt" 2>&1
  "$W/run-aot" "$W/v.bc" > "$W/aot.txt" 2>&1
  if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL forward apply with [$LP_] [$TL_]"; diff "$W/plain.txt" "$W/aot.txt" | head -4; bad=1; fi
done <<'CASES'
|
|targetFn = function (a, b) { return a - b; }; r.push(k_forward_apply(100));
|Function.prototype.apply = function () { return 77; }; r.push(k_forward_apply(100));
|targetFn.apply = function () { return 55; }; r.push(k_forward_apply(100));
|r.push(k_forward_apply(100, { k: 1, fwdCall: fwdCall, fwdApply: fwdApply, extra: 1 }));
|r.push(k_forward_apply(100, { k: "s", fwdCall: fwdCall, fwdApply: fwdApply }));
|r.push(k_forward_apply(100, { k: 2, fwdCall: fwdCall, fwdApply: function () { return targetFn.apply(null, arguments); } }));
|r.push(k_forward_apply(100, { k: 2, fwdCall: fwdCall, fwdApply: function (a, b) { return a * b; } }));
|targetFn = function (a, b) { if (a > 50) throw new RangeError('x' + a); return a; }; try { k_forward_apply(100); } catch (e) { r.push(e.name, e.stack.split(String.fromCharCode(10)).filter(function (l) { return /fwdApply/.test(l); }).length); }
|targetFn = function (a, b) { if (a > 50) return k_forward_apply(1, { k: 9, fwdCall: fwdCall, fwdApply: fwdApply }); return a; }; r.push(k_forward_apply(100));
|r.push(k_forward_apply(100, { k: 5, fwdCall: fwdCall, get fwdApply() { return fwdApply; } }));
CASES
[ $bad = 0 ] && echo "ok   forward apply: a throwing target, replaced target and apply, own apply, other receivers and recursion equal the plain run"
exit $bad
