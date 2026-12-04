/*
 * Differential corpus: object literals made by one function and still alive when
 * the runtime is torn down.
 *
 * A literal is made from its function's template, as a young cell when the
 * nursery takes it. The collection at teardown finds the two literals garbage
 * together with the global object that holds them, and frees them without
 * releasing what they point to: a young cell has to go back to its chunk there,
 * not to the arena, also in a build that allocates every block on its own
 * (AddressSanitizer). The output only shows the literals were read; the
 * regression this file is for is a crash after the last line.
 */
function lit() { return { t: 1 }; }
var a = lit(), b = lit();
var calls = [];
function mapFn(value) { calls.push({ args: arguments, thisArg: this }); return value * 2; }
var result = Array.from({ '0': 41, '1': 42, '2': 43, length: 3 }, mapFn);
print(a.t + b.t, result.join(), calls.length);
