#!/bin/bash
#
# moved-object-test.sh -- an object that a compiled region makes in its frame and that outlives it moves to the heap as a nursery cell.
#
# The moved object is the only owner of strings, vectors and arrays made just before; it is kept, read much later, extended, and used as
# a weak key, with nurseries small enough that a collection runs between most of these steps.
#
#   tools/aot/moved-object-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/moved-object-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
class Vec { constructor(x, y, z) { this.x = x; this.y = y; this.z = z; } dot(o) { return this.x * o.x + this.y * o.y + this.z * o.z; } }
class Info {   // more fields than the four a small cell holds
  isHit = false; hitCount = 0; shape = null; position = null; normal = null; color = null; distance = null;
  constructor() { this.color = Info.base; }
}
Info.base = new Vec(9, 9, 9);
class Pair { constructor(a, b) { this.a = a; this.b = b; } }
class Ball {
  constructor(c, r, name) { this.c = c; this.r = r; this.name = name; }
  hit(o, d) {   // the object is made in the frame and moves out when it is returned
    const info = new Info(); info.shape = this;
    const px = o.x - this.c.x, b = px * d.x + (o.y - this.c.y) * d.y, q = this.r * this.r - (px * px - b * b);
    if (q > 0) { info.isHit = true; info.distance = -b - Math.sqrt(q); info.position = new Vec(o.x + d.x * info.distance, o.y + d.y, o.z); info.normal = new Vec(px, b, q); info.color = this.c; }
    return info;
  }
}
class World {
  constructor(shapes) { this.shapes = shapes; this.seen = 0; }
  nearest(o, d, skip) {   // `best` is one of two objects of the loop, or the first
    let best = new Info(), hits = 0; best.distance = 2000;
    for (let i = 0; i < this.shapes.length; i++) { const s = this.shapes[i]; if (s !== skip) { const f = s.hit(o, d); if (f.isHit && f.distance < best.distance) { best = f; hits++; } } }
    best.hitCount = hits; this.seen += hits;
    return best;
  }
  label(i, o) {   // the only owner of a string just made is the moved object
    const info = new Info(); info.shape = 'shape ' + i + ':' + o.x; info.normal = [i, i + 0.5]; info.position = { at: i };
    if (i % 3 === 0) return info;
    return new Pair(info, 'tail ' + i);
  }
  nest(i) { const v = new Vec(i, 'y' + i, i / 2), p = new Pair(v, 'p' + i); if (i & 1) return p; return p.a; }
}
const w = new World([new Ball(new Vec(1, 2, 3), 2.5, 'one'), new Ball(new Vec(4, 0, 1), 3.5, 'two'), new Ball(new Vec(-3, 1, 0), 1.5, 'three')]);
const out = [], ring = new Array(64).fill(null), weak = new WeakMap(), kept = [];
let h = 0, sum = 0;
const add = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
const show = (f) => f === null ? '-' : f instanceof Pair ? 'P(' + show(f.a) + ',' + f.b + ')' : f instanceof Vec ? [f.x, f.y, f.z].join('/') :
  [f.isHit, f.hitCount, f.shape instanceof Ball ? f.shape.name : f.shape, f.position && (f.position.at ?? show(f.position)), f.normal && (f.normal.length ? f.normal.join('+') : show(f.normal)), show(f.color), f.distance].join(' ');
const N = 60000;
for (let i = 0; i < N; i++) {
  const o = new Vec((i % 11) - 5, (i % 7) / 3, i % 5), d = new Vec(0.6, 0.8, 0);
  const best = w.nearest(o, d, w.shapes[i % 4]);
  sum += best.distance + best.hitCount;
  const j = i & 63, old = ring[j];
  if (old !== null && (i & 1023) < 64) add(show(old));   // read long after it was made
  ring[j] = i % 5 === 0 ? best : i % 5 === 1 ? w.label(i, o) : i % 5 === 2 ? w.nest(i) : i % 5 === 3 ? new Pair(best, o) : old;
  if (i % 997 === 0) { best.extra = 'more ' + i; best.again = [i]; kept.push(best); weak.set(best, 'w' + i); }   // grows after the move
  if (i % 1999 === 0) { best.position = new Vec(i, 0, 0); delete best.hitCount; kept.push(new Pair(best, w)); }
}
out.push(h, sum.toFixed(6), w.seen, kept.length);
for (const r of ring) out.push(show(r));
for (const k of kept.slice(0, 24)) out.push(k instanceof Pair ? show(k.a) + ' ' + ('hitCount' in k.a) : show(k) + ' ' + k.extra + ' ' + k.again + ' ' + weak.get(k) + ' ' + Object.keys(k).length);
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
grep -q 'qjs_aot_stack_migrate(ctx, SKV_' "$W/u.c" || { echo "FAIL moved object: no object moves out of a frame"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
grep -q '^aot: unit=1 .*enter=[1-9]' "$W/stats.txt" || { echo "FAIL moved object: compiled code did not run"; exit 1; }
[ "$(wc -l < "$W/plain.txt")" -ge 50 ] || { echo "FAIL moved object: plain"; tail -3 "$W/plain.txt"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL moved object"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
for n in 1 2 3; do
  QJS_Y_NCH=$n QJS_Y_CHECK=1 "$W/run-aot" "$W/t.bc" > "$W/aot-$n.txt" 2> "$W/check-$n.txt"
  cmp -s "$W/plain.txt" "$W/aot-$n.txt" || { echo "FAIL moved object: a nursery of $n chunks"; diff "$W/plain.txt" "$W/aot-$n.txt" | head; exit 1; }
  grep -q Y_CHECK "$W/check-$n.txt" && { echo "FAIL moved object: a cell with references is no root"; exit 1; }
done
echo "ok   moved object: $(wc -l < "$W/plain.txt") lines"
