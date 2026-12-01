// A compiled callee stores objects into an array literal that its compiled caller made. The literal is an old-generation array
// and the store counts its elements; the objects the array still holds when it dies are freed with it (no leak at teardown).
const out = typeof print === "function" ? print : console.log;
function link(b, arr, i) { arr[i] = b; return 1; }
function caller(n) {
  var arr = [null, null, null, null], s = 0, i;
  for (i = 0; i < n; i++) s += link({ v: i }, arr, i & 3);
  return s + arr[1].v;
}
var acc = 0, r;
for (r = 0; r < 300; r++) acc += caller(100);
out(acc);
