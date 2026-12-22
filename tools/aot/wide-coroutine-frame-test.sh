#!/bin/bash
#
# wide-coroutine-frame-test.sh -- a compiled generator whose frame is wider than the program's register count is parked by the engine's yield.
#
# The unit may compile a body with registers of its own, and the engine then makes the frame that wide. The step that parks a yield, an await or a return has to use the
# width of the frame: with the program's count the yielded value and the depth of the control stack were in other slots than the ones the resumption read. The
# inline yield is switched off here, so every yield goes through the engine. The compiled run must print what the plain run prints.
#
#   tools/aot/wide-coroutine-frame-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/wide-coroutine-frame-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function V(x, y) { this.x = x; this.y = y; }
V.prototype.plus = function (o) { return new V(this.x + o.x, this.y + o.y); };
function len(v) { return v.x * v.x + v.y * v.y; }
function* walk(n, at, by) { var s = 'w'; for (var i = 0; i < n; i++) { at = at.plus(by); var q = i * 0.5; var got = yield at; if (got) s = s + got; q = q + len(at); by = new V(by.x, q % 7); } return s; }
function* map(it, fn) { for (var v of it) yield fn(v); }
function* safe(it, log) { for (var v of it) { var keep = { v: v }; try { var g = yield keep; if (g) log.push('got ' + g + ' ' + keep.v); } catch (e) { log.push('caught ' + e + ' ' + keep.v); yield keep; } finally { log.push('fin ' + keep.v); } } }
function total(it) { var s = 0; for (var v of it) s += typeof v === 'number' ? v : v.v !== undefined ? v.v : v.x + v.y; return s; }
var out = [], t = 0, log = [];
for (var r = 0; r < 400; r++) { t += total(walk(12, new V(1, 2), new V(0.5, 1))) + total(map([1, 2.5, 3], function (x) { return x * 2; })) + total(safe([1, 2, 3], log)); log.length = 0; }
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { return JSON.stringify(g()); } catch (e) { return e.name + ':' + e.message; } };
var g = walk(3, new V(1, 1), new V(1, 0)); out.push([JSON.stringify(g.next()), JSON.stringify(g.next('A')), JSON.stringify(g.next('B')), JSON.stringify(g.next('C')), JSON.stringify(g.next())].join(' '));
g = walk(5, new V(1, 1), new V(1, 0)); g.next(); out.push(JSON.stringify(g.return({ r: 1 })) + JSON.stringify(g.next()));
g = walk(5, new V(1, 1), new V(1, 0)); g.next(); out.push(attempt(function () { return g.throw(new TypeError('in')); }) + JSON.stringify(g.next()));
g = safe([1, 2, 3], log = []); g.next(); g.next('x'); g.throw('T'); g.next(); out.push(JSON.stringify(g.return(9)) + ' ' + log.join());
var many = [], junk = []; for (var k = 0; k < 500; k++) { many.push(walk(50, new V('s' + k, k), new V(k * 0.5, 1)), map([{ v: k }, [k], 'str' + k], function (x) { return [x]; }), safe([{ k: k }], log = [])); }
var sum = ''; for (var j = 0; j < 6; j++) { for (k = 0; k < many.length; k++) { var n = many[k].next('p' + j); if (k % 299 === 0) sum += JSON.stringify(n.value === undefined ? null : n.value).slice(0, 40) + ';'; } for (k = 0; k < 30000; k++) junk[k % 200] = { a: 'j' + k, b: [k] }; }
out.push(sum);
many.length = 0; for (k = 0; k < 30000; k++) junk[k % 200] = { a: 'j' + k, b: [k] };
var self = {}; self.g = map([self, self], function (x) { return x; }); self.g.next(); self = null;
out.push('after ' + total(walk(12, new V(1, 2), new V(0.5, 1))) + ' ' + total(map(map([1, 2, 3], function (x) { return x + 0.5; }), function (x) { return x * 2; })));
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
  QJS_AOT_NOINLYIELD=1 "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  awk '/^    \{ \{0x/ { n++ } END { exit !n }' "$p/u.c" && ! grep -q "QJS_AOT_OFF_SF_RV_OWNS_REGS) = 1" "$p/u.c" || { echo "FAIL $1: a yield is parked in the compiled body"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS wide-coroutine-frame-test" || { echo "FAIL wide-coroutine-frame-test"; exit 1; }
