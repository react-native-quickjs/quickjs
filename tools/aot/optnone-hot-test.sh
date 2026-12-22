#!/bin/bash
#
# optnone-hot-test.sh -- a long function body is built without optimisation only when the profile holds little of it.
#
# unit-build.py marks bodies longer than UNIT_BUILD_OPTNONE_LINES `optnone` to bound compile time. A long body whose function the report
# weighs at UNIT_BUILD_OPTNONE_HOT percent or more is optimised all the same: unoptimised, a hot body keeps every value in its own stack
# slot and every helper as a call, and runs slower than the interpreter. Two long bodies, one hot and one cold, are split; only the cold
# one may carry the attribute. A region whose own operations are few but whose expanded functions are hot is hot. Without a report every long body is built without optimisation, as before. A cold body's branch probability
# hints become plain hints (an unoptimised body cannot lower a probability), and every part still compiles.
#
#   tools/aot/optnone-hot-test.sh [workdir]
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${1:-$ROOT/.local/scratch/optnone-hot-test}
rm -rf "$W"; mkdir -p "$W"
H=aaaaaaaa000000000000000000000001
C=cccccccc000000000000000000000002
R=dddddddd000000000000000000000003
body() { local i; echo "static int aot_s_$1(int x)"; echo "{"; for i in $(seq 40); do echo "    x = x * 3 + $i;"; done; echo "    if (Q2_EXPECT_P((x > 7), 1, 0.900)) x++;"; echo "    return x;"; echo "}"; }
{ echo '#include <stdint.h>'; echo '#define Q2_EXPECT_P(c_, v_, p_) __builtin_expect_with_probability((c_), (v_), (p_))'; echo '#define Q2_EXPECT_NP(c_, v_, p_) __builtin_expect((c_), (v_))'; body $H; echo; body $C; echo; body $R; echo; echo "int use(int x) { return aot_s_$H(x) + aot_s_$C(x) + aot_s_$R(x); }"; } > "$W/u.c"
cat > "$W/report" <<EOF
func hotfn a.js:1:1 ops=900 weight=12.5% native hex=$H
func coldfn a.js:9:1 ops=900 weight=0.1% native hex=$C
body hex=$R weight=34.0%
func rootfn a.js:19:1 ops=900 weight=0.1% native hex=$R
EOF
split() { UNIT_BUILD_OPTNONE_LINES=20 python3 "$ROOT/tools/aot/unit-build.py" "$W/u.c" --out "$W/$1" --cc "clang -O2" --split-only "${@:2}" > "$W/$1.log" 2>&1 || { echo "FAIL optnone: split failed"; cat "$W/$1.log"; exit 1; }; }
# the attribute count on the definition of $2 in split $1; "none" when the definition is missing
defs() { local d; d=$(cat "$W/$1"/*.c | grep -E "aot_s_$2\(int x\)$"); [ -n "$d" ] || { echo none; return; }; echo "$d" | grep -c optnone; }
split rep --report "$W/report"
split norep
fail=0
[ "$(defs rep $H)" = 0 ] || { echo "FAIL optnone: the hot long body is built without optimisation"; fail=1; }
[ "$(defs rep $C)" = 1 ] || { echo "FAIL optnone: the cold long body is optimised"; fail=1; }
[ "$(defs rep $R)" = 0 ] || { echo "FAIL optnone: a long region of hot functions is built without optimisation"; fail=1; }
[ "$(defs norep $H)" = 1 ] || { echo "FAIL optnone: without a report a long body is optimised"; fail=1; }
hints() { cat "$W/$1"/*.c | grep -A60 -E "aot_s_$2\(int x\)$" | grep -m1 -o 'Q2_EXPECT_N\?P'; }
[ "$(hints rep $C)" = Q2_EXPECT_NP ] || { echo "FAIL optnone: the cold body keeps a probability hint"; fail=1; }
[ "$(hints rep $H)" = Q2_EXPECT_P ] || { echo "FAIL optnone: the hot body lost its probability hint"; fail=1; }
for p in "$W"/rep/g*.c; do clang -O2 -w -I"$W/rep" -c "$p" -o "$W/part.o" 2> "$W/cc.log" || { echo "FAIL optnone: $(basename "$p") does not compile"; head -3 "$W/cc.log"; fail=1; }; done
[ $fail = 0 ] && echo "ok   a long body is optimised when hot and built without optimisation when cold"
exit $fail
