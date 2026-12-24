#!/bin/bash
#
# map-lookup-test.sh -- compiled get and has of a Map, and has of a Set, with every kind of key.
#
# The training run calls the builtins only; the run that is compared also passes receivers that are no maps, replaces the methods and changes
# the map, between two calls of the compiled loops and in the middle of one, and must print what the plain run prints.
#
#   tools/aot/map-lookup-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/map-lookup-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
var hook = null;
const half = [0.5];
function gets(m, n) { let s = 0; for (let j = 0; j < n; j++) { const v = m.get(j & 31); if (v !== undefined) s = (s + v) | 0; if (hook !== null && j === 500) hook(); } return s; }
function has(m, n) { let s = 0; for (let j = 0; j < n; j++) { if (m.has(j & 31)) s++; if (hook !== null && j === 500) hook(); } return s; }
function hasSet(m, n) { let s = 0; for (let j = 0; j < n; j++) if (m.has(j & 31)) s++; return s; }
function any(m, k) { return m.get(k); }
function anyHas(m, k) { return m.has(k); }
const m = new Map(), st = new Set(), objs = [{}, [], () => 1, Symbol("s")], out = [];
for (let i = 0; i < 40; i += 3) { m.set(i, i * 2); st.add(i); }
m.set("str", "text").set(1.5, { deep: 1 }).set(NaN, "nan").set(10n, "big").set(true, "yes").set(null, "null").set(undefined, "undef");
for (const o of objs) m.set(o, typeof o);
const keys = [3, 4, (3 + half[0]) - half[0], "str", "st" + "r", "no", 1.5, NaN, 0 / 0, 10n, 11n, true, false, null, undefined, -0, 0, objs[0], objs[1], objs[2], objs[3], {}];
function text(v) { return typeof v === "object" && v !== null ? JSON.stringify(v) : String(v); }
for (let k = 0; k < 30; k++) out.push(gets(m, 1000), has(m, 1000), hasSet(st, 1000));
for (let k = 0; k < 20; k++) for (const key of keys) { const v = any(m, key), h = anyHas(m, key); if (k === 19) out.push(text(v), h); }
// a string built from parts, and values that only the map holds
for (let k = 0; k < 300; k++) { let s = "a"; for (let i = 0; i < 40; i++) s += "part" + i; m.set(s + k, { v: [k] }); const v = any(m, s + k); m.delete(s + k); out.push(k % 50 ? "" : v.v[0]); }
if (!TRAIN) {
  const tries = (f) => { try { return text(f()); } catch (e) { return e.name + ": " + e.message; } };
  const get = Map.prototype.get, mhas = Map.prototype.has;
  // other receivers with the same method, or with one of their own
  out.push(tries(() => any(new WeakMap([[objs[0], 5]]), objs[0])), tries(() => any({ get: get }, 1)), tries(() => any({ get(k) { return "own" + k; } }, 1)));
  out.push(tries(() => any(Object.create(m), 3)), tries(() => any(new URLLike(), 3)), tries(() => anyHas(st, 3)), tries(() => anyHas({ has: mhas }, 3)));
  out.push(tries(() => anyHas(new WeakSet([objs[1]]), objs[1])), tries(() => anyHas({ has: Set.prototype.has, __proto__: m }, 3)));
  const sub = new (class extends Map { get(k) { return super.get(k) === undefined ? "none" : "sub" + super.get(k); } })([[3, 1]]);
  out.push(any(sub, 3), any(sub, 4));
  // the method is replaced between two calls and in the middle of a loop, then put back
  Map.prototype.get = function (k) { return 1; }; out.push(gets(m, 1000)); Map.prototype.get = get; out.push(gets(m, 1000));
  hook = function () { Map.prototype.get = function (k) { return k; }; Map.prototype.has = function () { return false; }; };
  out.push(gets(m, 1000), has(m, 1000)); hook = null; Map.prototype.get = get; Map.prototype.has = mhas;
  // the map changes inside the loop
  hook = function () { m.clear(); }; out.push(gets(m, 1000)); hook = function () { m.set(4, 100); }; out.push(gets(m, 1000), has(m, 1000));
}
function URLLike() { this.get = Map.prototype.has; }
globalThis.result = out.join(" ");
E
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL map-lookup-test: generator"; exit 1; }
grep -q "qjs_aot_map_get(ctx" "$W/u.c" && grep -q "qjs_aot_map_has(ctx" "$W/u.c" || { echo "FAIL map-lookup-test: no compiled code looks a key up directly"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL map-lookup-test: no compiled code ran"; exit 1; }
if cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "PASS map-lookup-test"
else echo "FAIL map-lookup-test"; diff <(tr ' ' '\n' < "$W/plain.txt") <(tr ' ' '\n' < "$W/aot.txt") | head -20; exit 1; fi
