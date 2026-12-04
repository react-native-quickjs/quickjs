// Built-ins that consume an iterator leave it open when its next() throws (an
// abrupt IteratorStepValue is propagated as it is), and node agrees on each.
function make(throwAt) {
  var log = [];
  var iterable = { [Symbol.iterator]() { var k = 0; return {
    next() { k++; if (k === throwAt) throw new TypeError('n'); return { value: [k, k], done: k > 4 }; },
    return() { log.push('closed'); return {}; } }; } };
  return { iterable: iterable, log: log };
}
var cases = {
  'TypedArray.from': x => Uint8Array.from(x, v => 1),
  'new Map': x => new Map(x),
  'new Set': x => new Set(x),
  'new WeakMap': x => new WeakMap(x),
  'new WeakSet': x => new WeakSet(x),
  'Object.fromEntries': x => Object.fromEntries(x),
  'Object.groupBy': x => Object.groupBy(x, v => 'k'),
  'Map.groupBy': x => Map.groupBy(x, v => 'k'),
  'Iterator.from.toArray': x => Iterator.from(x[Symbol.iterator]()).toArray(),
  'Iterator.map.toArray': x => Iterator.from(x[Symbol.iterator]()).map(v => v).toArray(),
  'Iterator.reduce': x => Iterator.from(x[Symbol.iterator]()).reduce((a, b) => a),
  'Iterator.some': x => Iterator.from(x[Symbol.iterator]()).some(v => false),
  'Iterator.forEach': x => Iterator.from(x[Symbol.iterator]()).forEach(v => 0),
  'yield*': x => [...(function* () { yield* x; })()],
  'String.raw-ish join': x => Array.prototype.join.call([...x]),
  'Set.union': x => new Set([1]).union({size: 9, has: () => false, keys: () => x[Symbol.iterator]()}),
  'Set.isSupersetOf': x => new Set([1]).isSupersetOf({size: 1, has: () => false, keys: () => x[Symbol.iterator]()}),
  'Set.symmetricDifference': x => new Set([1]).symmetricDifference({size: 9, has: () => false, keys: () => x[Symbol.iterator]()}),
  'Set.isDisjointFrom': x => new Set([1]).isDisjointFrom({size: 0, has: () => false, keys: () => x[Symbol.iterator]()}),
};
for (var name in cases) {
  for (var at of [1, 3]) {
    var it = make(at), got;
    try { cases[name](it.iterable); got = 'ok'; } catch (e) { got = e.constructor.name; }
    print(name + ' @' + at + ': ' + got + ' ' + JSON.stringify(it.log));
  }
}
var order = [];
for (var pn of ['all', 'race', 'allSettled', 'any']) {
  (function (pn) {
    var it = make(2);
    Promise[pn](it.iterable).then(() => order.push(pn + ' resolved ' + JSON.stringify(it.log)), e => order.push(pn + ' rejected ' + e.constructor.name + ' ' + JSON.stringify(it.log)));
  })(pn);
}
Promise.resolve().then(() => 0).then(() => 0).then(() => 0).then(() => order.forEach(l => print(l)));
