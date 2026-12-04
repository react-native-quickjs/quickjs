// Spread does not close an iterator whose next() throws: the error propagates
// as it is. Closing happens only when the consumer stops early (break, a throw
// in the loop body, a destructuring pattern that takes fewer elements).
function make(throwAt) {
  var log = [];
  var iterable = {
    [Symbol.iterator]() {
      var k = 0;
      return {
        next() {
          k++;
          if (k === throwAt) throw new TypeError('next ' + k);
          return { value: k, done: k > 4 };
        },
        return() { log.push('closed'); return {}; },
      };
    },
  };
  return { iterable: iterable, log: log };
}
function attempt(label, throwAt, use) {
  var it = make(throwAt), got;
  try { got = use(it.iterable); } catch (e) { got = e.constructor.name; }
  print(label + ': ' + JSON.stringify(got) + ' log=' + JSON.stringify(it.log));
}
attempt('array spread, next throws', 3, function (x) { return [0, ...x]; });
attempt('call spread, next throws', 2, function (x) { return Math.max(...x); });
attempt('array spread, completes', 9, function (x) { return [...x]; });
attempt('for-of, next throws', 3, function (x) { for (var v of x) {} return 'done'; });
attempt('for-of, break', 9, function (x) { for (var v of x) { if (v === 2) break; } return 'done'; });
attempt('for-of, body throws', 9, function (x) { for (var v of x) { throw new RangeError(); } });
attempt('destructure, fewer', 9, function (x) { var [a, b] = x; return [a, b]; });
attempt('destructure, next throws', 2, function (x) { var [a, b] = x; return [a, b]; });
attempt('Array.from, next throws', 3, function (x) { return Array.from(x); });
