#!/bin/bash
#
# class-ctor-call-test.sh -- a compiled class constructor throws without `new` and runs with it, however it is called.
#
# The loads of `arguments`, `new.target`, the home object, `this` and the parameters come before the check that a class constructor
# begins with, so the check can be far into the program (classes B, C and D). The call sites are hot and each sees one class, so they
# would enter its compiled body directly if they took it for an ordinary function.
#
#   tools/aot/class-ctor-call-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/class-ctor-call-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
{
cat <<'E'
(function () {
  class A { constructor(a, b) { this.b = a + b; } }
  class B { constructor(a, b) {
    const g = () => new.target; const h = () => super.toString; const k = () => this; const m = () => a + b;
    this.b = arguments.length + (h() ? 1 : 0) + (g() === B ? 1 : 0) + (k() === this ? 1 : 0) + (m() ? 0 : 1);
  } }
  class C { constructor(a, b) { const g = () => new.target; const h = () => super.toString; const k = () => this;
    this.b = arguments.length + (h() ? 1 : 0) + (g() === C ? 1 : 0) + (k() === this ? 1 : 0); } }
  class D extends A { constructor(a, b) {
    const g = () => new.target; const h = () => super.toString; const k = () => this; const m = () => a + b;
    super(a, b); this.c = arguments.length + (h() ? 1 : 0) + (g() === D ? 1 : 0) + (k() === this ? 1 : 0) + m();
  } }
  function kind(f) { try { return 'returned ' + typeof f(); } catch (e) { return e.name + ': ' + e.message; } }
  var out = {}, sum = 0, k, list = [3, 1, 2], pair = [1, 2, 3, 4];
E
for c in A B C D; do sed "s/%/$c/g" <<'E'
  var box% = { f%: % }, get% = Object.defineProperty({}, 'g%', { get: % });
  function W%() { this.init%.apply(this, arguments); }
  W%.prototype.init% = %;
  var sites% = {
    'new': function () { return new %(1, 2, 3, 4).b === 'x%'; },
    construct: function () { return Reflect.construct(%, pair).b === 'x%'; },
    plain: function () { return %(1, 2, 3, 4) === 'x%'; },
    few: function () { return %(1) === 'x%'; },
    method: function () { return box%.f%(1, 2, 3, 4) === 'x%'; },
    call: function () { return %.call(box%, 1, 2, 3, 4) === 'x%'; },
    apply: function () { return %.apply(box%, pair) === 'x%'; },
    spread: function () { return %(...pair) === 'x%'; },
    reflect: function () { return Reflect.apply(%, box%, pair) === 'x%'; },
    wrapper: function () { return new W%(1, 2, 3, 4) === 'x%'; },
    getter: function () { return get%.g% === 'x%'; },
    map: function () { return list.map(%) === 'x%'; },
    forEach: function () { return list.forEach(%) === 'x%'; },
    reduce: function () { return list.reduce(%, 0) === 'x%'; },
    sort: function () { return list.sort(%) === 'x%'; },
    replace: function () { return 'abc'.replace(/b/, %) === 'x%'; },
    from: function () { return Array.from(list, %) === 'x%'; }
  };
  for (k = 0; k < 300; k++) sum += new %(k & 7, 2, 3).b;
  for (k = 0; k < 60; k++) for (var n% in sites%) out['% ' + n% + ' ' + kind(sites%[n%])] = 1;
E
done
echo "  print(sum); print(Object.keys(out).join('\\n'));"
echo "})();"
} > "$W/t.js"
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL class-ctor-call-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL class-ctor-call-test: the plain run"; exit 1; }
# 4 classes: 15 ways to call without `new` throw, 2 ways to construct do not
[ "$(grep -c "TypeError: class constructors must be invoked with 'new'" "$W/plain.txt")" = 60 ] && [ "$(grep -c 'returned boolean' "$W/plain.txt")" = 8 ] ||
  { echo "FAIL class-ctor-call-test: the interpreter"; cat "$W/plain.txt"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL class-ctor-call-test"; diff "$W/plain.txt" "$W/aot.txt" | head -40; exit 1; fi
# the constructors run compiled (a constructor has no name in the statistics; each is entered 1320 times or more)
awk '/^unit-stats fn=<null> / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } if (v["enters"] >= 1000 && v["off"] == 0) n++ }
     END { exit !(n >= 3) }' "$W/stats.txt" || { echo "FAIL class-ctor-call-test: a constructor does not run compiled"; grep -E "fn=<null> " "$W/stats.txt"; exit 1; }
echo "PASS class-ctor-call-test"
