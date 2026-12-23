#!/bin/bash
#
# region-code-point-test.sh -- codePointAt in a compiled region is read in place.
#
# A pair is one character, a lone surrogate itself, past the end is undefined, and another receiver, another index or a replaced method takes the
# generic body. The compiled run must print what the plain run prints.
#
#   tools/aot/region-code-point-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-code-point-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'JS'
var TRAIN = false;
class Deck {
  static rank(card) { let r = card.codePointAt(0) & 0xf; if (r == 1) r = 15; return r; }
  static at(s, i) { return s.codePointAt(i); }
}
function order(cards) { return cards.slice().sort((a, b) => Deck.rank(b) - Deck.rank(a)); }
function total(s, n) { let h = 0; for (let i = 0; i < n; i++) h = (h * 31 + (Deck.at(s, i) | 0)) | 0; return h; }
var cards = ['\u{1f0a1}', '\u{1f0b7}', '\u{1f0ce}', '\u{1f0d5}', '\u{1f0a9}', 'q', '\u0107'], out = [], h = 0;
for (var r = 0; r < 600; r++) { h = (h * 7 + order(cards).join('').length + total(cards.join('') + r, 14)) | 0; cards.push(cards.shift()); }
out.push('train ' + h, order(cards).join());
if (!TRAIN) {
  out.push(total('\ud83c\ud83c\udca1\udca1\u0100', 9), total('', 3), total('latin \xe9', 9), [0, 1, 2, 3, 4, -1, 1.5, '1', undefined, NaN].map(function (i) { return String(Deck.at('\ud83c\ud83c\udca1\udca1', i)); }).join());
  out.push(Deck.at({ codePointAt: function (i) { return 'own ' + i; } }, 4), Deck.rank({ codePointAt: function () { return 33; } }), Deck.at(new String('box'), 1));
  try { Deck.rank(null); } catch (e) { out.push(e.name + ' ' + e.message); }
  try { Deck.rank(5); } catch (e) { out.push(e.name + ' ' + e.message); }
  var old = String.prototype.codePointAt; String.prototype.codePointAt = function (i) { return old.call(this, i) + 1; };
  out.push(order(cards).join(), total('abc', 4)); String.prototype.codePointAt = old; out.push(order(cards).join(), total('abc', 4));
  Object.defineProperty(String.prototype, 'codePointAt', { get: function () { return function () { return 3; }; }, configurable: true });
  out.push(Deck.rank('x'), total('abc', 4)); delete String.prototype.codePointAt; try { Deck.rank('x'); } catch (e) { out.push(e.name); }
}
globalThis.result = out.join('\n');
JS
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q '\.codePointAt() at pc [0-9]*: the builtin, in place' "$W/u.c" || { echo "FAIL region code point: no region reads it in place"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1; [ "$(wc -l < "$W/plain.txt")" -gt 15 ] || { echo "FAIL the plain run"; exit 1; }
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL region code point: compiled code did not run"; exit 1; }
grep '^aot region .*init-failures=[1-9]' "$W/stats.txt" && { echo "FAIL region code point: a region did not bind"; exit 1; }
if cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "ok   region code point: $(wc -l < "$W/plain.txt") lines"; else echo "FAIL region code point"; diff "$W/plain.txt" "$W/aot.txt"; exit 1; fi
