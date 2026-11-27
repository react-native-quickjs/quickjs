// A hot loop reading a field of each of five locals: slots 0..3 are the fixed-slot reads, the fifth local uses the generic slot form; one local changes shape mid-run so the cached position misses.
const out = typeof print === "function" ? print : console.log;
function run(n) {
  let a = { x: 1, y: 2 };
  const b = { x: 3, y: 4 };
  const c = { x: 5, y: 6 };
  const d = { x: 7, y: 8 };
  const e = { x: 9, y: 10, z: 11 };
  let s = 0;
  for (let i = 0; i < n; i++) {
    if (i === (n >> 1)) a = { w: 0, x: 100, y: 200 };
    s += a.x + b.y + c.x + d.y + e.z;
  }
  return s;
}
let s = 0;
for (let k = 0; k < 1000; k++) s += run(1000);
out(s);
