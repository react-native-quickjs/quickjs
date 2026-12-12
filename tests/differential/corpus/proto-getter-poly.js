// A prototype getter read on receivers of many shapes: the getter runs for each, and a redefined getter, an own property that
// shadows it, a getter that throws and a getter that edits the prototype are all seen at once.
class A {
  constructor(k) { this.k = k; }
  get isTwo() { return this.k === 2; }
  get tag() { return "t" + this.k; }
}
function make(i) {
  const o = new A(i % 12);
  // a different shape per kind, as Air's Arg objects have
  for (let j = 0; j < i % 12; j++) o["f" + j] = j;
  return o;
}
function readTwo(o) { return o.isTwo; }
function readTag(o) { return o.tag; }

const objs = [];
for (let i = 0; i < 120; i++) objs.push(make(i));
let n = 0, s = "";
for (let r = 0; r < 200; r++)
  for (const o of objs) { if (readTwo(o)) n++; if (r === 0) s += readTag(o); }
const out = [n, s.length];

Object.defineProperty(A.prototype, "isTwo", { get() { return this.k === 3; }, configurable: true });
n = 0;
for (const o of objs) if (readTwo(o)) n++;
out.push(n);

const own = make(5);
Object.defineProperty(own, "tag", { value: "own" });
out.push(readTag(own), readTag(objs[5]));

Object.defineProperty(A.prototype, "tag", { get() { if (this.k === 7) throw new Error("k7"); return "u" + this.k; }, configurable: true });
try { for (const o of objs) readTag(o); } catch (e) { out.push(e.message); }

Object.defineProperty(A.prototype, "tag", {
  get() { if (this.k === 4) Object.defineProperty(A.prototype, "tag", { value: "data" }); return "v" + this.k; }, configurable: true });
const seen = [];
for (const o of objs.slice(0, 14)) seen.push(readTag(o));
out.push(seen.join(","));
console.log(out.join("|"));
