var out = typeof print === 'function' ? print : console.log;
var vals = [0, -0, 1.5, -1.5, 2147483647, 2147483648, -2147483649, 4294967295, 4294967296.7, -4294967297.2, 1e15+0.5, -1e15, 9007199254740993, 2**62, -(2**62), 2**63, -(2**63), 1e300, NaN, Infinity, -Infinity, 0x7ed55d16 + 123456789*4096, 3.99, -3.99];
var r = [];
for (var a of vals) for (var b of [0xffff_ffff, 5, -1, 31, 33, 0.5, 2**32+3]) r.push(a & b, a | b, a ^ b, a << (b|0), a >> (b|0), a >>> (b|0), b << a, b >>> a);
out(r.join(','));
