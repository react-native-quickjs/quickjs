#!/bin/bash
#
# lazy-bodies-test.sh -- compiled code does the same work whether a bundle's function bodies are read at once or, as an app reads them, at their first call.
#
# The program makes instances of its classes, calls their methods and reads their getters only from the loops of two functions, so nothing has read a body
# when the compiled code asks for it. Both runs must print what the plain run prints; the lazy one may call into the interpreter as often as the other.
#
#   tools/aot/lazy-bodies-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/lazy-bodies-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text; LAZY=1 reads the bodies at their first call
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' \
    -e 's/JS_READ_OBJ_BYTECODE)/JS_READ_OBJ_BYTECODE | (getenv("LAZY") ? JS_READ_OBJ_LAZY : 0))/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" && grep -q LAZY "$W/run.c" || exit 2
cat > "$W/p.js" <<'JS'
// an old-style class whose methods run only from the loops of `run`
function Entry(key, hash, next) { this.key = key; this.hash = hash; this.next = next; this.value = null; }
Entry.prototype = { matches: function (key, hash) { return this.hash === hash && this.key === key; }, get twice() { return this.value; } };
function Table() { this.count = 0; this.slots = this.allocate(16); this.limit = 12; }
Table.prototype = {
  allocate: function (n) { const a = []; for (let i = 0; i < n; i++) a.push(null); return a; },
  slotOf: function (hash) { return hash & (this.slots.length - 1); },
  hashOf: function (key) { return key * 7 + 3; },
  find: function (key, hash, slot) {
    let e = this.slots[slot];
    while (e !== null && !e.matches(key, hash)) e = e.next;
    return e;
  },
  get: function (key) { const h = this.hashOf(key), e = this.find(key, h, this.slotOf(h)); return e === null ? null : e.value; },
  put: function (key, value) {
    const h = this.hashOf(key), slot = this.slotOf(h);
    let e = this.find(key, h, slot);
    if (e === null) {
      e = this.slots[slot] = new Entry(key, h, this.slots[slot]);
      if (++this.count > this.limit) this.grow();
    }
    const old = e.value;
    e.value = value;
    return old;
  },
  grow: function () {
    const slots = this.allocate(this.slots.length * 2);
    for (let i = 0; i < this.slots.length; i++) {
      let e = this.slots[i];
      while (e !== null) { const next = e.next, k = e.hash & (slots.length - 1); e.next = slots[k]; slots[k] = e; e = next; }
    }
    this.slots = slots;
    this.limit = slots.length * 3 / 4;
  }
};
function run(n) {
  const t = new Table();
  let s = 0;
  for (let i = 0; i < n; i++) t.put(i, i * 3);
  for (let k = 0; k < 5; k++) for (let i = 0; i < n; i++) s = (s + t.get(i)) | 0;
  return s;
}
class Point {
  constructor(x, y) { this.x = x; this.y = y; }
  get sum() { return this.x; }
  plus(o) { return new Point(this.x + o.x, this.y + o.y); }
}
function walk(n) { let p = new Point(0, 1), s = 0; const d = new Point(1, 2); for (let i = 0; i < n; i++) { p = p.plus(d); s = (s + p.sum) | 0; } return s + p.y; }
const out = [];
for (let k = 0; k < 20; k++) out.push(run(3000) + ":" + walk(3000));
// a class that no compiled function met before, and one that is never used
class Late extends Point { constructor(k) { super(k, k); this.late = true; } get sum() { return -this.x; } }
class Never { constructor() { this.a = 1; } get b() { return this.a; } }
const late = new Late(3);
out.push(late.sum, late.plus(late).x, Object.keys(late).join(), Never.name, typeof Never.prototype.b, Never.toString().length);
globalThis.result = out.join(" ");
JS
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
rc=0
for f in packed flat; do
  p="$W/$f"; o=; [ $f = flat ] && o=--no-pack
  mkdir -p "$p"
  "$B/qjsc" --aot-input --strip-source $o "$W/p.js" "$p/p.bc" > /dev/null || exit 2
  QJS_AOT_PROFILE_OUT="$p/p.qjsprof" "$B/run-prof" "$p/p.bc" > /dev/null || exit 2
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p/p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p/p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $f: generator"; exit 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || exit 2
  "$W/run-plain" "$p/p.bc" > "$p/plain.txt" 2>&1
  LAZY=1 "$W/run-plain" "$p/p.bc" > "$p/plain-lazy.txt" 2>&1
  QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p/p.bc" > "$p/eager.txt" 2> "$p/eager.stats"
  LAZY=1 QJS_AOT_UNIT_STATS=1 "$p/run-aot" "$p/p.bc" > "$p/lazy.txt" 2> "$p/lazy.stats"
  for v in plain-lazy eager lazy; do cmp -s "$p/plain.txt" "$p/$v.txt" || { echo "FAIL $f: $v"; diff "$p/plain.txt" "$p/$v.txt" | head -6; rc=1; }; done
  sum() { awk '/^unit-stats enters=/ { for (i = 2; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } print v["enters"] + v["handoffs"] + v["refuses"] + v["exits"] }' "$1"; }
  e=$(sum "$p/eager.stats"); l=$(sum "$p/lazy.stats")
  if [ -n "$e" ] && [ -n "$l" ] && [ "$e" -gt 0 ] && [ "$l" -le $((e + e / 10 + 20)) ]; then echo "ok   $f: $e entries and exits when read at once, $l when read lazily"
  else echo "FAIL $f: ${e:-none} entries and exits when read at once, ${l:-none} when read lazily"; rc=1; fi
done
[ $rc = 0 ] && echo "PASS lazy-bodies-test" || { echo "FAIL lazy-bodies-test"; exit 1; }
