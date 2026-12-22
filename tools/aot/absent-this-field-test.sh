#!/bin/bash
#
# absent-this-field-test.sh -- a method that reads a field of `this` some instances never got (`return this.kid == null`) runs compiled for them too.
#
# The field is then added, deleted, put on the prototypes as data and as a getter, and read through a proxy and many shapes, by code the analysis cannot see. The compiled
# run must print what the plain run prints.
#
#   tools/aot/absent-this-field-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/absent-this-field-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function Node(k) { this.box = k; }
Node.prototype.leaf = function () { return this.kid == null; };
Node.prototype.kidOf = function () { return this.kid; };
function mk(k, d) { var n = new Node(k); if (d > 0) { n.kid = mk(k + 1, d - 1); n.other = mk(k + 2, d - 1); } return n; }
function count(n) { var st = [n], c = 0, l = 0; while (st.length) { var x = st.pop(); c++; if (x.leaf()) l += x.box; else { st.push(x.kid); st.push(x.other); if (x.kidOf() !== x.kid) c += 1000; } } return c * 1000 + l; }
var root = mk(1, 5), t = 0, out = [];
for (var r = 0; r < 300; r++) t += count(root);
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var a = new Node(1), P = Node.prototype, two = function (o) { return o.leaf() + ',' + String(o.kidOf() && 1); };
var many = function (o) { var s = ''; for (var i = 0; i < 40; i++) s = two(o); return s; };
out.push('absent ' + many(a)); a.kid = undefined; out.push('undef ' + many(a)); a.kid = null; out.push('null ' + many(a)); a.kid = 0; out.push('zero ' + many(a)); delete a.kid; out.push('deleted ' + many(a));
P.kid = 5; out.push('proto ' + many(a)); P.kid = null; out.push('protonull ' + many(a)); delete P.kid; out.push('gone ' + many(a));
Object.defineProperty(P, 'kid', { configurable: true, get: function () { return this.box > 1 ? 7 : null; } }); out.push('getter ' + many(a) + ' ' + many(new Node(2))); delete P.kid;
Object.prototype.kid = 'top'; out.push('top ' + many(a)); delete Object.prototype.kid; out.push('untop ' + many(a));
var px = Object.create(new Proxy(P, { get: function (t, k) { return k === 'kid' ? 9 : t[k]; } })); out.push('proxy ' + many(px));
for (var i = 0; i < 30; i++) { var o = new Node(i); for (var j = 0; j < i; j++) o['f' + j] = j; if (i % 3 === 0) o.kid = i; if (i % 10 === 0) out.push('shape' + i + ' ' + many(o)); }
var pr = ''; [5, 'str', true, null, undefined].forEach(function (v) { try { pr += P.leaf.call(v) + ';'; } catch (e) { pr += e.name + ';'; } }); out.push('prim ' + pr);
out.push('after ' + count(mk(3, 4)));
`);
globalThis.result = out.join('\n');
JS
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "q2_abs_hit(ctx, &ab_[0-9]*, _t," "$p/u.c" || { echo "FAIL $1: the read of this has no absent form"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS absent-this-field-test" || { echo "FAIL absent-this-field-test"; exit 1; }
