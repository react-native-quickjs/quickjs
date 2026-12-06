#!/bin/bash
#
# spread-literal-test.sh -- a compiled `{...src, k1: v1, ..., kn: vn}`.
#
# The profile sees each spread site with one source shape, so the unit
# compiles the site through qjs_aot_spread, which gives the literal its final
# shape at the spread. The same program then feeds those sites sources of
# other shapes, accessors, overrides, throwing and source-changing values,
# and a result that changes shape afterwards; the compiled run must print
# exactly what the plain run prints (the runner prints `result`, here a hash
# of every line the program builds).
#
#   tools/aot/spread-literal-test.sh <qjsaot> <bind-dir> [workdir]
#   bind-dir: the objects tools/aot/shared-bind-test.sh builds (qjsc, run-prof,
#   run.c, eng.o, plain.o and the support objects).
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/spread-literal-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function mk(s, i) { return { ...s, key: 'k' + i, flex: i % 3 }; }
function over(s, v) { return { ...s, b: v, z: 1 }; }
function keys(o) { return Reflect.ownKeys(o).map(String).join(','); }
function show(o) { return keys(o) + '=' + Reflect.ownKeys(o).map(k => String(o[k])).join(','); }
var TRAIN = false;
var out = [], t = 0, i;
// one source shape for both sites, many times
for (i = 0; i < 3000; i++) {
  var s = { a: i, b: i * 2, c: 'x' };
  var r = mk(s, i), q = over(s, i + 1);
  t = (t + r.a + r.flex + q.b + q.z + r.key.length) | 0;
}
out.push('train ' + t);
if (!TRAIN) {
var base = { a: 1, b: 2, c: 'x' };
out.push(show(mk(base, 4)));
out.push(show(over(base, 7)));
// the results are separate objects, independent of the source and of each other
var r1 = mk(base, 1), r2 = mk(base, 2);
r1.a = 100; base.b = 200;
out.push(show(r1) + ' | ' + show(r2) + ' | ' + show(base));
base.b = 2;
// other shapes: an extra key, a missing key, another key order
out.push(show(mk({ a: 1, b: 2, c: 'x', d: 4 }, 5)));
out.push(show(mk({ a: 1, c: 'x' }, 6)));
out.push(show(mk({ b: 2, a: 1, c: 'x' }, 7)));
// a source of the learned keys but a deleted slot
var del = { a: 1, b: 2, c: 'x', d: 0 }; delete del.d;
out.push(show(mk(del, 8)));
// an accessor runs once; a non-enumerable property is not copied
var calls = 0;
out.push(show(mk({ get a() { calls++; return 9; }, b: 2, c: 'x' }, 9)) + ' calls=' + calls);
var hid = { a: 1, b: 2, c: 'x' };
Object.defineProperty(hid, 'b', { enumerable: false });
out.push(show(mk(hid, 10)));
// frozen and read-only sources give writable, configurable copies
var fr = mk(Object.freeze({ a: 1, b: 2, c: 'x' }), 11);
var d = Object.getOwnPropertyDescriptor(fr, 'a');
out.push(show(fr) + ' ' + d.writable + d.enumerable + d.configurable + ' ' + Object.isFrozen(fr));
// prototypes: null, inherited keys
var np = Object.create(null); np.a = 1; np.b = 2; np.c = 'x';
out.push(show(mk(np, 12)) + ' ' + (Object.getPrototypeOf(mk(np, 12)) === Object.prototype));
var ch = Object.create({ a: 5 }); ch.b = 2; ch.c = 'x';
out.push(show(mk(ch, 13)));
// non-object sources
out.push(show(mk(null, 14)) + ' | ' + show(mk(undefined, 15)) + ' | ' + show(mk('ab', 16)) + ' | ' + show(mk([7, 8], 17)));
// a value that changes the source after the copy, and one that throws
var m = { a: 1, b: 2, c: 'x' };
var rm = (function () { return { ...m, key: (m.a = 50, 'mut'), flex: (m.c = 'y', 2) }; })();
out.push(show(rm) + ' | ' + show(m));
var thrown = '';
try { (function (s) { return { ...s, key: (function () { throw new Error('boom'); })(), flex: 1 }; })(base); }
catch (e) { thrown = e.message; }
out.push('thrown ' + thrown + ' ' + show(base));
// the result changes shape afterwards: added, deleted, frozen
var g = mk(base, 20); g.extra = 1; delete g.a;
out.push(show(g));
var h = mk(base, 21); Object.freeze(h);
out.push(show(h) + ' ' + Object.isFrozen(h));
// values of every kind keep their references
var objv = { deep: 1 };
var kept = [];
for (i = 0; i < 200; i++) kept.push(mk({ a: objv, b: [i], c: i * 0.5 }, i));
out.push(String(kept[199].a === objv) + ' ' + kept[150].b[0] + ' ' + kept[3].c + ' ' + kept[7].flex);
// the learned shape again after all of the above
out.push(show(mk(base, 30)));
}
// the runner reports an integer: a hash of every line
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
JS
# the profile comes from the training part alone: one source shape per site
# (the switch sits after the functions, so their digests are the same)
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/p.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
grep -q '^Y .* smulti=0 ' "$W/p.qjsprof" || { echo "FAIL no single-shape spread record"; exit 1; }
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 1000 --min-loop-iters 1000 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
n=$(grep -c 'qjs_aot_spread\(_shape\)\?(ctx' "$W/u.c")
[ "$n" -ge 2 ] || { echo "FAIL $n compiled spread sites, want 2"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   spread literal: $n compiled sites, result $(cat "$W/plain.txt")"
else
  echo "FAIL compiled output differs"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1
fi
