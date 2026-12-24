#!/bin/bash
#
# region-typed-read-test.sh -- element reads of typed arrays in compiled loops, loaded as raw numbers.
#
# The profile sees each loop on one typed array class. The same loops then run on arrays of other classes, plain arrays, indexes past the end, uint32
# values past the int range, NaNs of every bit pattern, and buffers that are detached or resized between two calls and by a call inside the loop: the
# compiled run must print what the plain run prints.
#
#   tools/aot/region-typed-read-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-typed-read-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const N = 256, types = [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array];
let out = [];
function sumF64(x, n) { let s = 0; for (let i = 0; i < n; i++) s += x[i]; return s; }
function sumF32(x, n) { let s = 0.5; for (let i = 0; i < n; i++) s = s + x[i] * 2; return s; }
function xorI32(x, n) { let h = 0; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function sumU8(x, n) { let h = 0; for (let i = 0; i < n; i++) h = (h + x[i]) | 0; return h; }
function sumU32(x, n) { let h = 0; for (let i = 0; i < n; i++) h += x[i]; return h; }
function bits(x, n) { let k = 0; for (let i = 0; i < n; i++) { const v = x[i] * 1; if (v !== v) k += i; } return k; }
function calls(x, n, f) { let s = 0; for (let i = 0; i < n; i++) { if (i === 200) f(x); s += x[i]; } return s; }
const loops = [sumF64, sumF32, xorI32, sumU8, sumU32, bits], own = [Float64Array, Float32Array, Int32Array, Uint8Array, Uint32Array, Float64Array];
function make(T, n) { const a = new T(n); for (let i = 0; i < n; i++) a[i] = i * 3 - 100.25; return a; }
const nop = () => {};
function go(f, ...a) { let r; try { r = f(...a); } catch (e) { r = e.name; } out.push(f.name + " " + (Object.is(r, -0) ? "-0" : String(r))); }
const f64 = make(Float64Array, N), args = own.map((T) => make(T, N));
// callers that read their array from a binding: the loop is compiled into them
let A = f64, B = args[1], C = args[2], D = args[3], F = args[4], G = f64, n = N;
const inl = [() => sumF64(A, n), () => sumF32(B, n), () => xorI32(C, n), () => sumU8(D, n), () => sumU32(F, n), () => bits(G, n)];
function each(x, m) { const keep = [A, B, C, D, F, G]; A = B = C = D = F = G = x; n = m; for (const f of inl) go(f); [A, B, C, D, F, G] = keep; n = N; }
// and from constants, whose elements and buffers change later
const mem = types.map(() => new ArrayBuffer(N * 8, { maxByteLength: N * 16 }));
const kI8 = new Int8Array(mem[0]), kU8 = new Uint8Array(mem[1]), kC8 = new Uint8ClampedArray(mem[2]), kI16 = new Int16Array(mem[3]), kU16 = new Uint16Array(mem[4]);
const kI32 = new Int32Array(mem[5]), kU32 = new Uint32Array(mem[6]), kF32 = new Float32Array(mem[7]), kF64 = new Float64Array(mem[8]), ks = [kI8, kU8, kC8, kI16, kU16, kI32, kU32, kF32, kF64];
for (const x of ks) for (let i = 0; i < x.length; i++) x[i] = i * 3 - 100.25;
function xi8(x, n) { let h = 0; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function xu8(x, n) { let h = 1; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function xc8(x, n) { let h = 2; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function xi16(x, n) { let h = 3; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function xu16(x, n) { let h = 4; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function xi32(x, n) { let h = 5; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function xu32(x, n) { let h = 6; for (let i = 0; i < n; i++) h ^= x[i]; return h; }
function au32(x, n) { let h = 7; for (let i = 0; i < n; i++) h += x[i]; return h; }
function af32(x, n) { let h = 8; for (let i = 0; i < n; i++) h += x[i]; return h; }
function af64(x, n) { let h = 9; for (let i = 0; i < n; i++) h += x[i]; return h; }
function mf64(x, n) { let h = 9; for (let i = 0; i < n; i++) h = x[i]; return h; }
const kin = [() => xi8(kI8, N), () => xu8(kU8, N), () => xc8(kC8, N), () => xi16(kI16, N), () => xu16(kU16, N), () => xi32(kI32, N), () => xu32(kU32, N), () => au32(kU32, N), () => af32(kF32, N), () => af64(kF64, N), () => mf64(kF64, N)];
function kall() { for (const f of kin) go(f); }
for (let k = 0; k < 400; k++) { for (let j = 0; j < kin.length; j++) kin[j](); for (let j = 0; j < inl.length; j++) inl[j](); for (let j = 0; j < loops.length; j++) loops[j](args[j], N); calls(f64, N, nop); }
function odd() {
for (let j = 0; j < loops.length; j++) go(loops[j], args[j], N);
// past the end, and another class
for (const f of loops) for (const T of types) { go(f, make(T, N), N); go(f, make(T, N), N + 3); go(f, make(T, 0), 2); }
for (const T of types) { each(make(T, N), N); each(make(T, N), N + 3); each(make(T, 0), 2); }
for (const x of [[1, 2.5, 3], [1, , 3], { 0: 1, 1: 2, 2: 3 }, "123", null]) each(x, 3);
for (const f of loops) { go(f, [1, 2.5, 3], 3); go(f, [1, , 3], 3); go(f, { 0: 1, 1: 2 }, 2); go(f, "123", 3); go(f, [1, "2", null, undefined, true], 5); go(f, null, 1); }
// uint32 past the int range, and NaNs of every kind
go(sumU32, new Uint32Array([4294967295, 2147483648, 1]), 3); go(xorI32, new Uint32Array([4294967295, 2147483648, 1]), 3);
{
    const raw = new Uint32Array(16), d = new Float64Array(raw.buffer), g = new Float32Array(raw.buffer);
    raw.set([1, 0x7ff00000, 0, 0x7ff40000, 5, 0xfff00000, 0, 0xfff80000, 0xffffffff, 0xffffffff, 0, 0x80000000, 1, 0, 0, 0x7ff10000]);
    go(bits, d, 8); go(sumF64, d, 8); go(bits, g, 16); go(sumF32, g, 16);
    each(d, 8); each(g, 16); each(new Uint32Array([4294967295, 2147483648, 1]), 3); each(new Float64Array([-0]), 1);
    for (let i = 0; i < 8; i++) { go(sumF64, d.subarray(i), 1); each(d.subarray(i), 1); }
    go(sumF64, new Float64Array([-0]), 1);
}
// a buffer that goes away or shrinks, between calls and inside one
{
    const a = make(Float64Array, N); a.buffer.transfer(); go(sumF64, a, N); each(a, N);
    const rb = new ArrayBuffer(N * 8, { maxByteLength: N * 16 }), t = new Float64Array(rb); t.fill(1.5);
    go(sumF64, t, N); each(t, N); rb.resize(80); go(sumF64, t, N); each(t, N); rb.resize(N * 16); go(sumF64, t, N * 2);
    go(calls, make(Float64Array, N), N, (x) => { x.buffer.transfer(); });
    t.fill(1); go(calls, t, N, () => { rb.resize(1000); }); go(calls, t, N, () => { rb.resize(N * 16); });
}
kall();
for (const [hi, lo] of [[0x7ff00000, 1], [0x7ff40000, 0], [0xfff00000, 5], [0xfff80000, 0], [0xffffffff, 0xffffffff], [0x80000000, 0], [0, 1], [0x7ff10000, 0]]) {
    for (const m of mem) { const w = new Uint32Array(m); w[2 * N - 2] = lo; w[2 * N - 1] = hi; w[N - 1] = hi; w[N >> 1] = hi; }
    kall();
}
for (const x of ks) x.fill(1);
kall(); kU32[3] = 4294967295; kall();
for (const m of mem) m.resize(N * 16); kall();
for (const m of mem) m.resize(64); kall();
for (const m of mem) m.resize(N * 8); kall();
for (const m of mem) m.transfer(); kall();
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
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '((const q2_f64 \*)rgma_\|((const q2_f64 \*)tb_' "$W/u.c" || { echo "FAIL region typed read: no raw element read in a region"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -gt 200 ] || { echo "FAIL region typed read: the plain run printed $(wc -l < "$W/plain.txt") lines: $(head -2 "$W/plain.txt")"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL region typed read:"; diff "$W/plain.txt" "$W/aot.txt" | head -8; exit 1; }
# the raw reads are what ran: one off in each of them changes the output
sed 's/ = (double)((const / = 1 + (double)((const /; s/ = (int32_t)((const / = 1 + (int32_t)((const /' "$W/u.c" > "$W/k.c"
cmp -s "$W/u.c" "$W/k.c" && { echo "FAIL region typed read: nothing to knock"; exit 1; }
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/k.c" -o "$W/k.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/k.o" $L -o "$W/run-knock" || exit 2
"$W/run-knock" "$W/t.bc" > "$W/knock.txt" 2>&1
[ "$(diff "$W/plain.txt" "$W/knock.txt" | grep -c '^>')" -ge 40 ] || { echo "FAIL region typed read: the raw reads did not run"; exit 1; }
echo "ok region typed read"
