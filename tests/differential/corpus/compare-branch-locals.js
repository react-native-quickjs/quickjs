// Compare-and-branch on two locals or a register and a local: ints, doubles, strings, coercion through valueOf, and a throwing valueOf.
function run(a, b) {
  var x = a, y = b, out = [];
  if (x < y) out.push("lt");
  if (x <= y) out.push("le");
  if (x > y) out.push("gt");
  if (x >= y) out.push("ge");
  if (x === y) out.push("seq");
  if (x != y) out.push("ne");
  if (x + 0 < y) out.push("r<l");
  return out.join(" ");
}
var obj = { valueOf() { return 5; } }, bad = { valueOf() { throw new RangeError("v"); } };
var cases = [[1, 2], [2, 1], [2, 2], [1.5, 2], [2, 1.5], ["a", "b"], ["10", 9], [obj, 4], [4, obj], [NaN, 1], [1, NaN], [null, 0], [undefined, 0], [2147483647, -2147483648], [Symbol.iterator, Symbol.iterator]];
var out = [];
for (var rep = 0; rep < 3; rep++)
  for (var c of cases) { try { out.push(run(c[0], c[1])); } catch (e) { out.push(e.constructor.name); } }
try { run(bad, 1); } catch (e) { out.push(e.message); }
try { run(1, bad); } catch (e) { out.push(e.message); }
print(out.join("|"));
