#!/bin/bash
#
# region-hold-test.sh -- a region keeps a value it has borrowed alive across a call that drops the field it was read from.
#
# The object is in a cycle, so only a full collection would free it, and the callee allocates enough to run one. A region holds no reference for a
# value that is the root's own `this` or argument; every other borrowed value needs the hold, a young one too. The check bites on an engine object built with
# -DQJS_DRC_STRESS_ALLOC=1 in <bind-dir> (with a plain engine it only compares the output).
#
#   tools/aot/region-hold-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-hold-test}
mkdir -p "$W"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -DQJS_AOT=1 -I$S -w"
# p: a field's value, borrowed, goes to a method while the method's callee drops the field. result: a call's result that the callee also stored in the field.
cat > "$W/p.js" <<'JS'
function mk(i) { const a = { val: i, o: null }, b = { o: a }; a.o = b; return a; }
class H {
  #v = null; n = 0;
  fill(k) { const e = new Array(this.n); this.#v = mk(k); return e.length; }
  kill() { const e = new Array(this.n); this.#v = null; this.churn(); return e.length; }
  churn() { let z; for (let i = 0; i < 300; i++) z = mk(-1000000); return 0; }
  use(y) { let s = 0; for (let i = 0; i < 2; i++) { s += this.kill() + y.val; } return s; }
  run(k) { let s = 0; for (let i = 0; i < 2; i++) { this.fill(k + i); s += this.use(this.#v); } return s; }
}
function main() {
  let t = 0;
  const h = new H();
  for (let i = 0; i < 600; i++) t = (t + h.run(i)) | 0;
  return t;
}
globalThis.result = main();
print(globalThis.result);
JS
sed -e 's|^  fill(k) .*|  make(k) { const e = new Array(this.n); const a = mk(k); this.#v = a; return a; }|' \
    -e 's|^  use(y) .*|  zero() { return 0; }|' \
    -e 's|^  run(k) .*|  run(k) { let s = 0; for (let i = 0; i < 2; i++) { const y = this.make(k + i); s += this.kill() + y.val + this.zero(); } return s; }|' \
    "$W/p.js" > "$W/result.js"
# The same drop reached in every other way a region can lose a value: a plain field, an element, a closure variable, a global variable, the first link of a two-field path, a setter, and a method that
# a conversion runs. The analysis that leaves a hold out must see each of them.
sed -e 's|#v|v|g' "$W/p.js" > "$W/field.js"
sed -e 's|#v = null; n = 0;|v = [null]; n = 0;|' -e 's|this\.#v|this.v[0]|g' "$W/p.js" > "$W/element.js"
sed -e 's|^class H {|const H = (function () { let cv = null; return class H {|' -e 's|^  #v = null; n = 0;|  n = 0;|' -e 's|this\.#v|cv|g' -e 's|^}$|}; })();|' "$W/p.js" |
  awk '/^function main/ { m = 1 } m && /^}; }\)\(\);$/ { print "}"; next } { print }' > "$W/closure.js"
sed -e 's|^class H {|var gv = null;\nclass H {|' -e 's|^  #v = null; n = 0;|  n = 0;|' -e 's|this\.#v|gv|g' "$W/p.js" > "$W/global.js"
sed -e 's|#v = null; n = 0;|q = { w: null }; n = 0;|' -e 's|this\.#v = mk(k)|this.q = { w: mk(k) }|' -e 's|this\.#v = null|this.q = { w: null }|' -e 's|this\.#v|this.q.w|g' "$W/p.js" > "$W/link.js"
sed -e 's|^  kill() {.*|  set gone(x) { const e = new Array(this.n); this.#v = x; this.churn(); }\n  kill() { this.gone = null; return 0; }|' "$W/p.js" > "$W/setter.js"
sed -e 's|^  kill() {.*|  toString() { const e = new Array(this.n); this.#v = null; this.churn(); return ""; }\n  kill() { return `${this}`.length; }|' "$W/p.js" > "$W/convert.js"
# The parameter is overwritten while a copy of its old value is still read.
sed -e 's|^  use(y) .*|  use(y) { let s = 0; const z = y; y = null; for (let i = 0; i < 2; i++) { s += this.kill() + z.val; } return y === null ? s : 0; }|' "$W/p.js" > "$W/arg.js"
run() {
  local n=$1 want=$2 got e
  "$B/qjsc" --aot-input "$W/$n.js" "$W/$n.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$W/$n.qjsprof" "$B/run-prof" "$W/$n.bc" > /dev/null || return 2
  "$gen" --out "$W/$n.c" --layout-header "$W/$n-l.h" --profile "$W/$n.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/$n.bc" > "$W/$n-gen.log" 2>&1 || return 2
  grep -q "rg_own_dup(ctx\|rg_own_put(ctx" "$W/$n.c" || { echo "FAIL $n: no region holds a value"; return 1; }
  clang $CF -I"$W" -ffp-contract=off -c "$W/$n.c" -o "$W/$n.o" || return 2
  clang $CF -o "$W/run-$n" "$B/run.c" "$W/$n.o" "$B/eng.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread || return 2
  for e in 0 7 61; do
    got=$(QJS_DRC_STRESS_EVERY=$e "$W/run-$n" "$W/$n.bc" 2>&1 | head -1)
    [ "${got#result }" = "$want" ] || { echo "FAIL $n every $e: got '$got', want '$want'"; return 1; }
  done
  echo "ok   $n ($want at 0, 7 and 61)"
}
# What the analysis finds, name by name. The call stays out of line because it recurses, and nothing in the program hides what it does. `want` is a name the callee may drop, which the analysis
# must list for the region of `use` or `run`; `own` reads a field of an object the region made and then stores over it, so the value read needs a hold of its own.
names() {
  local n=$1 want=$2 fn=$3 decl='#v = null;' get='this.#v' set='this.#v = X;' extra= drop= run=
  case $n in
    n-field) decl='v = null;'; get='this.v'; set='this.v = X;' ;;
    n-link) decl='q = new Q(null);'; get='this.q.w'; set='this.q = new Q(X);' ;;
    n-getter) extra='get gone() { this.#v = null; return 0; }'; drop='this.n = this.gone;' ;;
    n-convert) extra='valueOf() { this.#v = null; return 0; }'; drop='this.n = this * 1;' ;;
    n-none) drop='this.n = 0;' ;;
    n-own) drop='this.n = 0;'
      run='run(k) { let s = 0; for (let i = 0; i < 2; i++) { const q = new Q(mk(k)); const y = q.w; q.w = null; s += this.kill(1) + y.val; } return s; }' ;;
  esac
  [ -n "$drop" ] || drop=${set/X/null}
  [ -n "$run" ] || run="run(k) { let s = 0; for (let i = 0; i < 2; i++) { this.fill(k); s += this.use($get); } return s; }"
  cat > "$W/$n.js" <<JS
