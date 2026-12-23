#!/bin/bash
#
# region-accessor-memo-test.sh -- a compiled region that remembers a field of `this` and reads an accessor that stores that field.
#
# A field the region itself never stores is read once and remembered. An accessor the engine runs in between can store it, or change the shape
# of the object, so the next read is made again.
#
#   tools/aot/region-accessor-memo-test.sh <qjsaot> <bind-dir> [workdir]
set -u
gen=$1; B=$2
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
S=$ROOT/engine/quickjs-ng
W=${3:-$ROOT/.local/scratch/region-accessor-memo-test}
mkdir -p "$W"
L="$B/libregexp.o $B/libunicode.o $B/dtoa.o -lm -lpthread"
CF="-O1 -std=gnu11 -D_GNU_SOURCE -DJS_ENABLE_DEBUGGER=0 -DQJS_REGVM=1 -I$S -w"
# the run prints globalThis.result as text
sed -e 's/JS_ToInt32(ctx, &r, v);/{ const char *t_ = JS_ToCString(ctx, v); if (t_) puts(t_); JS_FreeCString(ctx, t_); r = 0; }/' "$B/run.c" > "$W/run.c"
grep -q puts "$W/run.c" || exit 2
cat > "$W/t.js" <<'E'
var TRAIN = false;
const out = [];
let h = 0; const mix = (v) => { const s = String(v); for (let k = 0; k < s.length; k++) h = (h * 31 + s.charCodeAt(k)) | 0; };
var side = false;
const { Parser, Sub } = (function () {
  var Scope = function Scope(flags) { this.flags = flags; this.var = []; this.lexical = []; this.functions = []; };
  var Parser = function Parser(options, input) { this.options = options; this.input = input; this.inModule = false; this.scopeStack = []; this.undefinedExports = {}; this.count = 0; this.enterScope(1); };
  var acc = { treat: { configurable: true } };
  var pp = Parser.prototype;
  // an accessor that runs code; with `side` it gives the parser another stack of scopes, which the function that reads it only reads
  acc.treat.get = function () { if (side) { this.scopeStack = [new Scope(5), new Scope(9)]; this.count++; } return this.treatIn(this.currentScope()); };
  Object.defineProperties(Parser.prototype, acc);
  pp.enterScope = function (flags) { this.scopeStack.push(new Scope(flags)); };
  pp.exitScope = function () { this.scopeStack.pop(); };
  pp.treatIn = function (scope) { return (scope.flags & 2) || !this.inModule && (scope.flags & 1); };
  pp.currentScope = function () { return this.scopeStack[this.scopeStack.length - 1]; };
  pp.declareName = function (name, type, pos) {
    var redeclared = false;
    if (type === 2) {
      var scope = this.currentScope();
      redeclared = scope.lexical.indexOf(name) > -1 || scope.functions.indexOf(name) > -1 || scope.var.indexOf(name) > -1;
      scope.lexical.push(name);
    } else if (type === 3) {
      var scope$2 = this.currentScope();
      if (this.treat) { redeclared = true; }
      else { redeclared = false; }
      this.currentScope().functions.push(name);
    } else {
      for (var i = this.scopeStack.length - 1; i >= 0; --i) {
        var scope$3 = this.scopeStack[i];
        if (scope$3.lexical.indexOf(name) > -1 || !this.treatIn(scope$3) && scope$3.functions.indexOf(name) > -1) { redeclared = true; break; }
        scope$3.var.push(name);
        if (scope$3.flags & 1) { break; }
      }
    }
    if (redeclared) { this.count++; }
  };
  class Sub extends Parser { constructor(o, i) { super(o, i); this.extra = 1; } }
  return { Parser, Sub };
})();
const N = ['a', 'b', 'c', 'dd', 'e', 'fgh'];
const show = (p) => p.count + ':' + p.scopeStack.map((s) => s.flags + '/' + s.var + '/' + s.lexical + '/' + s.functions).join('|');
function one(i) {
  const p = i % 3 ? new Parser(N, 'x') : new Sub(N, 'y');
  for (let k = 0; k < 14; k++) { if (k === 4) p.enterScope(0); if (k === 10) p.exitScope(); p.declareName(N[(i + k * 5) % 6], 1 + (i + k) % 3, k); }
  return show(p);
}
for (let i = 0; i < 2500; i++) [i].forEach((v) => mix(one(v)));
out.push(h);
if (!TRAIN) { side = true; for (let i = 0; i < 24; i++) out.push(one(i)); }
globalThis.result = out.join('\n');
E
"$B/qjsc" --aot-input "$W/t.js" "$W/t.bc" > /dev/null || exit 2
sed 's/^var TRAIN = false;$/var TRAIN = true; /' "$W/t.js" > "$W/train.js"
"$B/qjsc" --aot-input "$W/train.js" "$W/train.bc" > /dev/null || exit 2
QJS_AOT_PROFILE_OUT="$W/t.qjsprof" "$B/run-prof" "$W/train.bc" > /dev/null || exit 2
"$gen" --report "$W/t.report" --out "$W/t.c" --layout-header "$W/t-l.h" --profile "$W/t.qjsprof" --min-calls 100 --min-loop-iters 100 "$W/t.bc" > "$W/gen.log" 2>&1 || { echo "FAIL generator"; tail -3 "$W/gen.log"; exit 1; }
clang $CF "$W/run.c" "$B/plain.o" $L -o "$W/run-plain" || exit 2
"$W/run-plain" "$W/t.bc" > "$W/plain.txt" 2>&1
[ "$(wc -l < "$W/plain.txt")" -ge 25 ] || { echo "FAIL region accessor memo: plain"; tail -3 "$W/plain.txt"; exit 1; }
grep -q 'rgmfg_[0-9]* != rggen_' "$W/t.c" && grep -q 'r_ = JS_GetProperty(ctx' "$W/t.c" || { echo "FAIL region accessor memo: no region with a remembered field and an accessor"; exit 1; }
clang $CF -I"$W" -DQJS_AOT=1 -ffp-contract=off -c "$W/t.c" -o "$W/t.o" && clang $CF -DQJS_AOT=1 "$W/run.c" "$B/eng.o" "$W/t.o" $L -o "$W/run-aot" || exit 2
QJS_AOT_STATS=1 "$W/run-aot" "$W/t.bc" > "$W/aot.txt" 2> "$W/stats.txt"
[ "$(sed -n 's/^aot: .* enter=\([0-9]*\) .*/\1/p' "$W/stats.txt")" -ge 3000 ] || { echo "FAIL region accessor memo: compiled code did not run"; exit 1; }
cmp -s "$W/plain.txt" "$W/aot.txt" || { echo "FAIL region accessor memo"; diff "$W/plain.txt" "$W/aot.txt" | head; exit 1; }
echo "ok   region accessor memo: $(wc -l < "$W/plain.txt") lines"
