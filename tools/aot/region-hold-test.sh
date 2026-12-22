#!/bin/bash
#
# region-hold-test.sh -- a region keeps a value it has borrowed alive across a call that drops the field it was read from.
#
# The object is in a cycle, so only a full collection would free it, and the callee allocates enough to run one. A region holds no reference for a
# value that is the root's own `this` or argument; every other borrowed value needs the hold. The check bites on an engine object built with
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
cat > "$W/p.js" <<'JS'
function mk(i) { const a = { val: i, o: null }, b = { o: a }; a.o = b; return a; }
class H {
  #v = null; n = 0;
  fill(k) { const e = new Array(this.n); this.#v = mk(k); return e.length; }
  kill() { const e = new Array(this.n); this.#v = null; this.churn(); return e.length; }
  churn() { let z; for (let i = 0; i < 300; i++) z = mk(-1000000); return 0; }
  run(k) { let s = 0; for (let i = 0; i < 2; i++) { this.fill(k + i); const y = this.#v; s += this.kill() + y.val; } return s; }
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
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || exit 2
grep -q "rg_own_dup(ctx" "$W/u.c" || { echo "FAIL: no region holds a borrowed value"; exit 1; }
clang $CF -I"$W" -ffp-contract=off -c "$W/u.c" -o "$W/u.o" || exit 2
clang $CF -o "$W/run-aot" "$B/run.c" "$W/u.o" "$B/eng.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread || exit 2
want=360000
got=$(QJS_DRC_STRESS_EVERY=0 "$W/run-aot" "$W/p.bc" 2>&1 | head -1)
[ "${got#result }" = "$want" ] || { echo "FAIL region hold: got '$got', want '$want'"; exit 1; }
echo "ok   borrowed value kept across a drop ($got)"
echo "PASS region-hold-test"
