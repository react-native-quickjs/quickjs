#!/bin/bash
#
# loop-reclaim-test.sh -- a compiled loop that calls or makes objects frees what is parked at count zero as often as an interpreted one.
#
# The check reads zct_len and zct_limit beside zct_nobj, so their order in the runtime is tested first. The program drops trees, strings, closures and cycles from loops
# that keep some of them in locals, arrays and closures. The compiled run must print what the plain run prints.
#
#   tools/aot/loop-reclaim-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/loop-reclaim-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/reclaim.js" <<'JS'
var TRAIN = false;
function Item(k, next) { this.k = k; this.next = next; this.tag = "t" + k; }
function tree(d, k) { return d == 0 ? [k, k + 1, "s" + k] : { l: tree(d - 1, k), r: tree(d - 1, k + 1) }; }
function weigh(t) { if (!t) return 1; return t.r ? weigh(t.l) + weigh(t.r) : t[0] + t[1] + t[2].length; }
/* a value taken out of its holder stays live across the turns that drop the rest */
function churn(n, keep) {
  var s = 0, i, held = null, prev = null, last = "", list = null;
  for (i = 0; i < n; i++) {
    var t = tree(3, i); s = (s + weigh(t)) | 0;
    if (i % 5 == 0) { held = t.l; t.l = null; }
    if (held) s = (s + weigh(held)) | 0;
    list = new Item(i, i % 64 == 0 ? null : list); s = (s + list.tag.length + (list.next ? list.next.k : 0)) | 0;
    last = last.length > 200 ? "" : last + list.tag; if (i % 7 == 0) keep[i % 16] = { t: t, s: last, f: function () { return t; } };
    prev = keep[(i * 3) % 16]; if (prev && prev.f) s = (s + prev.s.length + (prev.f() === prev.t ? 1 : 1000)) | 0;
    if (i % 11 == 0) { var c = { a: null, b: tree(1, i) }; c.a = c; }
  }
  return s + last.length;
}
var out = [], i, a = 0, keep = [];
for (i = 0; i < 12; i++) a = (a + churn(700, keep)) | 0;
out.push("train " + a);
if (!TRAIN) {
  for (i = 0; i < 12; i++) out.push(churn(400 * i + 1, i & 1 ? keep : []));
  var big = []; for (i = 0; i < 400; i++) big.push(tree(4, i));
  out.push(churn(3000, big)); out.push(big.reduce(function (x, t) { return x + weigh(t.t || t); }, 0));
}
globalThis.result = out.join("\n");
JS
# zct_len, zct_cap, zct_nobj and zct_limit: consecutive 32-bit words
[ "$(grep -A3 '^    uint32_t zct_len;' "$S/quickjs.c" | tr -d ' \n')" = "uint32_tzct_len;uint32_tzct_cap;uint32_tzct_nobj;uint32_tzct_limit;" ] || { echo "FAIL loop-reclaim-test: the runtime's zct words are not consecutive"; exit 1; }
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "Q2_POLL_HITD(ctx)" "$p/u.c" || { echo "FAIL $1: no loop asks for the parked values"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one reclaim && echo "PASS loop-reclaim-test" || { echo "FAIL loop-reclaim-test"; exit 1; }
