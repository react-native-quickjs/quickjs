#!/bin/bash
#
# frameless-call-position-test.sh -- a frameless caller's frame in an error stack names its call, not its entry.
#
# A body with no frame of its own publishes the position of a call it makes in its activation record before the call. A call the generated
# body makes through the engine (the callee is not one of the profiled candidates) did not store it, so an error thrown there showed the caller
# at the start of its function. The position is stored on that call as on the others.
#
#   tools/aot/frameless-call-position-test.sh <qjsaot> <bind-dir> [workdir]
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/frameless-call-position-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
cat > "$W/p.js" <<'JS'
function viaArgs() { return arguments[0].f(); }
function col(st) { var m = /viaArgs \(.*?:(\d+):(\d+)\)/.exec(st); return m ? m[1] + ':' + m[2] : 'none'; }
function stk(f) { try { f(); } catch (e) { return e.stack; } return ''; }
var log = [];
for (var i = 0; i < 1500; i++) {
  try { viaArgs({ f: function () { return null.x; } }); } catch (e) { if (i == 0 || i == 1499) log.push(col(e.stack)); }
}
log.push(col(stk(function () { return viaArgs({ f: function () { return null.x; } }); })));
globalThis.result = (log[0] !== 'none' && log[0] === log[1] && log[1] === log[2]) ? 1501 : 0;
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/p.qjsprof" "$B/run-prof" "$W/p.bc" > /dev/null || exit 2
rm -rf "$W/split"; mkdir -p "$W/split"
"$gen" --split "$W/split" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --hot-cover 0.99 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# the unit that runs is the same one in a single file
"$gen" --out "$W/u.c" --layout-header "$W/u-l.h" --profile "$W/p.qjsprof" \
  --hot-cover 0.99 "$W/p.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; exit 1; }
# The call through the engine in a frameless body is preceded by the store of the call's position.
nb=$(cat "$W"/split/f_*.c | grep -c 'JSValue _o = JS_Call(ctx, ')
np=$(cat "$W"/split/f_*.c | grep -B3 'JSValue _o = JS_Call(ctx, ' | grep -c 'rec_->pc = ')
if [ "$nb" -eq 0 ] || [ "$nb" -ne "$np" ]; then echo "FAIL frameless caller position: $np of $nb engine calls store the position"; exit 1; fi
clang $CF $B/run.c $B/plain.o $L -o "$W/run-plain" || exit 2
clang $CF -O0 -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/u.c" -o "$W/u.o" &&
  clang $CF -DQJS_AOT=1 $B/run.c $B/eng.o "$W/u.o" $L -o "$W/run-aot" || exit 2
"$W/run-plain" "$W/p.bc" > "$W/plain.txt" 2>&1
"$W/run-aot" "$W/p.bc" > "$W/aot.txt" 2>&1
(cat "$W/p.js"; echo 'console.log(globalThis.result);') | node > "$W/node.txt"
if [ "$(head -1 "$W/plain.txt")" = "$(cat "$W/node.txt")" ] && [ "$(head -1 "$W/aot.txt")" = "$(cat "$W/node.txt")" ]; then
  echo "ok   frameless caller position: $(cat "$W/node.txt")"
else
  echo "FAIL frameless caller position"; head -3 "$W/plain.txt" "$W/aot.txt" "$W/node.txt"
  exit 1
fi
