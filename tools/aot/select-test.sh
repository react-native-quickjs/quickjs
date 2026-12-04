#!/bin/bash
#
# select-test.sh -- qjsaot --list-functions and --select.
#
# A program with two hot functions is profiled; --list-functions must name both
# with their source lines, and a unit generated with --select naming one of them
# must emit that one only, where the unrestricted unit emits both.
#
#   tools/aot/select-test.sh <qjsaot> <qjsc> <run-prof> [workdir]
#   qjsc: register-VM qjsc (--aot-input); run-prof: a QJS_AOT_PROFILE=1 runner of qjsc bytecode.
set -u
gen=$1; qjsc=$2; prof=$3
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${4:-$ROOT/.local/scratch/select-test}
mkdir -p "$W"
cat > "$W/p.js" <<'JS'
function alpha(n) { var s = 0; for (var k = 0; k < 500; k++) s += (n * k) & 7; return s; }
function beta(n) { var s = 0; for (var k = 0; k < 500; k++) s += (n ^ k) & 5; return s; }
var t = 0; for (var i = 0; i < 2000; i++) t += alpha(i) + beta(i);
JS
"$qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$prof" "$W/p.bc" > /dev/null || exit 2
"$gen" --list-functions "$W/fns.txt" "$W/p.bc" || { echo "FAIL --list-functions"; exit 1; }
a=$(awk '$5 == "alpha" && $2 == 1 {print $1}' "$W/fns.txt")
b=$(awk '$5 == "beta" && $2 == 2 {print $1}' "$W/fns.txt")
[ -n "$a" ] && [ -n "$b" ] || { echo "FAIL list: $(cat "$W/fns.txt")"; exit 1; }
printf '# alpha only\n%s\n' "$a" > "$W/sel.txt"
emitted() { "$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" --min-ops 1 "$@" "$W/p.bc" 2>&1 |
  sed -n 's/.* \([0-9]*\) emitted.*/\1/p'; }
n_all=$(emitted); n_sel=$(emitted --select "$W/sel.txt")
grep -q "aot_g_$a\|$a" "$W/u.c" || { echo "FAIL selected unit lacks alpha"; exit 1; }
if [ "$n_all" = 2 ] && [ "$n_sel" = 1 ]; then echo "ok   emitted all=$n_all select=$n_sel"; else echo "FAIL emitted all=$n_all select=$n_sel"; exit 1; fi
