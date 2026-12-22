#!/bin/bash
#
# generator-forof-resume-test.sh -- a generator suspended inside a for-of or a try goes on in its compiled body.
#
# The open loop's and the try's records stay with the parked frame. The generators are resumed with next, return and throw, at every suspension, over iterators that count their
# closing, with predicates that throw. The compiled run must print what the plain run prints.
#
#   tools/aot/generator-forof-resume-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/generator-forof-resume-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function* filt(data, fn) { let i = 0; for (let d of data) { if (!fn(d, i++)) continue; yield d; } }
function* nest(as, log) { for (let a of as) { try { for (let b of a) { let got = yield a.length * 100 + b; if (got) log.push('got ' + got); } } catch (e) { log.push('caught ' + e); yield -1; } finally { log.push('fin'); } } return 'end'; }
function* pairs(m) { for (const [k, v] of m) yield k + '=' + v; }
function sum(it) { let s = 0; for (const x of it) s += typeof x === 'number' ? x : x.length; return s; }
function even(x) { return (x & 1) === 0; }
var arr = []; for (var i = 0; i < 60; i++) arr.push(i);
var map = new Map([['a', 1], ['bb', 2], ['ccc', 'x']]), out = [], t = 0, log = [];
for (var r = 0; r < 300; r++) { t += sum(filt(filt(arr, even), even)) + sum(pairs(map)) + sum(nest([[1, 2], [3]], log)); if (r % 50 === 0) log = []; }
out.push('train ' + t + ' ' + log.length);
if (!TRAIN) (0, eval)(`
var closed = 0, src = function (n, bad) { var i = 0; return { [Symbol.iterator]: function () { return { next: function () { if (i === bad) throw new Error('src'); return { value: i, done: i++ >= n }; }, return: function (v) { closed++; return {}; } }; } }; };
var attempt = function (g) { try { return JSON.stringify(g()); } catch (e) { return e.name + ':' + e.message; } };
var g = filt(src(9), even); out.push([g.next().value, g.next().value, JSON.stringify(g.return(7)), JSON.stringify(g.next()), closed].join(' '));
g = filt(src(9), even); g.next(); out.push(attempt(function () { return g.throw(new Error('in')); }) + ' ' + closed + ' ' + JSON.stringify(g.next()));
g = filt(src(9), even); out.push('unstarted ' + JSON.stringify(g.return(3)) + ' ' + closed);
g = filt(src(9), function (x) { if (x === 3) throw new TypeError('pred'); return true; }); out.push([g.next().value, g.next().value, g.next().value, attempt(function () { return g.next(); }), closed].join(' '));
g = filt(src(9, 4), even); out.push(attempt(function () { return sum(g); }) + ' ' + closed);
for (var x of filt(src(9), even)) if (x === 4) break; out.push('break ' + closed);
log = []; g = nest([[1, 2], [3, 4], src(3)], log); out.push([g.next().value, g.next('A').value, g.throw('T').value, g.next('B').value, g.next('C').value].join(' ') + ' ' + log.join(','));
out.push(JSON.stringify(g.return('R')) + ' ' + log.join(',') + ' ' + JSON.stringify(g.next()));
g = nest([[1], [2]], log = []); var all = []; for (var n = g.next(); !n.done; n = g.next(all.length)) all.push(n.value); out.push(all.join(' ') + ' ' + n.value + ' ' + log.join(','));
var many = []; for (var k = 0; k < 400; k++) { many.push(filt([{ v: 'o' + k }, 'str' + k, k * 0.5, [k]], function () { return true; })); many[k].next(); } var junk = []; for (k = 0; k < 20000; k++) junk[k % 100] = { a: 'j' + k };
var j = ''; for (k = 0; k < 400; k += 57) j += many[k].next().value + '|' + many[k].next().value + '|' + many[k].next().value[0] + ' '; out.push(j);
g = filt([1, 2, 3], function (d) { if (d === 2) { try { g.next(); } catch (e) { out.push('running ' + e.name); } } return true; }); out.push('reenter ' + sum(g));
var AI = Object.getPrototypeOf([][Symbol.iterator]()), on = AI.next, calls = 0; AI.next = function () { calls++; return on.call(this); }; out.push('patched ' + sum(filt([1, 2, 3, 4], even)) + ' ' + calls); AI.next = on;
out.push('after ' + sum(filt(arr, even)));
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
  H=$(sed -n 's/^F \([0-9a-f]*\) name=filt .*/\1/p' "$p.qjsprof" | head -1); awk -v h="aot_s_$H(" 'index($0, h) && !/;$/ { on = 1 } on && /^}/ { exit } on' "$p/u.c" | grep -q "case [0-9]*: goto osrs_" || { echo "FAIL $1: the generator is not entered at its yield"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS generator-forof-resume-test" || { echo "FAIL generator-forof-resume-test"; exit 1; }
