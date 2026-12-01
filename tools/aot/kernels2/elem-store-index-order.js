// An element store's index is read before its right-hand side runs: `x[i] = f(x[++i])` stores at the old i, and the value is the
// new i's element (navierstokes lin_solve's in-place relaxation, closure-held sizes and holey arrays of doubles). Also a plain shift.
const out = typeof print === "function" ? print : console.log;
function Field(w, h) {
  var width = w, height = h, rowSize = w + 2, iterations = 4;
  var size = (w + 2) * (h + 2);
  function lin_solve(x, x0, a, c) {
    var invC = 1 / c;
    for (var k = 0; k < iterations; k++) {
      for (var j = 1; j <= height; j++) {
        var lastRow = (j - 1) * rowSize;
        var currentRow = j * rowSize;
        var nextRow = (j + 1) * rowSize;
        var lastX = x[currentRow];
        ++currentRow;
        for (var i = 1; i <= width; i++)
          lastX = x[currentRow] = (x0[currentRow] + a * (lastX + x[++currentRow] + x[++lastRow] + x[++nextRow])) * invC;
      }
    }
  }
  this.run = function (seed) {
    var x = new Array(size), x0 = new Array(size);
    for (var q = 0; q < size; q++) { x[q] = 0; x0[q] = ((q * seed) % 13) * 0.5; }
    lin_solve(x, x0, 1, 4);
    var s = 0;
    for (var q = 0; q < size; q++) s += x[q] * (q % 7 + 1);
    return s;
  };
}
function shift(x, n) {
  let i = 0;
  while (i < n - 1) x[i] = x[++i] + 1;
  return x;
}
let sum = 0;
const f = new Field(16, 16);
for (let r = 0; r < 300; r++) {
  sum += f.run(r % 5 + 1);
  const y = [];
  for (let k = 0; k < 16; k++) y.push(k);
  shift(y, 16);
  sum += y[0] * 1000 + y[14];
}
out(sum.toFixed(6));
