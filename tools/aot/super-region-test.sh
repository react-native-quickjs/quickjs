#!/bin/bash
#
# super-region-test.sh -- `super(...)` of a derived constructor and `super.m()` of a method, inside a compiled function.
#
# The profile sees a base and a derived class used in a hot loop (a compiled region builds the objects, runs the derived constructor on the object its `super(...)` builds, calls the
# overridden method, whose `super.inc()` is the base class's). The unit is generated from that program alone. The program that is then run changes what the region assumed -- the
# base method, the derived method, the prototype of the home object, the parent constructor, a field the base prototype gains, the class binding, an accessor in place of a method, a
# setter on the prototype -- feeds values the region's guards leave on (doubles, strings) inside the nested frames, and the compiled run must print what the plain run prints.
#
#   tools/aot/super-region-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/super-region-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/base.js" <<'JS'
class Base {
  constructor(x) { this.x = x; this.y = x * 2; }
  get z() { return this.x + 1; }
  inc() { this.y = this.y + this.x; return this; }
}
class Derived extends Base {
  constructor(x) { super(x); this.w = x + 1; }
  inc() { super.inc(); this.w++; return this; }
}
var hook = function (i) { };
function loop(n, off) {
  var i, h = 0, o;
  for (i = 0; i < n; i++) {
    hook(i);
    o = (i & 1) ? new Derived(i + off) : new Base(i + off);
    o.inc().inc();
    h = (h * 31 + o.z + o.y + (o.w | 0)) | 0;
  }
  return h;
}
class SBase { constructor(a) { this.a = a; this.b = a + 1; } sum() { return this.a + this.b; } }
class SDer extends SBase { constructor(a) { super(a); this.x = a * 2; } sum() { return super.sum() + this.x; } }
var sobjs, hook2 = function (i) { };
function loop2(n, off) {
  var i, h = 0;
  sobjs = [new SBase(1 + off), new SDer(2 + off), new SBase(3 + off), new SDer(4 + off)];
  for (i = 0; i < n; i++) { hook2(i); h = (h + sobjs[i & 3].sum()) | 0; }
  return h;
}
var out = [], t = 0, i;
for (i = 0; i < 60; i++) t = (t + loop(3000, 0)) | 0;
for (i = 0; i < 60; i++) t = (t + loop2(3000, 0)) | 0;
out.push('train ' + t);
JS
cat > "$W/mut.js" <<'JS'
function tr(f) { try { return f(); } catch (e) { return e.constructor.name; } }
var Orig = { baseInc: Base.prototype.inc, derInc: Derived.prototype.inc, derProto: Object.getPrototypeOf(Derived.prototype), derCtorProto: Object.getPrototypeOf(Derived), D: Derived, sbSum: SBase.prototype.sum, sdSum: SDer.prototype.sum };
function restore() {
  Base.prototype.inc = Orig.baseInc; Derived.prototype.inc = Orig.derInc;
  delete Base.prototype.w; delete Base.prototype.y;
  Object.setPrototypeOf(Derived.prototype, Orig.derProto); Object.setPrototypeOf(Derived, Orig.derCtorProto);
  Derived = Orig.D;
  Object.defineProperty(Base.prototype, 'inc', { value: Orig.baseInc, writable: true, configurable: true, enumerable: false });
  hook = function (i) { };
  hook2 = function (i) { };
  Object.defineProperty(SBase.prototype, 'sum', { value: Orig.sbSum, writable: true, configurable: true, enumerable: false });
  Object.defineProperty(SDer.prototype, 'sum', { value: Orig.sdSum, writable: true, configurable: true, enumerable: false });
  Object.setPrototypeOf(SDer.prototype, SBase.prototype);
}
function run2(label, off) { out.push(label + ' ' + tr(function () { return loop2(50, off); })); restore(); }
function at2(k, f) { hook2 = function (i) { if (i === k) f(); }; }
function run(label, off) { out.push(label + ' ' + tr(function () { return loop(50, off); })); restore(); }
function at(k, f) { hook = function (i) { if (i === k) f(); }; }
run('plain', 0);
run('doubles', 0.5);
run('strings', 's');
at(5, function () { Base.prototype.inc = function () { this.y = -1; return this; }; });
run('base inc replaced', 0);
at(5, function () { Derived.prototype.inc = function () { this.w = 99; return this; }; });
run('derived inc replaced', 0);
at(5, function () { Object.setPrototypeOf(Derived.prototype, { inc: function () { this.y = 7; return this; } }); });
run('home proto replaced', 0);
Object.setPrototypeOf(Derived.prototype, { inc: function () { this.y = 8; return this; } });
run('home proto replaced before', 0);
at(5, function () { Object.setPrototypeOf(Derived, class Base2 { constructor(x) { this.x = x + 1000; this.y = 0; } }); });
run('parent constructor replaced', 0);
Base.prototype.w = 7;
run('field on the base prototype', 0);
at(5, function () { Base.prototype.w = 9; });
run('field on the base prototype mid loop', 0);
at(5, function () { Derived = class extends Base { constructor(x) { super(x); this.w = 5; } inc() { this.w += 2; return this; } }; });
run('class binding replaced', 0);
at(5, function () { Object.defineProperty(Base.prototype, 'inc', { get: function () { return function () { this.y = -5; return this; }; }, configurable: true }); });
run('accessor for the base method', 0);
at(5, function () { Object.setPrototypeOf(Derived.prototype, null); });
run('home proto null', 0);
at(5, function () { Object.defineProperty(Base.prototype, 'y', { set: function (v) { this._y = v; }, get: function () { return this._y; }, configurable: true }); });
run('setter on the base prototype', 0);
at(5, function () { Object.defineProperty(Base.prototype, 'x', { get: function () { return 3; }, set: function (v) { }, configurable: true }); });
run('accessor field', 0);
run2('super field plain', 0);
run2('super field doubles', 0.5);
run2('super field strings', 's');
at2(5, function () { delete sobjs[1].x; });
run2('field deleted', 0);
at2(5, function () { Object.defineProperty(sobjs[3], 'x', { get: function () { return 5; }, configurable: true }); });
run2('field accessor', 0);
at2(5, function () { sobjs[1].x = 'k'; });
run2('field string', 0);
at2(5, function () { sobjs[3].x = 1.5; });
run2('field double', 0);
at2(5, function () { SBase.prototype.sum = function () { return 100; }; });
run2('base sum replaced', 0);
at2(5, function () { SDer.prototype.sum = function () { return this.x; }; });
run2('derived sum replaced', 0);
at2(5, function () { Object.setPrototypeOf(SDer.prototype, { sum: function () { return 7; } }); });
run2('home proto replaced', 0);
at2(5, function () { sobjs[1].extra = 1; sobjs[1].x = 2; });
run2('shape changed', 0);
at2(5, function () { Object.setPrototypeOf(sobjs[1], SBase.prototype); });
run2('receiver reparented', 0);
class D3 extends Derived { }
var d3 = new D3(3).inc().inc();
out.push('subclass ' + [d3.x, d3.y, d3.w, d3.z, d3 instanceof D3, d3 instanceof Derived].join(','));
class D4 extends Derived { constructor(x) { super(x); this.q = 1; } inc() { super.inc(); this.q++; return this; } }
var d4 = new D4(4).inc();
out.push('subclass override ' + [d4.x, d4.y, d4.w, d4.q].join(','));
out.push('reflect ' + [Reflect.construct(Derived, [5], Base).w, Object.getPrototypeOf(Reflect.construct(Derived, [5], Base)) === Base.prototype].join(','));
out.push('call without new ' + tr(function () { return Derived(1); }));
JS
cat > "$W/end.js" <<'JS'
var text = out.join('\n'), hsh = 0;
for (i = 0; i < text.length; i++) hsh = (hsh * 31 + text.charCodeAt(i)) | 0;
globalThis.result = hsh;
globalThis.dump = text;
JS
cat "$W/base.js" "$W/end.js" > "$W/train.js"
cat "$W/base.js" "$W/mut.js" "$W/end.js" > "$W/p.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --min-calls 100 --min-loop-iters 100 "$W/train.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
if [ "$(grep -c 'rg_su_' "$W/u.c")" = 0 ]; then echo "FAIL no super region was generated"; exit 1; fi
if cmp -s "$W/plain.txt" "$W/aot.txt"; then
  echo "ok   super calls and a receiver read after them in a region: result $(cat "$W/plain.txt")"
else
  echo "FAIL super calls and a receiver read after them in a region"; diff "$W/plain.txt" "$W/aot.txt" | head
  exit 1
fi
