#!/bin/bash
#
# rare-operands-test.sh -- operands a hot function meets now and then do not switch it off.
#
# A function left too often is switched off for good. These operands are served in place: an ordering with undefined, parseInt of a fraction, a bitwise operator or shift on
# undefined, null and booleans, a method read from a string, codePointAt on surrogate pairs, a load or store in an array that has holes elsewhere, and the first resume of a
# generator, which rests after its first instruction. Every function must stay on, and the compiled run must print what the plain run prints, with the operands each
# function does not serve as well: objects with valueOf, big integers, symbols, exponents, a hole read or written under a setter of Array.prototype.
#
#   tools/aot/rare-operands-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/rare-operands-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
function nearest(t, near, far) { if (t < near) return 1; if (t > far) return 2; return t >= near && t <= far ? 3 : 4; }
function whole(c, a) { return parseInt(c / a); }
function wrap(x, y) { return ((x & 0xffffffff) + (y & 0xffffffff)) & 0xffffffff; }
function bits(x, y) { return (x | y) ^ (x << 2) ^ (y >> 1) ^ (x & 7); }
function rank(card) { return card.codePointAt(0) & 0xf; }
function sum(a, n) { var s = 0; for (var i = 0; i < n; i++) s += a[i]; return s; }
function fill(a, n, v) { for (var i = 0; i < n; i++) a[i] = v + i; return a.length; }
function* walk(o, n) { var t = 0; while (o.at < n) { t += o.at++; if (t % 5 === 0) yield t; } return t; }
function drain(g) { var s = 0, r; while (!(r = g.next()).done) s += r.value; return s + r.value; }
var out = [], t = 0, und, cards = ['\u{1f0a1}', '\u{1f0be}', '\u{1f0c5}', 'x'], vals = [3, -7, 0x7fffffff, -0x80000000, 12, und, 5];
var holed = [1, 2, 3, 4, 5, 6, 7, 8]; holed[11] = 1;
for (var r = 0; r < 3000; r++) {
  t += nearest(r & 7, r & 1 ? und : 3, r & 2 ? und : 5.5) + whole(r, 7) + wrap(vals[r % 7], vals[r % 5]) % 97 + bits(vals[r % 7], r) % 89 + rank(cards[r & 3]);
  t += sum(holed, 8) + fill(holed, 8, r & 15) + drain(walk({ at: 0 }, 12));
}
out.push('train ' + t);
if (!TRAIN) (0, eval)(`
var attempt = function (g) { try { var v = g(); return Object.is(v, -0) ? '-0' : typeof v + String(v); } catch (e) { return e.name; } };
var odd = [0, -0, 1, -1, 0.5, -0.5, 1e-6, 9.9e-7, -1e-7, 1e21, 4.5e15, -4.5e15 - 0.5, 9007199254740993, 4294967295, 4294967296.5, -2147483649, NaN, Infinity, -Infinity, undefined, null, true, false, '7', '0x1f', '', 'a', 10n, [], [3], {},
  { valueOf: function () { log.push('v'); return 6; } }, { toString: function () { log.push('s'); return '12.9'; } }], log = [];
odd.push(Symbol('q'));
var show = function (v) { return typeof v === 'symbol' ? 'sym' : typeof v + (Object.is(v, -0) ? '-0' : typeof v === 'object' && v ? 'obj' : String(v)); };
for (var i = 0; i < odd.length; i++) for (var j = 0; j < odd.length; j++) {
  var a = odd[i], b = odd[j];
  out.push(show(a) + ' ' + show(b) + ': ' + [attempt(() => nearest(a, b, 4)), attempt(() => nearest(3, a, b)), attempt(() => whole(a, b)), attempt(() => wrap(a, b)), attempt(() => bits(a, b))].join() + ' ' + log.join('')); log = [];
}
out.push('rank ' + ['', '\\ud83c', '\\udca1', '\\ud83c\\ud83c', '\\ud83cx', '\\udca1\\ud83c', 'ab', '\\u{10ffff}'].map(rank).join() + ' ' + attempt(() => rank(5)) + attempt(() => rank(null)) + attempt(() => rank({ codePointAt: () => 9 })) + rank(new String('q')));
var keep = String.prototype.codePointAt; String.prototype.codePointAt = function () { return 77; }; out.push('patched ' + rank('ab') + rank('\\u{1f0a1}')); String.prototype.codePointAt = keep; out.push('restored ' + rank('ab'));
var h = [1, 2, 3]; h[6] = 7; out.push('hole ' + attempt(() => sum(h, 7)) + ' ' + fill(h, 5, 10) + ' ' + JSON.stringify(h) + (5 in h)); Array.prototype[1] = 40; h = [1, , 3]; out.push('inherited ' + sum(h, 3)); delete Array.prototype[1];
var hits = []; Object.defineProperty(Array.prototype, 2, { set: function (v) { hits.push(v); }, get: function () { return 100; }, configurable: true }); h = [1, 2, , 4]; out.push('setter ' + fill(h, 4, 20) + ' ' + (2 in Object.keys(h)) + ' ' + Object.keys(h) + ' ' + hits + ' ' + sum(h, 4)); delete Array.prototype[2];
h = Object.freeze([1, , 3]); out.push('frozen ' + fill(h, 3, 5) + ' ' + JSON.stringify(h)); h = [1, , 'x', {}]; out.push('kept ' + fill(h, 4, 0) + ' ' + JSON.stringify(h));
var g = walk({ at: 0 }, 9); out.push('return ' + JSON.stringify(g.return(4)) + JSON.stringify(g.next())); g = walk({ at: 0 }, 9); out.push('throw ' + attempt(() => g.throw(new TypeError('x'))) + JSON.stringify(g.next()));
g = walk({ get at() { return g2 ? g2.next().value : 9; } }, 9); var g2 = null; out.push('getter ' + JSON.stringify(g.next())); g = walk(null, 3); out.push('null ' + attempt(() => g.next()) + JSON.stringify(g.next())); g = walk({ at: 0 }, 30); out.push('sent ' + [g.next(5), g.next(6), g.next(7)].map((x) => JSON.stringify(x)));
var self = { get at() { return attempt(() => g3.next()).length; } }, g3 = walk(self, 3); out.push('running ' + attempt(() => g3.next().done));
`);
globalThis.result = out.join('\n');
JS
one() {
  local p="$W/$1" rc=0
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  # the bodies stay on in the program of the served operands alone (the other operands are left, and add up)
  QJS_AOT_STATS=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p-train.bc" > /dev/null 2> "$p/stats.txt"
  awk '/^unit-stats fn=(nearest|whole|wrap|bits|rank|sum|fill|walk) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["off"] > 0 || v["exits"] + v["refuses"] > 50 || v["enters"] + v["inlined"] == 0) bad = 1 }
       END { exit !(n > 6 && !bad) }' "$p/stats.txt" || { echo "FAIL $1: a compiled body is switched off"; grep -E "fn=(nearest|whole|wrap|bits|rank|sum|fill|walk) " "$p/stats.txt" | cut -c1-160; rc=1; }
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; return ${rc:-0}; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one t && echo "PASS rare-operands-test" || { echo "FAIL rare-operands-test"; exit 1; }
