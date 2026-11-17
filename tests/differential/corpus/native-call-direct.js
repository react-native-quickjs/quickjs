var out = [];
function t(f) { try { out.push(String(f())); } catch (e) { out.push(e.constructor.name); } }
var m = new Map([[1, "a"], ["k", "b"], [NaN, "n"], [-0, "z"]]);
var o = {};
m.set(o, "obj");
for (var i = 0; i < 200; i++) { m.get(1); m.has("k"); }
t(() => [m.get(1), m.get("k"), m.get(NaN), m.get(0), m.get(o), m.get(), m.has(), m.has(undefined)].join());
m.set(undefined, "u"); t(() => m.get() + "," + m.has());
t(() => m.get(1, 2, 3, 4, 5));
// Map methods called on the wrong receiver
t(() => Map.prototype.get.call({}, 1));
t(() => Map.prototype.get.call(new Set(), 1));
t(() => Map.prototype.has.call(new WeakMap(), 1));
t(() => Map.prototype.get.call(undefined, 1));
t(() => { var g = m.get; return g(1); });
t(() => { var x = { get: m.get }; return x.get(1); });
// a subclass and an overridden method
class MM extends Map { get(k) { return "over:" + super.get(k); } }
var mm = new MM([[1, 2]]); for (var i = 0; i < 100; i++) mm.get(1); t(() => mm.get(1));
var m2 = new Map([[1, 2]]); m2.get = function (k) { return "own"; }; t(() => m2.get(1));
// natives with fewer and more arguments than declared
t(() => "abc".slice());
t(() => "abcdef".slice(2));
t(() => "abcdef".substring(1, 3, 9, 9));
t(() => [1, 2, 3].slice(1, 2, 3));
t(() => [3, 1, 2].sort().join());
t(() => Math.max(1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
t(() => Math.max());
t(() => Object.keys({ a: 1, b: 2 }, 5).join());
t(() => [1, 2].concat([3], 4, [5, [6]]).length);
t(() => "x".padStart(3, "ab", "ignored"));
t(() => parseInt("12px", 10, 99));
t(() => String.fromCharCode(65, 66, 67));
t(() => JSON.stringify({ a: [1, { b: 2 }] }, null, 1));
// a native that calls back into JS runs with its own frame
t(() => [1, 2, 3].map(function (x) { return x * 2; }).join());
t(() => [1, 2, 3].reduce(function (a, b) { return a + b; }));
t(() => "a-b".replace("-", function () { return "+"; }));
// errors thrown from natives
t(() => null.x);
t(() => new Array(-1));
t(() => "abc".repeat(-1));
t(() => { try { JSON.parse("{"); } catch (e) { return e.name; } });
// natives reached through a stack-depth sensitive recursion
function rec(n) { return n === 0 ? "ok" : [n].map(function (x) { return rec(x - 1); })[0]; }
t(() => rec(200));
t(() => { try { (function f() { return Map.prototype.get.call(new Map(), f()); })(); } catch (e) { return e.constructor.name; } });
var pr = typeof print === "function" ? print : console.log;
pr(out.join("|"));
