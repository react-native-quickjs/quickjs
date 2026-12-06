#!/bin/bash
#
# young-array-test.sh -- array literals built by compiled code.
#
# Array literals are built in the nursery, which compiled code scans for roots: arrays kept in old containers, closures, thrown values and
# generator frames across many collections must read back what was stored.
#
#   tools/aot/young-array-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/young-array-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
var keep = [], table = { slot: null, list: [] }, fns = [];
function mk(i) { return [i, i + 1, 'x' + (i & 7)]; }
function mkObj(i) { return [i, { v: i }, [i]]; }
function churn(n) {
  var h = 0, i, a, b;
  for (i = 0; i < n; i++) {
    a = mk(i);
    b = mkObj(i);
    h = (h + a[0] + a[1] + a[2].length + b[1].v + b[2][0]) | 0;
    if ((i & 1023) === 0) keep.push(a);
    if ((i & 2047) === 0) table.slot = b;
    if ((i & 4095) === 0) table.list.push(mkObj(i));
    if ((i & 8191) === 0) { var c = a; fns.push(function () { return c[0] + c[1]; }); }
  }
  return h;
}
var out = [], i, t = 0;
for (i = 0; i < 5; i++) t = (t + churn(200000)) | 0;
out.push('churn ' + t);
var s = 0;
for (i = 0; i < keep.length; i++) s = (s + keep[i][0] + keep[i][1] + keep[i][2].length) | 0;
out.push('keep ' + keep.length + ' ' + s);
out.push('table ' + table.slot[0] + ' ' + table.slot[1].v + ' ' + table.list.length + ' ' + table.list[table.list.length - 1][2][0]);
s = 0;
for (i = 0; i < fns.length; i++) s = (s + fns[i]()) | 0;
out.push('fns ' + fns.length + ' ' + s);
function thrower(i) { var a = [i, i]; if (i === 3) throw a; return a[0]; }
var caught = 0;
for (i = 0; i < 5000; i++) { try { caught = (caught + thrower(i % 5)) | 0; } catch (e) { caught = (caught + e[1] + 1000) | 0; } }
out.push('thrown ' + caught);
function gen() { var a = [1, 2, 3]; return function* () { for (var i = 0; i < 100; i++) yield [i, a]; }; }
var gsum = 0, g = gen();
for (i = 0; i < 300; i++) { var it = g(), r; while (!(r = it.next()).done) gsum = (gsum + r.value[0] + r.value[1].length) | 0; }
out.push('gen ' + gsum);
var mp = new Map([[1, 'a'], [2, 'b'], [3, 'c']]), st = new Set([4, 5, 6]), held = [], heldR = [];
function iter(n) {
  var h = 0, i, it, r, e;
  for (i = 0; i < n; i++) {
    it = mp.entries();
    for (r = it.next(); !r.done; r = it.next()) {
      e = r.value;
      h = (h + e[0] + e[1].length) | 0;
      if ((i & 4095) === 0) { held.push(e); heldR.push(r); }
    }
    it = st.values();
    while (!(r = it.next()).done) h = (h + r.value) | 0;
    if ((i & 8191) === 0) heldR.push(r);
  }
  return h;
}
t = 0;
for (i = 0; i < 4; i++) t = (t + iter(100000)) | 0;
out.push('iter ' + t + ' ' + held.length + ' ' + heldR.length);
s = 0;
for (i = 0; i < held.length; i++) s = (s + held[i][0] + held[i][1].length) | 0;
for (i = 0; i < heldR.length; i++) s = (s + (heldR[i].done ? 1 : 0) + (typeof heldR[i].value === 'number' ? heldR[i].value : heldR[i].value ? heldR[i].value[0] : 0)) | 0;
out.push('held ' + s + ' ' + Object.keys(heldR[0]).join());
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   array literals in compiled code: result $(cat "$W/plain.txt")"
else
  echo "FAIL array literals in compiled code"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
