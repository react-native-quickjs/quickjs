#!/bin/bash
#
# joined-access-position-test.sh -- in compiled code, a getter, a setter and an error have the position of their own access.
#
# Two reads in a row are one instruction, and either can call a function or fail; so can each of several stores in a row to one object. The
# backtrace shows the place of that access, as in the interpreter. S2 and S5 have the same code, and so one compiled body, at two places.
#
#   tools/aot/joined-access-position-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/joined-access-position-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/t.js" <<'E'
(function () {
  var stack = '', want = false, out = {};
  function note() { if (want) stack = new Error().stack; return { y: 1 }; }
  function take(name, e) {
    var l = (e ? e.stack : stack).split('\n').filter(function (x) { return x.indexOf(name) >= 0; })[0];
    out[name + ' ' + (l ? l.replace(/^.*?(:\d+:\d+)\)?$/, '$1') : 'none')] = 1;
  }
  function R1(o) { var n = 1;
    return n && o.box.g; }
  function R2(o) { var n = 1;
    return n && o.first.y; }
  function R3(o) { var n = 1;
    return n && o.p.y; }
  function R4(o) { var n = 1;
    return n && o.none.y; }
  function S1(a) { 'use strict'; this.s = a;
    this.p = a;
    this.q = a; }
  function S2(a) { 'use strict'; this.p = a;
    this.s = a;
    this.q = a; }
  function S3(a) { 'use strict'; this.p = a;
    this.q = a;
    this.s = a; }
  function S4(a) { 'use strict'; this.p = a; this.q = a; this.r = a;
    this.s = a; }
  function T3(o, a) { 'use strict'; o.p = a;
    o.q = a;
    o.s = a; return o; }
  function S5(a) { 'use strict'; this.p = a; this.s = a; this.q = a; }
  var setter = Object.defineProperty({}, 's', { set: function (v) { note(); }, configurable: true });
  var fixed = Object.defineProperty({}, 's', { value: 1, writable: false });
  var frozen = Object.freeze({ p: 1, q: 1, s: 1 });
  var o = { box: { get g() { return note(); } }, get first() { return note(); }, p: new Proxy({}, { get: function () { return note(); } }) };
  var plain = { box: { g: 2 }, first: { y: 3 }, p: { y: 4 }, none: { y: 5 } };
  var none = {};
  var ctors = [['S1', S1], ['S2', S2], ['S3', S3], ['S4', S4], ['S5', S5]], puts = [['T3', T3]], reads = [['R1', R1], ['R2', R2], ['R3', R3], ['R4', R4]];
  function round(k) {
    var i, r = 0;
    want = false;
    for (i = 0; i < 4; i++) r += typeof reads[i][1](plain);
    for (i = 0; i < 5; i++) { ctors[i][1].prototype = none; new ctors[i][1](k); }
    for (i = 0; i < 1; i++) puts[i][1]({ p: 0, q: 0, s: 0 }, k);
    if (k % 80 !== 79) return r;
    want = true;
    for (i = 0; i < 4; i++) {
      stack = '';
      try { reads[i][1](o); take(reads[i][0]); } catch (e) { take(reads[i][0], e); }
    }
    for (i = 0; i < 5; i++) {
      ctors[i][1].prototype = setter; new ctors[i][1](k); take(ctors[i][0]);
      ctors[i][1].prototype = fixed; try { new ctors[i][1](k); } catch (e) { take(ctors[i][0], e); }
    }
    for (i = 0; i < 1; i++) {
      puts[i][1](Object.create(setter), k); take(puts[i][0]);
      try { puts[i][1](Object.create(fixed), k); } catch (e) { take(puts[i][0], e); }
      try { puts[i][1](frozen, k); } catch (e) { take(puts[i][0], e); }
    }
    return r;
  }
  for (var k = 0; k < 400; k++) round(k);
  print(Object.keys(out).sort().join('\n'));
})();
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/t.bc" > /dev/null || exit 2
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/t.qjsprof" --min-calls 10 --min-loop-iters 10 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL joined-access-position-test: generator"; exit 1; }
clang $CF "$B/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" && clang $CF -DQJS_AOT=1 "$B/run.c" "$B/eng.o" "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1 || { echo "FAIL joined-access-position-test: the plain run"; exit 1; }
[ -s "$W/plain.txt" ] || { echo "FAIL joined-access-position-test: nothing printed"; exit 1; }
cat > "$W/want.txt" <<'E'
R1 :9:17
R2 :11:17
R3 :13:17
R4 :15:17
S1 :16:43
S2 :20:14
S3 :24:14
S4 :26:14
S5 :30:55
T3 :27:43
T3 :29:11
E
cmp -s "$W/want.txt" "$W/plain.txt" || { echo "FAIL joined-access-position-test: the interpreter"; diff "$W/want.txt" "$W/plain.txt"; exit 1; }
(ulimit -c 0; QJS_AOT_UNIT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt")
if ! cmp -s "$W/plain.txt" "$W/aot.txt"; then echo "FAIL joined-access-position-test"; diff "$W/plain.txt" "$W/aot.txt" | head -20; exit 1; fi
awk '/^unit-stats fn=(R[1-4]|S[1345]) / { for (i = 1; i <= NF; i++) { split($i, a, "="); v[a[1]] = a[2] } n++; if (v["exits"] + v["refuses"] > 100 || v["off"] > 0 || v["enters"] + v["inlined"] == 0) bad = 1 }
     END { exit !(n == 8 && !bad) }' "$W/stats.txt" || { echo "FAIL joined-access-position-test: the compiled body is left"; grep -E "fn=(R|S|T)[1-5] " "$W/stats.txt"; exit 1; }
echo "PASS joined-access-position-test"
