#!/bin/bash
#
# region-array-once-test.sh -- compiled loops over an Array that read its storage and length once, before the loop.
#
# The profile sees each loop on dense arrays of numbers. The same loops then run on arrays with holes, strings, objects and doubles, past the end, on
# other objects, with a store that appends to the array being read, with two names for one array, and with stores that replace objects (which are
# counted): the compiled run must print what the plain run prints.
#
#   tools/aot/region-array-once-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-array-once-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const N = 100, out = [];
function str(v) { return Object.is(v, -0) ? "-0" : v !== null && typeof v === "object" ? "{" + v.t + "}" : typeof v === "string" ? "'" + v + "'" : String(v); }
function show(x) {
    if (x === null || typeof x !== "object") return String(x);
    let s = x.length + ":"; for (let i = 0; i < x.length && i < 140; i++) s += (i in x ? str(x[i]) : "hole") + ","; return s;
}
function go(name, f, ...xs) { let r; try { r = f(); } catch (e) { r = e.name; } out.push(name + " " + str(r) + " " + xs.map(show).join(" | ")); }
function xor(x, n) { let h = 0; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function sum(x, n) { let h = 0.5; for (let i = 0; i < n; i++) h += x[i]; return h; }
function len(x) { let h = 0; for (let i = 0; i < x.length; i++) h = (h + x[i]) | 0; return h; }
function last(x, n) { let v = 0; for (let i = 0; i < n; i++) v = x[i]; return v; }
function mul(d, x, y, n) { for (let i = 0; i < n; i++) d[i] = x[i] * y[i]; }
function rot(d, n, k) { for (let i = 0; i < n; i++) d[i] = (d[i] + k) | 0; }
function put(d, n, k) { for (let i = 0; i < n; i++) d[i] = i ^ k; }
// a store of each pass may append to the array the loop reads
function grow(d, x, n) { let h = 0; for (let i = 0; i < n; i++) { h = (h + x[i]) | 0; d[i + 1] = h & 15; } return h; }
function back(d, x, n) { let h = 0; for (let i = n - 1; i >= 0; i--) { d[n - 1 - i] = x[i]; h = (h + x.length) | 0; } return h; }
const mk = (n, f) => { const a = []; for (let i = 0; i < n; i++) a.push(f(i)); return a; };
let I = mk(N, (i) => i * 7), J = mk(N, (i) => i + 0.25), K = mk(N, (i) => i / 3), D = mk(N, () => 0), G = mk(N + 1, () => 1), n = N, k = 0;
const calls = [
    ["xor", () => xor(I, n)], ["sum", () => sum(J, n)], ["len", () => len(I)], ["last", () => last(J, n)],
    ["mul", () => mul(D, J, K, n)], ["rot", () => rot(I, n, k)], ["put", () => put(D, n, k)], ["grow", () => grow(G, I, n)], ["back", () => back(D, J, n)],
];
for (let q = 0; q < 600; q++) for (const c of calls) c[1]();
function set(a, m) { I = a; J = a.slice ? a.slice() : a; K = a; D = mk(m, () => 3); G = mk(3, () => 1); n = m; }
function all(name) { for (const c of calls) go(name + "." + c[0], c[1], I, D, G); }
function odd() {
    all("plain");
    const gone = [];
    const kinds = {
        ints: () => mk(12, (i) => i), doubles: () => mk(12, (i) => i / 8 - 0.5), big: () => mk(12, (i) => 2147483640 + i), zero: () => mk(12, () => -0), nan: () => mk(12, () => NaN),
        strings: () => mk(12, (i) => "s" + i), objects: () => mk(12, (i) => ({ t: i, valueOf() { return this.t; } })), mixed: () => [1, "2", null, undefined, true, 2.5, { t: 7 }, 8, 9, 10, 11, 12],
        holes: () => [1, , 3, , 5, 6, 7, 8, 9, 10, 11, 12], short: () => [1, 2], empty: () => [], typed: () => new Float64Array([1, 2, 3, 4]), like: () => ({ length: 3, 0: 1, 1: 2, 2: 3 }),
        frozen: () => Object.freeze(mk(12, (i) => i)), sealed: () => Object.seal(mk(12, (i) => i)),
    };
    for (const name in kinds) for (const m of [12, 15, 0]) {
        k = 1; set(kinds[name](), m); all(name + m);
        // one array under two names, and one that takes the results over its own elements
        const a = kinds[name]();
        go(name + ".alias", () => mul(a, a, a, m), a); const b = kinds[name](); go(name + ".rot", () => rot(b, m, 5), b);
        const c = kinds[name](); go(name + ".put", () => put(c, m, 5), c);
        const d = kinds[name](); go(name + ".grow", () => grow(d, d, m), d); const e = kinds[name](); go(name + ".back", () => back(e, e, m), e);
    }
    // an array that grows many times while it is read, and one whose old elements are the last holders of their objects
    for (const m of [40, 400, 5000]) { const a = [1]; go("run" + m, () => grow(a, a, m)); go("len" + m, () => a.length); go("sum" + m, () => sum(a, m)); }
    const objs = mk(N, (i) => ({ t: i })), kept = objs.slice(0, 5); go("over", () => put(objs, N, 3), objs, kept);
    I = objs; objs.length = 10; go("cut", () => xor(I, N), I); objs.length = 0; go("cut0", () => len(I), I);
}
if (!TRAIN) odd();
globalThis.result = out.join("\n");
result;
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2>&1
[ "$(wc -l < "$W/plain.txt")" -gt 400 ] || { echo "FAIL region array once: the plain run printed $(wc -l < "$W/plain.txt") lines: $(head -2 "$W/plain.txt")"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL region array once:"; diff "$W/plain.txt" "$W/aot.txt" | head -8 | cut -c1-300; exit 1; }
# the loops do use what was read before them: one element fewer in it is seen by a knock-out of the stores through it
sed 's/JS_TAG_UNINITIALIZED, 1)) rgma_\([0-9]*\)\[\(.*\)\] = .*;$/JS_TAG_UNINITIALIZED, 1)) rgma_\1[\2] = JS_MKVAL(JS_TAG_INT, 77);/' "$W/u.c" > "$W/k.c"
cmp -s "$W/u.c" "$W/k.c" && { echo "FAIL region array once: no store through a storage read before its loop"; exit 1; }
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/k.c" -o "$W/k.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/k.o" $L -o "$W/run-knock" || exit 2
"$W/run-knock" "$W/t.bc" > "$W/knock.txt" 2>&1
[ "$(diff "$W/plain.txt" "$W/knock.txt" | grep -c '^>')" -ge 10 ] || { echo "FAIL region array once: the stores did not run"; exit 1; }
echo "ok region array once"
