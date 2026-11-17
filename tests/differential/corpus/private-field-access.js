// Private field reads, writes and definitions in a hot loop and on the error paths (missing field, non-object receiver, duplicate definition through a returned receiver).
class Base { constructor(o) { return o; } }
class Stamp extends Base { #id = 7; static has(o) { return #id in o; } id() { return this.#id; } set(v) { this.#id = v; return this; } static read(o) { return o.#id; } static write(o, v) { o.#id = v; } }
class Vec { #x; #y; constructor(x, y) { this.#x = x; this.#y = y; } add(o) { return new Vec(this.#x + o.#x, this.#y + o.#y); } get len2() { return this.#x * this.#x + this.#y * this.#y; } }
function tryit(f) { try { return String(f()); } catch (e) { return e.constructor.name; } }
var out = [], v = new Vec(1, 2);
for (var i = 0; i < 200; i++) v = v.add(new Vec(1, 1));
out.push(v.len2);
var s = new Stamp({});
var id = Function.prototype.call.bind(Stamp.prototype.id), setv = Function.prototype.call.bind(Stamp.prototype.set);
out.push(id(s), id(setv(s, 9)), Stamp.has(s), Stamp.has({}), tryit(() => Stamp.read({})), tryit(() => Stamp.write({}, 1)), tryit(() => Stamp.read(1)), tryit(() => Stamp.write(null, 1)));
var shared = {};
new Stamp(shared);
out.push(tryit(() => new Stamp(shared)), Stamp.read(shared));
for (var i = 0; i < 50; i++) { var t = new Stamp({}); setv(t, i); if (id(t) !== i) out.push("bad"); }
print(out.join(","));
