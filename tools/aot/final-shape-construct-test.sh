#!/bin/bash
#
# final-shape-construct-test.sh -- a region makes the objects of classes that constants of an enclosing function hold, and gives each exactly the fields its constructor stored.
#
# The constructors store some fields on some paths only, in two orders, and return early; the run prints every object's own keys, then puts setters and read-only
# properties on the prototypes. The second program is the first after a table of 3000 names. The third changes the prototype chain of one class at a time. The compiled run must print what the plain run prints.
#
#   tools/aot/final-shape-construct-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/final-shape-construct-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/few.js" <<'JS'
var TRAIN = false;
var lib = {};
(function () {
  class Position { constructor(line, col) { this.line = line; this.column = col; } }
  lib.Position = Position;
  class Span { constructor(start, end) { this.start = start; this.end = end; } }
  lib.Span = Span;
})();
var M = (function () {
  const Position = lib.Position, Span = lib.Span;
  class Node {
    constructor(p, pos, loc) {
      this.type = ""; this.start = pos; this.end = 0; this.loc = new Span(loc);
      if (p && p.ranges) this.range = [pos, 0];
      if (p && p.file) this.loc.file = p.file;
    }
  }
  class Some { constructor(k, v) { this.a = k; if (k & 1) this.b = v; this.c = v + 1; if (k & 2) this.d = k; } }
  class Either { constructor(k, v) { if (k & 1) { this.x = v; this.y = k; } else { this.y = k; this.x = v; } } }
  class Early { constructor(k, v) { this.m = k; if (k % 3 === 0) return; this.n = v; } }
  function pos(l, c) { return new Position(l, c); }
  function node(p, i) { return new Node(p, i, pos(i, i + 1)); }
  function some(k, v) { return new Some(k, v); }
  function either(k, v) { return new Either(k, v); }
  function early(k, v) { return new Early(k, v); }
  return { pos: pos, node: node, some: some, either: either, early: early, Position: Position, Node: Node, Some: Some };
})();
function sum(n, p) {
  var s = 0, i, o;
  for (i = 0; i < n; i++) {
    o = M.node(p, i); s = (s + o.start + o.end + o.loc.start.line + o.loc.start.column) | 0;
    o = M.some(i, i * 2); s = (s + o.a + o.c) | 0; if ("b" in o) s++; if (o.hasOwnProperty("d")) s += 2;
    o = M.either(i, 7); s = (s + o.x * 2 + o.y) | 0;
    o = M.early(i, 5); s = (s + o.m) | 0; if ("n" in o) s += 3;
  }
  return s;
}
var out = [], i, a = 0, plain = { ranges: false, file: "" };
for (i = 0; i < 40; i++) a = (a + sum(1000, plain)) | 0;
out.push("train " + a);
if (!TRAIN) {
  var tr = function (f) { try { return String(f()); } catch (e) { return "throws " + e.constructor.name + " " + e.message; } };
  var show = function (o) { return JSON.stringify(o) + Object.keys(o); };
  for (i = 0; i < 8; i++) out.push(show(M.some(i, i)) + show(M.either(i, i)) + show(M.early(i, i)) + show(M.node(plain, i)));
  out.push(show(M.node({ ranges: true, file: "f.js" }, 3)) + show(M.node({ ranges: true }, 4)) + show(M.node(null, 5)));
  Object.freeze(M.Position.prototype); out.push(show(M.pos(1, 2)));
  Object.defineProperty(M.Some.prototype, "c", { set(v) { out.push("set c " + v); }, get() { return 9; }, configurable: true });
  out.push(tr(() => show(M.some(3, 4)) + M.some(1, 1).c) + tr(() => sum(5, plain)));
  delete M.Some.prototype.c; out.push(tr(() => show(M.some(3, 4))));
  Object.defineProperty(M.Node.prototype, "end", { value: 1, writable: false, configurable: true });
  out.push(tr(() => show(M.node(plain, 6)))); delete M.Node.prototype.end;
  Object.defineProperty(Object.prototype, "line", { set(v) { out.push("set line " + v); }, configurable: true });
  out.push(tr(() => show(M.pos(5, 6)))); delete Object.prototype.line;
  out.push(tr(() => show(M.pos(7, 8))) + tr(() => sum(50, plain)) + tr(() => sum(20, { ranges: true, file: "g" })));
}
globalThis.result = out.join("\n");
JS
cat > "$W/chain.js" <<'JS'
var TRAIN = false;
var lib = {};
(function () {
  class A { constructor(v) { this.a = v; this.a2 = v + 1; } }
  class B { constructor(v) { this.b = v; this.b2 = v + 1; } }
  class C { constructor(v) { this.c = v; this.c2 = v + 1; } }
  class D { constructor(v) { this.d = v; this.d2 = v + 1; } }
  class E { constructor(v) { this.e = v; this.e2 = v + 1; } }
  class F { constructor(v) { this.f = v; this.f2 = v + 1; } }
  lib.A = A; lib.B = B; lib.C = C; lib.D = D; lib.E = E; lib.F = F;
})();
var out = [], M = (function () {
  const A = lib.A, B = lib.B, C = lib.C, D = lib.D, E = lib.E, F = lib.F;
  function all(v) { return [new A(v), new B(v), new C(v), new D(v), new E(v), new F(v)]; }
  function run(n) { var s = 0, i, o; for (i = 0; i < n; i++) { o = all(i); s = (s + o[0].a + o[1].b2 + o[2].c + o[3].d2 + o[4].e + o[5].f2) | 0; } return s; }
  return { all: all, run: run };
})();
var i, a = 0;
for (i = 0; i < 40; i++) a = (a + M.run(1000)) | 0;
out.push("train " + a);
if (!TRAIN) {
  var show = function (name, f) { var r; try { f(); r = JSON.stringify(M.all(1)) + M.run(20); } catch (e) { r = e.constructor.name; } out.push(name + " " + r); };
  var note = function (name) { return { set(v) { if (seen.length < 9) seen.push(name + v); }, get() { return 7; }, configurable: true }; }, seen = [];
  show("same", function () {});
  show("a plain property on the prototype", function () { lib.A.prototype.a = 5; });
  show("it becomes a setter", function () { Object.defineProperty(lib.A.prototype, "a", note("a")); });
  show("a read-only one", function () { Object.defineProperty(lib.B.prototype, "b2", { value: 3, configurable: true }); });
  show("removed", function () { delete lib.B.prototype.b2; });
  show("a setter behind a plain property", function () { lib.C.prototype.c = 1; Object.defineProperty(Object.prototype, "c", note("c")); });
  show("which is deleted", function () { delete lib.C.prototype.c; });
  show("no setter", function () { delete Object.prototype.c; });
  show("another prototype of the prototype", function () { Object.setPrototypeOf(lib.D.prototype, { set d2(v) { seen.push("d" + v); } }); });
  show("a frozen prototype with the field", function () { lib.E.prototype.e = 0; Object.freeze(lib.E.prototype); });
  show("a proxy", function () { Object.setPrototypeOf(lib.F.prototype, new Proxy({}, { set(t, k, v, r) { seen.push(String(k)); return Reflect.defineProperty(r, k, { value: v + 1, enumerable: true, configurable: true, writable: true }); } })); });
  out.push(seen.slice(0, 60).join());
}
globalThis.result = out.join("\n");
JS
# the same program after a table of more names than the analysis once told apart
{ sed -n 1p "$W/few.js"; node -e 'let s="var entities = {";for(let i=0;i<3000;i++)s+="name"+i+":"+i+",";console.log(s+"};")'; sed 1d "$W/few.js"; } > "$W/many.js"
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "qjs_aot_class_shape" "$p/u.c" || { echo "FAIL $1: no region makes an object in its final shape"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one few & a=$!; one many & b=$!; one chain & c=$!
wait $a; ra=$?; wait $b; rb=$?; wait $c; rc=$?
[ $ra = 0 ] && [ $rb = 0 ] && [ $rc = 0 ] && echo "PASS final-shape-construct-test" || { echo "FAIL final-shape-construct-test"; exit 1; }
