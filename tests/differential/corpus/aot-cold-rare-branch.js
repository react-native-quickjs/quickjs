// Branches that run in about 1 of 2500 calls. A compiled body leaves such a block at its start, the
// interpreter runs it, and the body goes on after it (or the call returns from it). The results must
// match a run that executes every branch in place.
function P(x, y) { this.x = x; this.y = y; }
function step(o, n, mode) {
  var s = 0;
  for (var i = 0; i < n; i++) s += o.x * i + o.y;
  if (mode === 1) {
    o.x = o.x + 0.5;
    s += String(o.y).length;
  }
  var t = 0;
  for (var j = 0; j < n; j++) t += o.x + o.y * j;
  return s + t;
}
var acc = 0;
for (var r = 0; r < 5000; r++) acc += step(new P(r & 7, 3), 20, r % 2500 == 7 ? 1 : 0);
print(acc);
var o = new P(2, 3);
print(step(o, 20, 1), o.x, o.y);

function Tok(id) { this.tokenId = id; }
function inner(q, k) {
  var s = 0;
  if (k % 2500 == 3) s += 100;
  for (var i = 0; i < 8; i++) s += q.x + i;
  if (k % 2500 == 7) {
    return new Tok(s + 1000);
  }
  return new Tok(s);
}
function scan(q, k) { q.prev = inner(q, k); return q.prev.tokenId; }
var q = { x: 1, prev: null }, acc2 = 0;
for (var r2 = 0; r2 < 5000; r2++) acc2 += scan(q, r2);
print(acc2, scan(q, 7), scan(q, 3), scan(q, 8));
