#!/bin/bash
#
# string-append-room-test.sh -- `s += x` in compiled code fills the room of the string's block and nothing past it.
#
# Every length across the block sizes, wide and narrow pieces, a string appended to itself, one that is a Map key or a property name between
# two appends, and an earlier value that something else holds.
#
#   tools/aot/string-append-room-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/string-append-room-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
function assert(a, b) { if (!Object.is(a, b)) throw new Error("got " + String(a).slice(0, 80) + ", expected " + String(b).slice(0, 80)); }
function build(n, piece) { let s = ""; for (let i = 0; i < n; i++) s += piece(i); return s; }
let passes = 0;
// every length around the block sizes, against a join
for (let n = 0; n < 700; n++) {
    const p = (i) => String.fromCharCode(97 + i % 26);
    const a = []; for (let i = 0; i < n; i++) a.push(p(i));
    assert(build(n, p), a.join(""));
}
// a Map hash taken between appends does not outlive the append
{
    const m = new Map(); let s = "";
    for (let i = 0; i < 300; i++) { s += "k" + i % 10; m.set(s, i); assert(m.get(s), i); }
    assert(m.size, 300); let t = "";
    for (let i = 0; i < 300; i++) { t += "k"; t += i % 10; assert(m.get(t), i); }
}
// the earlier value stays as it was
{
    let s = "ab"; s += "c"; const keep = []; for (let i = 0; i < 100; i++) { keep.push(s); s += "x"; }
    for (let i = 0; i < 100; i++) assert(keep[i], "abc" + "x".repeat(i));
    let u = "q"; u += "r"; let v = u; u += "s"; assert(v, "qr"); assert(u, "qrs");
}
// a wide piece after narrow ones, a narrow one after wide ones
{
    let s = ""; for (let i = 0; i < 200; i++) { s += i % 50 === 49 ? "\u1234" : "a"; }
    let e = ""; for (let k = 0; k < 4; k++) e = e + "a".repeat(49) + "\u1234";
    assert(s, e); assert(s.length, 200);
}
// itself, empty pieces, numbers and objects
{
    let s = "ab"; s += "c"; for (let i = 0; i < 6; i++) s += s; assert(s, "abc".repeat(64));
    let e = "x"; for (let i = 0; i < 50; i++) { e += ""; e += i; e += null; e += { toString() { return "o"; } }; }
    let j = "x"; for (let i = 0; i < 50; i++) j = [j, i, "nullo"].join(""); assert(e, j);
}
// used as a property name and appended to again
{
    const o = {}; let s = "p"; for (let i = 0; i < 100; i++) { s += "a"; o[s] = i; } let i = 0;
    for (const k in o) { assert(k, "p" + "a".repeat(i + 1)); assert(o[k], i++); }
}
globalThis.result = "append room passed";
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL string append held: compiled code did not run"; exit 1; }
grep -q 'qjs_aot_append_short(ctx' "$W/u.c" || { echo "FAIL string append room: no append without a call"; exit 1; }
for x in plain aot; do
  [ "$(cat "$W/$x.txt")" = "append room passed" ] || { echo "FAIL string append room $x: $(head -3 "$W/$x.txt")"; exit 1; }
done
echo "ok string append room"
