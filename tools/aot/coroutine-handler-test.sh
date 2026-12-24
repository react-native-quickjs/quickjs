#!/bin/bash
#
# coroutine-handler-test.sh -- a generator's own catch, finally and for-of take an exception that its compiled body raises.
#
# Compiled code returns its exceptions. The frame of a generator can have a handler open at that point, before its first yield as well as after a
# resumption, and it has to run there; the caller sees the exception only when no handler is left.
#
#   tools/aot/coroutine-handler-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/coroutine-handler-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
var log = [];
function boom(x) { throw new Error("boom " + x); }
function assertEq(a, b) { a = String(a); b = String(b); if (a !== b) throw new Error("expected " + b + ", got " + a); }
function* ret(f, x) { try { return f(x); } catch (e) { return "caught " + e.message; } }
function* fin(f, x) { try { f(x); } finally { log.push("fin" + x); } }
function* both(f, x) { try { return f(x); } catch (e) { log.push(e.message); return 1; } finally { log.push("f"); } }
function* mid(f, x) { try { yield x; f(x); } catch (e) { yield "in " + e.message; } yield "after"; return "end"; }
function* nest(f, x) { try { try { yield 1; f(x); } finally { log.push("inner"); yield 2; } } catch (e) { yield e.message; f("again"); } }
function* again(f, x) { for (var i = 0; i < 3; i++) try { yield i; f(i); } catch (e) { yield e.message; } }
function* same(f) { var n = 0; for (;;) { try { f(n); } catch (e) { if (n++ > 2) return n; yield e.message; } } }
var closed = 0;
var it = { [Symbol.iterator]() { return { next() { return { value: 1, done: false }; }, return() { closed++; return {}; } }; } };
function* loop(f, x) { for (var v of it) { f(x); yield v; } }
function* loop2(f, x) { for (var v of it) { yield v; f(x); } }
function* prop(o) { try { yield 0; return o.a.b; } catch (e) { return e instanceof TypeError; } }
function drain(g) { var r = [], s; while (!(s = g.next()).done) r.push(s.value); r.push("=" + s.value); return r.join(); }
for (var i = 0; i < 40; i++) {
  log = []; closed = 0;
  assertEq(drain(ret(boom, i)), "=caught boom " + i);
  try { drain(fin(boom, i)); assertEq(1, 2); } catch (e) { assertEq(e.message, "boom " + i); }
  assertEq(drain(both(boom, i)), "=1");
  assertEq(log.join(), "fin" + i + ",boom " + i + ",f");
  assertEq(drain(mid(boom, i)), i + ",in boom " + i + ",after,=end");
  log = []; var g = nest(boom, i); g.next(); assertEq(g.next().value, 2); assertEq(g.next().value, "boom " + i); assertEq(log.join(), "inner");
  try { g.next(); assertEq(1, 2); } catch (e) { assertEq(e.message, "boom again"); } assertEq(g.next().done, true);
  assertEq(drain(again(boom)), "0,boom 0,1,boom 1,2,boom 2,=undefined");
  assertEq(drain(same(boom)), "boom 0,boom 1,boom 2,=4");
  try { drain(loop(boom, i)); assertEq(1, 2); } catch (e) { assertEq(e.message, "boom " + i); }
  try { drain(loop2(boom, i)); assertEq(1, 2); } catch (e) { assertEq(e.message, "boom " + i); }
  assertEq(closed, 2);
  assertEq(drain(prop(i % 2 ? {} : { a: { b: false } })), i % 2 ? "0,=true" : "0,=false");
}
print("passed");
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL coroutine-handler-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL coroutine-handler-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL coroutine-handler-test: nothing printed"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL coroutine-handler-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
grep -q '^unit-stats enters=[1-9]' "$W/stats.txt" || { echo "FAIL coroutine-handler-test: no compiled code ran"; exit 1; }
echo "PASS coroutine-handler-test"
