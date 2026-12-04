/*
 * Differential corpus: getters that return one own field, read through the trivial-getter fast path.
 */
class I { constructor() { this._opcode = 3; } get opcode() { return this._opcode; } get isTmp() { return this._opcode == 3; } }
var o = new I(), s = 0; for (var i = 0; i < 100; i++) s += o.opcode; print(s);