class N { val = 0; o = null; constructor(i) { this.val = i; } }
class Q { w = null; constructor(x) { this.w = x; } }
function mk(i) { const a = new N(i), b = new N(0); b.o = a; a.o = b; return a; }
class H {
  $decl n = 0;
  $extra
  fill(k) { ${set/X/mk(k)} }
  kill(d) { if (d > 0) return this.kill(d - 1); $drop return this.churn(40); }
  churn(d) { mk(-1000000); return d > 0 ? this.churn(d - 1) : 0; }
  use(y) { let s = 0; for (let i = 0; i < 2; i++) { s += this.kill(1) + y.val; } return s; }
  $run
}
function main() { let t = 0; const h = new H(); for (let i = 0; i < 600; i++) t = (t + h.run(i)) | 0; return t; }
globalThis.result = main();
print(globalThis.result);
JS
  QJS_AOT_KEEPWHY=1 run "$n" "$4" || return 1
  grep -a "^keepwhy: $fn:.*reaches" "$W/$n-gen.log" > "$W/$n.names"
  grep -q ANYTHING "$W/$n.names" && { echo "FAIL $n: the program is not one the analysis can follow"; return 1; }
  grep -q " names.* $want\( \|$\)" "$W/$n.names" || { echo "FAIL $n: $want is not among the names stored: $(cat "$W/$n.names")"; return 1; }
  [ "$n" != n-none ] || ! grep -q "#v" "$W/$n.names" || { echo "FAIL $n: #v is listed, and nothing stores it"; return 1; }
  if [ "$n" = n-own ]; then
    QJS_AOT_REGION_NOOVER=1 "$gen" --out "$W/$n-no.c" --layout-header "$W/$n-no.h" --profile "$W/$n.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/$n.bc" > /dev/null 2>&1 || return 2
    [ "$(grep -c 'rg_own_dup(ctx, &rgo_' "$W/$n.c")" -gt "$(grep -c 'rg_own_dup(ctx, &rgo_' "$W/$n-no.c")" ] || { echo "FAIL $n: the value read before the store has no hold"; return 1; }
  fi
}
pids=
bad=0
for n in p arg field element closure global link setter convert; do run $n 720000 & pids="$pids $!"; done
run result 360000 & pids="$pids $!"
for i in $pids; do wait "$i" || bad=1; done
pids=
for a in "n-private #v use 718800" "n-field v use 718800" "n-link q use 718800" "n-getter #v use 718800" "n-convert #v use 718800" "n-none n use 718800" "n-own n run 359400"; do names $a & pids="$pids $!"; done
for i in $pids; do wait "$i" || bad=1; done
[ $bad = 0 ] || exit 1
echo "PASS region-hold-test"
