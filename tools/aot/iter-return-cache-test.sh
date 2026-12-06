#!/bin/bash
#
# iter-return-cache-test.sh -- a for-of over an Array that exits early calls `return` on the iterator chain, however the property got there.
#
# The engine keeps the answer to "does the Array Iterator prototype chain have a `return`" while the prototype epoch has not moved.
# A `return` added after the answer was kept must be called by the next early exit, and not called after it is deleted.
#
#   tools/aot/iter-return-cache-test.sh <bind-dir> [workdir]     (bind-dir holds qjsc, plain.o, run.c and the library objects)
B=$1
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${2:-$ROOT/.local/scratch/iter-return-cache-test}
mkdir -p "$W"
cat > "$W/p.js" <<'JS'
function run(n) { var s = 0, i, x; for (i = 0; i < n; i++) { for (x of [1, 2, 3]) { s += x; if (x === 2) break; } } return s; }
var out = [run(50)], calls = 0;
var IterProto = Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]()));
IterProto.return = function () { calls++; return {}; };
out.push(run(50), calls);
delete IterProto.return;
out.push(run(50), calls);
print(out.join(","));
JS
"$B/qjsc" --aot-input "$W/p.js" "$W/p.bc" > /dev/null || exit 2
clang -O2 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w "$B/run.c" "$B/plain.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread -o "$W/run-plain" || exit 2
got=$("$W/run-plain" "$W/p.bc" 2>&1)
if [ "$got" = "150,150,50,150,50" ]; then echo "ok   iter return cache: $got"; else echo "FAIL iter return cache: $got"; exit 1; fi
