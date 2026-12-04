// Node reference runner for diff-vm.sh: runs a gen-vm.mjs program with `print`, and with __apNode, which matches each
// implementation-approximated math result against the value QuickJS printed for it (the `@ap` lines of AP_FILE, in
// order). Within 4 ulp the QuickJS value is used, so the outputs stay equal; otherwise node's own value is. The spec
// lets these functions approximate, and C libraries differ by a few ulp (glibc's cbrt by up to ~3).
//   node tools/fuzz/node-ap.js PROGRAM.js QUICKJS-OUTPUT
const fs = require('fs');
const vm = require('vm');
const ref = fs.readFileSync(process.argv[3], 'utf8').split('\n').filter(l => l.startsWith('@ap ')).map(l => {
  const t = l.slice(4);
  return t === '-0' ? -0 : Number(t);
});
let next = 0;
const f64 = new Float64Array(1), i64 = new BigInt64Array(f64.buffer);
function bits(x) { f64[0] = x; return i64[0]; }
function withinUlps(a, b) {
  if (Object.is(a, b) || (Number.isNaN(a) && Number.isNaN(b))) return true;
  if (!Number.isFinite(a) || !Number.isFinite(b) || Math.sign(a) !== Math.sign(b) || a === 0 || b === 0) return false;
  const d = bits(a) - bits(b);
  return d >= -4n && d <= 4n;
}
globalThis.print = console.log;
globalThis.__apNode = function (x) {
  const q = next < ref.length ? ref[next] : undefined;
  next++;
  const v = q !== undefined && withinUlps(x, q) ? q : x;
  print('@ap ' + globalThis.show(v));
  return v;
};
vm.runInThisContext(fs.readFileSync(process.argv[2], 'utf8'), { filename: process.argv[2] });
