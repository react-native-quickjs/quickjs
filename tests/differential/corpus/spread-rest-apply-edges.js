var out = [], log = [];
function f() { return Array.prototype.slice.call(arguments).join("/"); }
function r(a, ...rest) { return a + ":" + rest.length + ":" + rest.join("/"); }
function t(x) { try { out.push(String(x())); } catch (e) { out.push(e.constructor.name); } }
var a3 = [1, 2, 3], hole = [1, , 3], big = []; for (var i = 0; i < 40; i++) big.push(i);
t(() => f(0, ...a3)); t(() => f(...a3, 9, ...a3)); t(() => f(...[]));
t(() => f(...hole)); t(() => r(1, ...hole)); t(() => f(...big)); t(() => f.apply(null, big)); t(() => f.apply(null, a3));
t(() => f.apply(null, hole)); t(() => f.apply(null, {length: 2, 0: "x", 1: "y"})); t(() => f.apply(null)); t(() => f.apply(null, 5));
t(() => Reflect.apply(f, null, a3)); t(() => new (function (a, b) { this.s = a + b; }).apply === 0);
t(() => Math.max(...a3, ...big)); t(() => [...a3, ...hole, ...a3].length); t(() => [...hole].hasOwnProperty(1));
t(() => f(..."abc")); t(() => f(...new Set([1, 2]))); t(() => f(...{}));
class MyArr extends Array {}; var ma = MyArr.from([7, 8]);
t(() => f(...ma)); t(() => f(...Object.assign([1, 2], {x: 1})));
var own = [1, 2]; own[Symbol.iterator] = function* () { yield "own"; }; t(() => f(...own));
var tmp = [1, 2, 3]; t(() => f(...tmp, (tmp.length = 1, 5)));
var self = [1, 2]; t(() => f(...self, ...self));
function sp(...xs) { return f(...xs); } for (var i = 0; i < 100; i++) sp(1, 2, 3); t(() => sp(4, 5));
function rest0(...z) { return z.length; } t(() => rest0()); t(() => rest0(...a3));
var oit = Array.prototype[Symbol.iterator];
Array.prototype[Symbol.iterator] = function* () { yield "patched"; };
t(() => f(...a3)); t(() => [...a3].join()); t(() => sp(1, 2));
Array.prototype[Symbol.iterator] = oit; t(() => f(...a3));
var AIP = Object.getPrototypeOf([][Symbol.iterator]()), on = AIP.next;
AIP.next = function () { return {done: true}; }; t(() => f(...a3)); t(() => [...a3].length);
AIP.next = on; t(() => f(...a3));
Object.defineProperty(Array.prototype, 0, {get() { return "proto0"; }, configurable: true});
t(() => f(...hole, ...[,])); delete Array.prototype[0];
var al = [1, 2, 3]; Object.defineProperty(al, "length", {writable: false}); t(() => f(...al)); t(() => f.apply(null, al));
function ar() { return f.apply(null, arguments); } t(() => ar(1, 2, 3));
function ar2(a) { a = 9; return f.apply(null, arguments); } t(() => ar2(1, 2));
var ex = [1, 2]; ex.length = 5; t(() => f(...ex)); t(() => f.apply(null, ex));
(typeof print === "function" ? print : console.log)(out.join("|"));
