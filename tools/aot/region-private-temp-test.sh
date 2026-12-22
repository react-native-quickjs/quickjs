#!/bin/bash
#
# region-private-temp-test.sh -- a private field read into the register that held a temporary object is the field's value, not that object.
#
# The temporary is an object the region keeps in registers, and the next private read lands in the register it was passed in. The line cap is off, so that every call is expanded.
# The compiled output must equal the interpreter's.
#   tools/aot/region-private-temp-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-private-temp-test}
mkdir -p "$W"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -DQJS_AOT=1 -I$S -w"
cat > "$W/t.js" <<'JS'
class V {
  #x = 0; #y = 0;
  constructor(x, y) { this.#x = x; this.#y = y; }
  static sub(a, b) { return new V(a.#x - b.#x, a.#y - b.#y); }
  static mul(a, k) { return new V(a.#x * k, a.#y * k); }
  flip() { this.#y *= -1; }
  sum() { return this.#x * 3 + this.#y; }
}
class C {
  #pos; #s; #e; #u;
  constructor() { this.#pos = new V(0.5, 7.25); this.#s = new V(1.5, 2.5); this.#e = new V(3.25, 0.5); this.#u = new V(0.25, 1.75); }
  ray(n) {
    let t = 0;
    for (let i = 0; i < n; i++) {
      const p = V.sub(this.#s, V.sub(V.mul(this.#e, i * 0.5), V.mul(this.#u, i * 0.25)));
      p.flip();
      const d = V.sub(p, this.#pos);
      t += d.sum();
    }
    return t;
  }
}
function main() {
  const c = new C();
  let t = 0;
  for (let i = 0; i < 400; i++) t += c.ray(10 + (i & 3));
  return t;
}
globalThis.result = main();
if (typeof print === 'function') print(globalThis.result);
JS
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
want=$(QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" 2>&1 | head -1)
QJS_AOT_FN_LINE_CAP=0 QJS_AOT_REGION_WHY=1 "$gen" --out "$W/t.c" --layout-header "$W/t-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || exit 2
grep -aq "is virtual" "$W/gen.log" || { echo "FAIL: no object is kept in registers"; exit 1; }
clang $CF -I"$W" -ffp-contract=off -c "$W/t.c" -o "$W/t.o" || exit 2
clang $CF -o "$W/run-aot" "$B/run.c" "$W/t.o" "$B/eng.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread || exit 2
got=$("$W/run-aot" "$W/t.bc" 2>&1 | head -1)
[ -n "$want" ] && [ "${got#result }" = "${want#result }" ] || { echo "FAIL: got '$got', want '$want'"; exit 1; }
echo "PASS region-private-temp-test ($want)"
