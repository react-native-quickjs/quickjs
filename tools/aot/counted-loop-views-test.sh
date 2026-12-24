#!/bin/bash
#
# counted-loop-views-test.sh -- counted loops over typed arrays that the C compiler can turn into vector code, on arrays that share memory.
#
# The profile sees each loop on arrays of their own. The same loops then run on views of one buffer that overlap by some elements, of the same and of
# another element type, with a bound past the end, zero or negative, on detached and immutable buffers and on arrays of other classes: the compiled run
# must print what the plain run prints, as if every element was read and stored in turn.
#
#   tools/aot/counted-loop-views-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/counted-loop-views-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const N = 64, out = [];
function show(x) { return x === null || typeof x !== "object" ? String(x) : Array.prototype.map.call(x, (v) => Object.is(v, -0) ? "-0" : String(v)).join(); }
function go(name, f, ...a) { let r; try { r = f(...a); } catch (e) { r = e.name; } out.push(name + " " + (Object.is(r, -0) ? "-0" : r) + " " + a.map(show).join(" | ")); }
// a store of one type from reads of another, in functions called with the arrays
function f64i32(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] + 1; }
function i32f64(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] | 0; }
function f32i32(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] * 0.5; }
function i32f32(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] ^ 5; }
function i16i32(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] + 3; }
function i32i16(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] * 3; }
function u8i32(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] ^ 9; }
function i32u8(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] + 7; }
function f64f64(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] * 1.5; }
function i32i32(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] + 11; }
function u8u8(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] ^ 3; }
function f64f32(d, x, n) { for (let i = 0; i < n; i++) d[i] = x[i] - 0.5; }
function mul(d, x, y, n) { for (let i = 0; i < n; i++) d[i] = x[i] * y[i]; }
function sum(x, n) { let s = 0; for (let i = 0; i < n; i++) s = (s + x[i]) | 0; return s; }
function xor(x, n) { let s = 0; for (let i = 0; i < n; i++) s ^= x[i]; return s; }
function fill(d, n, v) { for (let i = 0; i < n; i++) d[i] = v; }
const F8 = Float64Array, F4 = Float32Array, I4 = Int32Array, I2 = Int16Array, U1 = Uint8Array;
const two = [[f64i32, F8, I4], [i32f64, I4, F8], [f32i32, F4, I4], [i32f32, I4, F4], [i16i32, I2, I4], [i32i16, I4, I2], [u8i32, U1, I4], [i32u8, I4, U1], [f64f64, F8, F8], [i32i32, I4, I4], [u8u8, U1, U1], [f64f32, F8, F4]];
const mk = (T, n) => { const a = new T(n); for (let i = 0; i < n; i++) a[i] = i * 5 + 1; return a; };
const own = two.map(([, D, X]) => [mk(D, N), mk(X, N)]), d8 = mk(F8, N), x8 = mk(F8, N), y8 = mk(F8, N), s4 = mk(I4, N), b1 = mk(U1, N);
// the same loops, compiled into a caller that reads its arrays from bindings
let P = own.map((p) => p.slice()), n = N, Q = s4, R = b1;
const inl = [
    () => f64i32(P[0][0], P[0][1], n), () => i32f64(P[1][0], P[1][1], n), () => f32i32(P[2][0], P[2][1], n), () => i32f32(P[3][0], P[3][1], n),
    () => i16i32(P[4][0], P[4][1], n), () => i32i16(P[5][0], P[5][1], n), () => u8i32(P[6][0], P[6][1], n), () => i32u8(P[7][0], P[7][1], n),
    () => f64f64(P[8][0], P[8][1], n), () => i32i32(P[9][0], P[9][1], n), () => u8u8(P[10][0], P[10][1], n), () => f64f32(P[11][0], P[11][1], n),
];
const tail = [() => sum(Q, n), () => xor(Q, n), () => fill(R, n, 5), () => mul(d8, x8, y8, n)];
for (let k = 0; k < 500; k++) {
    for (let j = 0; j < two.length; j++) { two[j][0](own[j][0], own[j][1], N); inl[j](); }
    for (const f of tail) f();
    mul(d8, x8, y8, N); sum(s4, N); xor(s4, N); fill(b1, N, k);
}
function pair(j, d, x, m) {
    const [f] = two[j];
    go(f.name, f, d, x, m);
    P[j] = [d, x]; n = m; go(f.name + ".in", inl[j]); out.push(show(d) + " | " + show(x)); n = N;
}
function odd() {
    // views of one buffer: the destination in front of, at and behind the source, by a few bytes and by many
    for (let j = 0; j < two.length; j++) {
        const [, D, X] = two[j], ds = D.BYTES_PER_ELEMENT, xs = X.BYTES_PER_ELEMENT;
        for (const [a, b] of [[0, 0], [8, 0], [0, 8], [16, 0], [0, 16], [24, 0], [0, 24], [64, 0], [0, 64], [ds, 0], [0, xs], [2 * ds, 0], [0, 2 * xs]]) {
            const buf = new ArrayBuffer(512); new Int32Array(buf).forEach((_, i, t) => { t[i] = i * 77 + 1; });
            pair(j, new D(buf, a, 24), new X(buf, b, 24), 24);
        }
    }
    for (const [a, b, c] of [[0, 0, 0], [1, 0, 0], [0, 1, 0], [0, 0, 1], [2, 0, 1], [1, 2, 0], [3, 0, 0], [0, 3, 1]]) {
        const buf = new Float64Array(40).map((_, i) => 1 + i / 8);
        go("mul", mul, buf.subarray(a, a + 20), buf.subarray(b, b + 20), buf.subarray(c, c + 20), 20); out.push(show(buf));
    }
    // bounds: none, negative, one, past the end of one or both, and a double
    for (const m of [0, -1, 1, 2, 3, 15, 16, 17, 63, 64, 65, 80, 7.5, NaN, "9", undefined])
        for (let j = 0; j < two.length; j++) pair(j, mk(two[j][1], 64), mk(two[j][2], 64), m);
    for (const m of [0, 1, 7, 64, 65]) {
        for (const T of [Int8Array, U1, Uint8ClampedArray, I2, Uint16Array, I4, Uint32Array, F4, F8]) {
            const t = mk(T, 64); go("sum", sum, t, m); go("xor", xor, t, m); go("fill", fill, t, m, 300.5); go("fill", fill, t, m, -3);
            Q = t; R = t; n = m; for (const f of tail) go("tail", f); out.push(show(t)); n = N;
        }
    }
    for (let j = 0; j < two.length; j++) {
        const [, D, X] = two[j];
        pair(j, mk(D, 40), mk(X, 20), 40); pair(j, mk(D, 20), mk(X, 40), 40); pair(j, [1, 2, 3], mk(X, 3), 3); pair(j, mk(D, 3), [1, , 3], 3);
        { const g = mk(X, 16); g.buffer.transfer(); pair(j, mk(D, 16), g, 16); const h = mk(D, 16); h.buffer.transfer(); pair(j, h, mk(X, 16), 16); }
        if (ArrayBuffer.prototype.transferToImmutable) { const im = new D(mk(D, 16).buffer.transferToImmutable()); pair(j, im, mk(X, 16), 16); }
        if (typeof SharedArrayBuffer === "function") { const sh = new SharedArrayBuffer(512); pair(j, new D(sh, 0, 16), new X(sh, 0, 16), 16); }
    }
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
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
[ "$(wc -l < "$W/plain.txt")" -gt 800 ] || { echo "FAIL counted loop views: the plain run printed $(wc -l < "$W/plain.txt") lines: $(head -2 "$W/plain.txt")"; exit 1; }
for o in O2 O3; do
  clang $CF -$o -I"$W" -DQJS_AOT=1 -ffp-contract=off -Rpass=loop-vectorize -c "$W/u.c" -o "$W/u.o" 2> "$W/vec-$o.txt" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
  "$W/run-aot" "$W/t.bc" > "$W/aot-$o.txt" 2>&1
  cmp -s "$W/plain.txt" "$W/aot-$o.txt" || { echo "FAIL counted loop views ($o): $(diff "$W/plain.txt" "$W/aot-$o.txt" | grep -c '^>') lines differ"; diff "$W/plain.txt" "$W/aot-$o.txt" | head -6 | cut -c1-300; exit 1; }
done
[ "$(grep -c 'vectorized loop' "$W/vec-O2.txt")" -ge 6 ] || { echo "FAIL counted loop views: $(grep -c 'vectorized loop' "$W/vec-O2.txt") loops became vector code"; exit 1; }
echo "ok counted loop views"
