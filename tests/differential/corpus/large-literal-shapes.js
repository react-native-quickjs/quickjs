// A literal or a constructor-less object with thousands of properties: defining each property must extend the object's shape in place.
var src = "({";
for (var i = 0; i < 20000; i++) src += "k" + i + ":{name:'n" + i + "',type:'t',latitude:" + i + ".5,longitude:2},";
src += "})";
var o = eval(src);
var o2 = {};
for (var i = 0; i < 20000; i++) Object.defineProperty(o2, "p" + i, { value: i, enumerable: true });
var src2 = "var q = {};";
for (var i = 0; i < 5000; i++) src2 += "q.a" + i + " = " + i + ";";
eval(src2);
class P { #v = 1; static fill(x) { for (var i = 0; i < 100; i++) x["f" + i] = i; return x; } get v() { return this.#v; } }
var pr = typeof print === "function" ? print : console.log;
pr(Object.keys(o).length, o.k19999.latitude, Object.keys(o2).length, o2.p123, Object.keys(q).length, q.a4999, Object.keys(P.fill(new P())).length, new P().v);
