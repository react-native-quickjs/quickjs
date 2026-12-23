// Functions whose string constants differ only after a NUL character, or only far into a long string, are different functions.
const out = typeof print === "function" ? print : console.log;
function f() { return 'a\0b'.length; }
function g() { return 'a'.length; }
function p() { return 'a\0c'; }
function q() { return 'a\0d'; }
function l1() { return 'the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; first'; }
function l2() { return 'the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; the quick brown fox jumps over the lazy dog; other'; }
function k1(o) { return o['x\0y']; }
function k2(o) { return o['x\0z']; }
const o = { 'x\0y': 1, 'x\0z': 2 };
out(g(), f(), p() === 'a\0c', q() === 'a\0d', l1().slice(-5), l2().slice(-5), k1(o), k2(o));
