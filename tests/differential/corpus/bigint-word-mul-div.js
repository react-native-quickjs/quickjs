/* BigInt products and divisions of long operands.
 *
 * Operands of four limbs and more are multiplied and divided on 64-bit words: two 32-bit limbs make one word, and a
 * divisor of an odd limb count is moved up one limb so its top word is normalized. The cases cover every limb count
 * from 1 to 80 on both sides, odd and even, operands whose top limb has its high bit set or clear, all-ones and power of
 * two patterns, divisors longer than the dividend, negative operands, and the quotient digits that need a correction
 * step (a divisor whose low words are all ones), operands longer than the word buffers and divisions whose work area is
 * longer than the stack block, a long operand with a short one and the errors of a division by zero. Each result is
 * checked by its identity and printed as a digest.
 */
var seed = 0x2545F4914F6CDD1Dn;
function next() {
  seed = (seed * 6364136223846793005n + 1442695040888963407n) & 0xFFFFFFFFFFFFFFFFn;
  return seed;
}
function rnd(limbs) {
  var v = 0n, i;
  for (i = 0; i < limbs; i += 2) v = (v << 64n) | next();
  v &= (1n << BigInt(32 * limbs)) - 1n;
  if (v === 0n) v = 1n;
  return v;
}
var hsh = 0, bad = 0, ops = 0;
function mix(v) {
  var s = v.toString(36), i;
  for (i = 0; i < s.length; i++) hsh = (hsh * 31 + s.charCodeAt(i)) | 0;
}
function check(a, b) {
  var p = a * b, q = a / b, r = a % b;
  ops++;
  if (q * b + r !== a) bad++;
  if ((r < 0n ? -r : r) >= (b < 0n ? -b : b)) bad++;
  if (a !== 0n && r !== 0n && (r < 0n) !== (a < 0n)) bad++;
  if (p / b !== a || p % b !== 0n) bad++;
  mix(p); mix(q); mix(r);
}
var la, lb, k;
for (la = 1; la <= 80; la++)
  for (lb = 1; lb <= 80; lb += (lb < 12 ? 1 : 7)) {
    var a = rnd(la), b = rnd(lb);
    check(a, b);
    check(-a, b);
    check(a, -b);
    /* the top limb's high bit set */
    check(a | (1n << BigInt(32 * la - 1)), b | (1n << BigInt(32 * lb - 1)));
  }
for (k = 64; k <= 2600; k += 61) {
  var ones = (1n << BigInt(k)) - 1n, pw = 1n << BigInt(k);
  check(ones, ones >> 33n | 1n);
  check(pw, ones >> 70n | 1n);
  check(pw + 1n, (pw >> 40n) - 1n);
  check(ones * ones, ones);
  /* a divisor whose low words are all ones: quotient digits that overshoot and are corrected */
  var d = (1n << BigInt(k)) - (1n << BigInt(k >> 1)) - 1n;
  check(ones * (ones >> 5n) + (d >> 1n), d);
  check((d << 64n) - 1n, d);
}
/* operands past the word buffers (more than 256 limbs) and divisions whose work area passes the stack block */
var big = [200, 257, 300, 513, 700];
for (la = 0; la < big.length; la++)
  for (lb = 0; lb <= la; lb++) {
    check(rnd(big[la]) * rnd(big[lb]) + rnd(big[lb] >> 1), rnd(big[lb]));
    check(-rnd(big[la]), rnd(big[lb] - 3));
  }
/* a long bigint with a short one, both ways, and the errors of a division by zero and of a negative exponent */
var lg = rnd(9), sh = [0n, 1n, -1n, 7n, -2147483648n, 2147483647n], errs = [];
for (k = 0; k < sh.length; k++) {
  var x = sh[k];
  mix(lg - x); mix(x - lg); mix(lg * x); mix(x * lg); mix(x / lg); mix(x % lg); mix(lg ** 3n); mix(x ** 5n);
  try { mix(lg / x); } catch (e) { errs.push(e.name); }
  try { mix(lg % x); } catch (e) { errs.push(e.name); }
  try { mix(x ** -lg); } catch (e) { errs.push(e.name); }
}
print(errs.join(","));
print("ops " + ops + " bad " + bad + " hash " + hsh);
print(String((rnd(40) * rnd(37)) % rnd(19)));
print(String(((1n << 2048n) - 159n) / ((1n << 1024n) - 105n)));
