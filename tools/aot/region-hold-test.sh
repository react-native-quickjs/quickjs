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
run() {
  local n=$1 want=$2 got e
  "$B/qjsc" --aot-input "$W/$n.js" "$W/$n.bc" > /dev/null || exit 2
  QJS_AOT_PROFILE_OUT="$W/$n.qjsprof" "$B/run-prof" "$W/$n.bc" > /dev/null || exit 2
  "$gen" --out "$W/$n.c" --layout-header "$W/$n-l.h" --profile "$W/$n.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/$n.bc" > "$W/$n-gen.log" 2>&1 || exit 2
  grep -q "rg_own_dup(ctx\|rg_own_put(ctx" "$W/$n.c" || { echo "FAIL $n: no region holds a value"; exit 1; }
  clang $CF -I"$W" -ffp-contract=off -c "$W/$n.c" -o "$W/$n.o" || exit 2
  clang $CF -o "$W/run-$n" "$B/run.c" "$W/$n.o" "$B/eng.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread || exit 2
  for e in 0 7 61; do
    got=$(QJS_DRC_STRESS_EVERY=$e "$W/run-$n" "$W/$n.bc" 2>&1 | head -1)
    [ "${got#result }" = "$want" ] || { echo "FAIL $n every $e: got '$got', want '$want'"; exit 1; }
  done
  echo "ok   $n ($want at 0, 7 and 61)"
}
run p 720000
run result 360000
echo "PASS region-hold-test"
