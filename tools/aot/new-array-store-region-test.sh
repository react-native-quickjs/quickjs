#!/bin/bash
#
# new-array-store-region-test.sh -- a region's element store into an array just made: such an array holds its elements uncounted, so the store takes and releases no reference.
#
#   tools/aot/new-array-store-region-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/new-array-store-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/fresh.js" <<'JS'
var TRAIN = false;
function Item(k) { this.k = k; this.sub = { k: k + 1 }; }
function Box(k) { this.list = [new Item(k + 2), new Item(k + 4)]; }
function fill(n, k) { var a = new Array(n); for (var i = 0; i < n; i++) a[i] = new Item(k + i); return a; }
function app(n, k) { var a = []; for (var i = 0; i < n; i++) a[i] = new Item(k + i); return a; }
function sum(a) { var s = 0; for (var i = 0; i < a.length; i++) s += a[i].k + a[i].sub.k; return s; }
function drop(b, n) { for (var i = 0; i < n; i++) b.list[i] = null; return n; }
function clear(k) { var b = new Box(k), x = b.list[0]; b.list[0] = null; b.list[1] = x; return b.list[1].sub.k; }
function all(k) {
  var a = fill(4, k), b = app(5, k), s = sum(a) + sum(b);
  a[1] = b[2]; b[0] = a[3]; a[2] = a[1]; b[4] = new Item(k);
  return s + sum(a) * 3 + sum(b) + drop(new Box(k), 1) + drop(new Box(k), 2) + clear(k);
}
var out = [], i, a = 0;
for (i = 0; i < 20000; i++) a = (a + all(i & 1023)) | 0;
out.push("train " + a);
if (!TRAIN) for (i = 0; i < 12; i++) out.push(all(i));
globalThis.result = out.join("\n");
JS
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "rg_put_elem(ctx, r" "$p/u.c" || { echo "FAIL $1: no region stores an element"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one fresh && echo "PASS new-array-store-region-test" || { echo "FAIL new-array-store-region-test"; exit 1; }
