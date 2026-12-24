#!/bin/bash
#
# closure-class-region-test.sh -- a region reads and writes objects of a class that only a closure variable holds, and expands small callees with a loop at plain calls.
#
# The profile sees a hash table with integer keys: entries of one shape, a hash function whose string loop never runs. The same program then uses string keys, entries that gained, lost or
# redefined a field, frozen entries, (in the second program) another class stored into the variable, and values of every kind as keys; the compiled run must print what the plain run prints.
#
#   tools/aot/closure-class-region-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/closure-class-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/one.js" <<'JS'
var TRAIN = false;
var Table = (function () {
  function hash(key) {
    var t = typeof key, h = 0, i;
    if (t === "undefined") return 0;
    if (t === "object" && !key) return 1;
    if (t === "number") return key | 0;
    if (t === "string") { for (i = 0; i < key.length; ++i) h = (h * 31 + key.charCodeAt(i)) | 0; return h; }
    return 7;
  }
  function same(a, b) { return typeof a !== typeof b ? false : a == b; }
  function Entry(key, h, value) { this._key = key; this._value = value; this._hash = h; this._next = null; }
  Entry.prototype = { get key() { return this._key; } };
  function Other(key, h, value) { this._next = null; this._hash = h; this._value = value; this._key = key; this.more = 1; }
  function Table(n) { this._data = new Array(n); this._n = 0; }
  Table.prototype = {
    find: function (key, index, h) {
      var e = this._data[index];
      while (e && (e._hash !== h || !same(key, e._key))) e = e._next;
      return e;
    },
    add: function (key, index, h) { var e = new Entry(key, h, null); e._next = this._data[index]; this._data[index] = e; this._n++; return e; },
    put: function (key, value) {
      var h = hash(key), index = h & (this._data.length - 1), e = this.find(key, index, h), r;
      if (!e) e = this.add(key, index, h);
      r = e._value; e._value = value; return r;
    },
    get: function (key) { var h = hash(key), e = this.find(key, h & (this._data.length - 1), h); return e ? e._value : null; },
    entry: function (key) { var h = hash(key); return this.find(key, h & (this._data.length - 1), h); },
    swap: function () { Entry = Other; }
  };
  return Table;
})();
function fill(n, size) { var t = new Table(size), i; for (i = 0; i < n; i++) t.put(i, i * 3); return t; }
function sum(t, n, r) { var s = 0, i, j; for (j = 0; j < r; j++) for (i = 0; i < n; i++) s = (s + t.get(i)) | 0; return s; }
function keys(t, ks) { var s = "", i; for (i = 0; i < ks.length; i++) { s += String(t.put(ks[i], i)) + ","; s += String(t.get(ks[i])) + ";"; } return s; }
function run(n) { var t = new Table(1024), i, j, s = 0; for (i = 0; i < n; i++) t.put(i, i * 3); for (j = 0; j < 4; j++) for (i = 0; i < n; i++) s = (s + t.get(i)) | 0; return s; }
var out = [], a = 0, i, t;
for (i = 0; i < 12; i++) a = (a + run(3000)) | 0;
for (i = 0; i < 12; i++) { t = fill(600, 256); a = (a + sum(t, 600, 3)) | 0; }
out.push("train " + a);
if (!TRAIN) {
  var tr = function (f) { try { return String(f()); } catch (e) { return "throws " + e.constructor.name + " " + e.message; } };
  var odd = ["a", "bb", "a", "", "\u4e00x", null, undefined, true, false, 1.5, -0, NaN, 4294967297, 10n, Symbol.iterator, {}, function () {}, [1], "bb"];
  t = fill(40, 16);
  out.push(tr(() => keys(t, odd)));
  out.push(tr(() => keys(t, odd)));
  t = fill(40, 16); t.entry(3).extra = 1; t.entry(35).extra = 2;
  out.push(tr(() => sum(t, 45, 2)) + " " + tr(() => fill(5, 16).get("x")));
  delete t.entry(5)._value; delete t.entry(20)._next; t.entry(20)._next = null;
  out.push(tr(() => sum(t, 45, 2)));
  t = fill(40, 16); Object.defineProperty(t.entry(37), "_value", { get() { out.push("get"); return 5; }, set(v) { out.push("set " + v); } });
  out.push(tr(() => sum(t, 40, 1)) + tr(() => t.put(37, 8)));
  t = fill(40, 16); Object.freeze(t.entry(38));
  out.push(tr(() => t.put(38, 1)) + tr(() => t.get(38)));
  t = fill(40, 16); Object.defineProperty(t.entry(36), "_next", { get() { out.push("next"); return null; } });
  out.push(tr(() => sum(t, 40, 1)));
  t.swap();
  out.push(tr(() => run(2000)) + " " + tr(() => sum(t, 40, 1)) + " " + tr(() => t.put(100, 1)) + tr(() => t.get(100)) + tr(() => t.get(4)));
  t = fill(500, 64);
  out.push(tr(() => sum(t, 520, 2)) + " " + tr(() => keys(t, odd)));
}
var text = out.join("\n"), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
print(text);
JS
# the first program never stores the variable again, so its construct is expanded; the second does
grep -v "swap" "$W/one.js" > "$W/fixed.js"
cp "$W/one.js" "$W/stored.js"
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "hash() inlined at pc" "$p/u.c" || { echo "FAIL $1: no region expands the hash function"; return 1; }
  [ "$1" = stored ] || grep -q "inlined: Entry" "$p/u.c" || { echo "FAIL $1: no region constructs the closure's class"; return 1; }
  # the frames an exit builds for inlined callees have the registers of the compiled bodies: the collector scans them over that many
  ! grep -qE "rg_cont_[0-9a-f]+, .*QJS_AOT_LIGHT_PREFIX_SLOTS \+ [0-9]+ \+ [0-9]" "$p/u.c" && grep -qE "QJS_AOT_LIGHT_PREFIX_SLOTS \+ [0-9]+ \+ Q2_FR_" "$p/u.c" || { echo "FAIL $1: an exit's frame is sized by a number"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one fixed & a=$!; one stored & b=$!
wait $a; ra=$?; wait $b; rb=$?
[ $ra = 0 ] && [ $rb = 0 ] && echo "PASS closure-class-region-test" || { echo "FAIL closure-class-region-test"; exit 1; }
