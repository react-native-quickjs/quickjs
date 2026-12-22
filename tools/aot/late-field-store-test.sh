#!/bin/bash
#
# late-field-store-test.sh -- a region's store dispatched on the profile's shapes adds the field to an object of the class that has not gained it yet.
#
# Nodes gain two fields in either order, from a loop whose receivers mostly have them. The run then meets sealed and frozen nodes, setters and read-only properties put on
# the prototype, extra fields and other classes, all made by code the analysis cannot see. The compiled run must print what the plain run prints.
#
#   tools/aot/late-field-store-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/late-field-store-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/late.js" <<'JS'
var TRAIN = false;
function Tree() {}
Tree.prototype.root_ = null;
Tree.Node = function (key, value) { this.key = key; this.value = value; };
Tree.Node.prototype.left = null;
Tree.Node.prototype.right = null;
/* top-down splay: the first link on each side is stored into the fresh node, the others into nodes that mostly have the field */
Tree.prototype.splay_ = function (key) {
  if (!this.root_) return;
  var dummy, left, right;
  dummy = left = right = new Tree.Node(null, null);
  var current = this.root_, turns = 0;
  while (true) {
    if (++turns > 2000) throw new RangeError("cycle");
    if (key < current.key) {
      if (!current.left) break;
      if (key < current.left.key) { var tmp = current.left; current.left = tmp.right; tmp.right = current; current = tmp; if (!current.left) break; }
      right.left = current; right = current; current = current.left;
    } else if (key > current.key) {
      if (!current.right) break;
      if (key > current.right.key) { var tmp = current.right; current.right = tmp.left; tmp.left = current; current = tmp; if (!current.right) break; }
      left.right = current; left = current; current = current.right;
    } else break;
  }
  left.right = current.left; right.left = current.right; current.left = dummy.right; current.right = dummy.left;
  this.root_ = current;
};
Tree.prototype.insert = function (key, value) {
  if (!this.root_) { this.root_ = new Tree.Node(key, value); return; }
  this.splay_(key);
  if (this.root_.key == key) return;
  var node = new Tree.Node(key, value);
  if (key > this.root_.key) { node.left = this.root_; node.right = this.root_.right; this.root_.right = null; }
  else { node.right = this.root_; node.left = this.root_.left; this.root_.left = null; }
  this.root_ = node;
};
var log = [];
function show(o, d) { return o ? "(" + (d < 9 ? show(o.left, d + 1) : "") + o.key + ":" + Object.keys(o).join("") + (d < 9 ? show(o.right, d + 1) : "") + ")" : "."; }
function many(t, n, seed) { var i, s = 0; for (i = 0; i < n; i++) { seed = (seed * 1103515245 + 12345) & 0x7fffffff; t.insert(seed % 997, i); t.splay_((seed >> 8) % 997); s = (s * 3 + t.root_.key) | 0; } return s; }
var out = [], i, a = 0, t;
for (i = 0; i < 40; i++) { t = new Tree(); a = (a + many(t, 600, i)) | 0; }
out.push("train " + a);
/* the edits are code the program makes at run time: the analysis of the program does not see them */
if (!TRAIN) (0, eval)(`var tr = function (f) { try { return String(f()); } catch (e) { return "throws " + e.constructor.name; } };
  var P = Tree.Node.prototype;
  var go = function (edit, seed) {
    var t = new Tree(), r = tr(() => many(t, 24, seed)), i, n = [];
    (function walk(o, d) { if (!o || d > 30) return; n.push(o); walk(o.left, d + 1); walk(o.right, d + 1); })(t.root_, 0);
    if (edit) edit(n, t);
    for (i = 0; i < 6; i++) r += " " + tr(() => many(t, 5, seed + i * 77));
    out.push(r + " " + tr(() => show(t.root_, 0)));
  };
  go(null, 5); go(null, 6);
  go(function (n) { n.forEach(function (o, i) { if (i & 1) o.extra = i; }); }, 7);
  go(function (n) { Object.preventExtensions(n[1]); Object.seal(n[3]); }, 8);
  go(function (n) { Object.freeze(n[2]); }, 9);
  go(function (n, t) { t.root_ = { key: 500, value: 1, left: t.root_ }; }, 10);
  go(function (n, t) { t.root_ = new Proxy(t.root_, { set: function (o, k, x) { log.push(String(k)); o[k] = x; return true; } }); }, 11);
  go(function (n) { n.forEach(function (o, i) { if (i % 3 == 0) delete o.left; if (i % 4 == 0) delete o.right; }); }, 12);
  Object.defineProperty(P, "left", { set: function (x) { log.push("L" + this.key); }, get: function () { return null; }, configurable: true }); go(null, 13);
  Object.defineProperty(P, "left", { value: null, writable: false, configurable: true }); go(null, 14);
  Object.defineProperty(P, "left", { value: null, writable: true, configurable: true }); go(null, 15);
  delete P.right; go(null, 16); P.right = null; go(null, 17);
  delete P.right; Object.setPrototypeOf(P, { set right(x) { log.push("R"); }, get right() { return null; } }); go(null, 18);
  out.push(log.join());
`);
globalThis.result = out.join("\n");
JS
one() {
  local p="$W/$1"
  sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$p.js" > "$p-train.js"
  "$B/qjsc" --aot-input "$p.js" "$p.bc" > /dev/null || return 2
  "$B/qjsc" --aot-input "$p-train.js" "$p-train.bc" > /dev/null || return 2
  QJS_AOT_PROFILE_OUT="$p.qjsprof" "$B/run-prof" "$p-train.bc" > /dev/null || return 2
  mkdir -p "$p"
  "$gen" --out "$p/u.c" --layout-header "$p/u-l.h" --profile "$p.qjsprof" --min-calls 100 --min-loop-iters 100 "$p.bc" > "$p/gen.log" 2>&1 || { echo "FAIL $1: generator"; return 1; }
  grep -q "if (0) { rga_" "$p/u.c" || { echo "FAIL $1: no dispatched store adds a field"; return 1; }
  clang $CF -I"$p" -DQJS_AOT=1 -ffp-contract=off -c "$p/u.c" -o "$p/u.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$p/u.o" $L -o "$p/run-aot" || return 2
  "$W/run-plain" "$p.bc" > "$p/plain.txt" 2>&1 && [ "$(wc -l < "$p/plain.txt")" -gt 5 ] || { echo "FAIL $1: the plain run"; return 1; }
  "$p/run-aot" "$p.bc" > "$p/aot.txt" 2>&1
  if cmp -s "$p/plain.txt" "$p/aot.txt"; then echo "ok   $1: $(wc -l < "$p/plain.txt") lines"; else echo "FAIL $1"; diff "$p/plain.txt" "$p/aot.txt"; return 1; fi
}
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
one late && echo "PASS late-field-store-test" || { echo "FAIL late-field-store-test"; exit 1; }
