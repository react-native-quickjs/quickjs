// A frameless body that hands its first call to the interpreter at entry (the gate, the first run's fact check) drops its
// activation record first: the error stack lists each function once, as in the interpreter.
class A { constructor(v) { this.v = v; } m(x) { return this.bad(x); } get g() { if (this.v > 2) throw new Error('getter'); return this.v; } }
class B extends A { m(x) { return super.m(x) + arguments.length; } get g() { return super.g + 1; } }
function viaArgs() { return arguments[0].f(); }
function outer(o, i) { var s = 0; try { s += o.m(i); } catch (e) { s += e.message.length; } try { s += o.g; } catch (e) { s += e.stack.split('\n').length; } return s; }
var t = 0, b = new B(1), b3 = new B(5);
A.prototype.bad = function (x) { return x; };
for (var i = 0; i < 1500; i++) { t += outer(b, i) + outer(b3, i); try { viaArgs({ f: function () { return null.x; } }); } catch (e) { t += e.stack.length; } }
delete A.prototype.bad;
function stk(f) { try { f(); } catch (e) { return e.stack; } }
print(t);
print(stk(function () { return b.m(1); }));
print(stk(function () { return b3.g; }));
print(stk(function () { return viaArgs({ f: function () { return null.x; } }); }));
print(stk(function () { return [1].map(function () { return b.m(2); }); }));
