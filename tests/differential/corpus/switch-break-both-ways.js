// An `if (x) break` that ends a switch: both ways out of the test lead to the
// same place. The values that change places on the way there are moved once.
var log = [];
var again, $f, n = 0;
function r() { n++; return n % 2 === 0; }
function f(kind, rounds) {
  var i9, i4 = rounds, k = 0;
  $f = kind;
  try {
    do {
      switch ($f) {
        case 0: try { try { for (i9 of [1, 2]) { k += i9; } } finally { k++; } } catch { k = -1; } break;
        default: if (r()) break;
      }
      $f = $f ? 0 : 1;
    } while (--i4);
  } finally { k += 100; }
  return [kind, rounds, i9, k].join(' ');
}
for (var a = 0; a < 2; a++) for (var b = 1; b < 5; b++) log.push(f(a, b));
print(log.join('\n'));
print(n);
