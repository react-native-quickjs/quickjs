#!/bin/bash
#
# unit-optnone-test.sh -- a function body longer than the line limit is built without optimisation, the others are not.
#
# A generated body of tens of thousands of straight-line lines took clang more time and memory than the rest of the unit together (a
# compile that never finished inside the build's memory limit). unit-build.py marks a function longer than UNIT_BUILD_OPTNONE_LINES
# (default 20000) `optnone`; a shorter one keeps its optimisation. A unit with one long and one short function is split, and only the long
# one's part carries the attribute.
#
#   tools/aot/unit-optnone-test.sh [workdir]
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${1:-$ROOT/.local/scratch/unit-optnone-test}
rm -rf "$W"; mkdir -p "$W"
h1=0123456789abcdef0123456789abcdef; h2=fedcba9876543210fedcba9876543210
{
  echo '#define E_TEXT'
  echo "static int aot_f_$h2(int x)"; echo '{'; echo '  return x + 1;'; echo '}'
  echo "static int aot_f_$h1(int x)"; echo '{'
  for i in $(seq 1 60); do echo "  x += $i;"; done
  echo '  return x;'; echo '}'
} > "$W/u.c"
UNIT_BUILD_OPTNONE_LINES=30 python3 "$ROOT/tools/aot/unit-build.py" "$W/u.c" --out "$W/parts" --cc true --split-only --budget 10 > "$W/split.log" 2>&1 || { cat "$W/split.log"; echo "FAIL split"; exit 1; }
big=$(cat "$W"/parts/*.c | grep -c "optnone.*aot_f_$h1(int x)")
small=$(cat "$W"/parts/*.c | grep -c "optnone.*aot_f_$h2(int x)")
if [ "$big" -ge 1 ] && [ "$small" -eq 0 ]; then echo "ok   long body is optnone, short body is not"; else echo "FAIL optnone: long=$big short=$small"; exit 1; fi
