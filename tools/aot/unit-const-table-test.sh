#!/bin/bash
#
# unit-const-table-test.sh -- a const q2_ table of a split unit is a copy in every part, so a lookup of a constant entry folds there.
#
# A generated unit defines its const tables (the layout claims) after the code that reads them. Cut into parts, a table defined once in rt.c
# is an external symbol to every other part, and a lookup at a known index is a load there instead of the constant the whole unit folds
# it to. unit-build.py keeps each part's own copy of a const table; a mutable table stays one definition in rt.c.
#
#   tools/aot/unit-const-table-test.sh [workdir]
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${1:-$ROOT/.local/scratch/unit-const-table-test}
rm -rf "$W"; mkdir -p "$W"
h1=0123456789abcdef0123456789abcdef; h2=fedcba9876543210fedcba9876543210
cat > "$W/u.c" <<EOT
#define E_TEXT
extern const unsigned char q2_tab[][4];
extern unsigned char q2_mut[4];
static inline int q2_get(unsigned id, unsigned k) { return q2_tab[id][k]; }
static int aot_f_$h2(int x)
{
  return x + q2_get(1, 2) + q2_mut[0];
}
static int aot_f_$h1(int x)
{
  return x + q2_get(0, 1) + aot_f_$h2(x);
}
const unsigned char q2_tab[2][4] = { {0, 0, 0, 0}, {1, 2, 0, 0} };
unsigned char q2_mut[4] = {5, 0, 0, 0};
EOT
python3 "$ROOT/tools/aot/unit-build.py" "$W/u.c" --out "$W/parts" --cc "clang -O2 -w" --budget 10 > "$W/split.log" 2>&1 || { cat "$W/split.log"; echo "FAIL build"; exit 1; }
und=$(for o in "$W"/parts/g*.o "$W"/parts/b*.o; do [ -f "$o" ] && nm "$o"; done | grep -c ' U q2_tab')
mut=$(for o in "$W"/parts/g*.o "$W"/parts/b*.o; do [ -f "$o" ] && nm "$o"; done | grep -c ' [UBD] q2_mut')
if [ "$und" -eq 0 ] && [ "$mut" -ge 1 ]; then echo "ok   const table folded in its part, mutable table shared"; else echo "FAIL const table: $und parts read q2_tab from outside, q2_mut refs $mut"; exit 1; fi
