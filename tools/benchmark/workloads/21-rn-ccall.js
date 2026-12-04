/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

/*
 * Calls from JavaScript into builtins implemented in C, the calls React Native
 * code makes between its own functions: Math on layout numbers, string tests on
 * prop names, Map lookups, hasOwnProperty, parseFloat on style values.
 *
 * Each row isolates one kind of call so its cost per call is readable: the
 * argument count (0, 1, 2, 4, 8, 16 numbers), a result that is discarded, and
 * the argument and result types (strings, objects, Map/Set, arrays, parsing,
 * conversions). Each body repeats its calls over CCALL_N inputs; the repeat is
 * in `unit`. Every row returns a number folded from every call's result, which
 * `expect` checks against the value the same calls give when written out in
 * JavaScript, so both engines are proved to do the same work.
 */

var CCALL_N = 128;

function ccRand(seed) {
  var a = seed >>> 0;
  return function () {
    a = (a + 0x6d2b79f5) >>> 0;
    var t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

var ccNums = [];
var ccInts = [];
var ccStrs = [];
var ccNumStrs = [];
var ccKeys = [];
var ccObjs = [];
(function () {
  var r = ccRand(21);
  var words = ['flex', 'margin', 'padding', 'opacity', 'backgroundColor', 'borderRadius',
               'width', 'height', 'transform', 'zIndex', 'onPress', 'testID'];
  for (var i = 0; i < CCALL_N + 16; i++) {
    ccNums.push(Math.floor(r() * 2000) / 8 - 100);
    ccInts.push(Math.floor(r() * 100000) - 50000);
    ccStrs.push(words[i % words.length] + (i & 7));
    ccNumStrs.push(String(Math.floor(r() * 100000) / 100));
    ccKeys.push(words[(i * 7) % words.length]);
    var o = { flex: i, margin: i & 3 };
    if (i & 1) o.padding = i;
    ccObjs.push(o);
  }
})();

/* The reference of every row: the same fold, with each builtin written out in
   JavaScript. Computed once, outside the timed loop. */
function ccMax(list) {
  var m = -Infinity;
  for (var i = 0; i < list.length; i++) if (list[i] > m || m !== m) m = list[i];
  return m;
}

/* ------------------------------------------------------------ numbers only */

bench({
  name: 'rnccall/num-args0',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      if (Math.max() < 0) acc += 1;
      if (Math.min() > 0) acc += 2;
    }
    return acc;
  },
  expect: function (got) { return got === CCALL_N * 3; }
});

bench({
  name: 'rnccall/num-args1',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var x = ccNums[i];
      acc += Math.abs(x) + Math.floor(x) + Math.round(x) + Math.sign(x);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var x = ccNums[i];
      var fl = x - ((x % 1) + 1) % 1;
      acc += (x < 0 ? -x : x) + fl + (x - fl >= 0.5 ? fl + 1 : fl) + (x > 0 ? 1 : x < 0 ? -1 : x);
    }
    return got === acc;
  }
});

bench({
  name: 'rnccall/num-args2',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var a = ccNums[i], b = ccNums[i + 1];
      acc += Math.max(a, b) + Math.min(a, b) + Math.imul(ccInts[i], ccInts[i + 1]) % 7;
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var a = ccNums[i], b = ccNums[i + 1];
      acc += (a > b ? a : b) + (a < b ? a : b) + ((ccInts[i] * ccInts[i + 1]) | 0) % 7;
    }
    return got === acc;
  }
});

bench({
  name: 'rnccall/num-args4',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      acc += Math.max(ccNums[i], ccNums[i + 1], ccNums[i + 2], ccNums[i + 3]) +
             Math.min(ccNums[i], ccNums[i + 1], ccNums[i + 2], ccNums[i + 3]);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var l = ccNums.slice(i, i + 4);
      acc += ccMax(l) - ccMax(l.map(function (v) { return -v; }));
    }
    return got === acc;
  }
});

bench({
  name: 'rnccall/num-args8',
  unit: '128 calls',
  run: function () {
    var acc = 0, n = ccNums;
    for (var i = 0; i < CCALL_N; i++) {
      acc += Math.max(n[i], n[i + 1], n[i + 2], n[i + 3], n[i + 4], n[i + 5], n[i + 6], n[i + 7]);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) acc += ccMax(ccNums.slice(i, i + 8));
    return got === acc;
  }
});

bench({
  name: 'rnccall/num-args16',
  unit: '128 calls',
  run: function () {
    var acc = 0, n = ccNums;
    for (var i = 0; i < CCALL_N; i++) {
      acc += Math.max(n[i], n[i + 1], n[i + 2], n[i + 3], n[i + 4], n[i + 5], n[i + 6], n[i + 7],
                      n[i + 8], n[i + 9], n[i + 10], n[i + 11], n[i + 12], n[i + 13], n[i + 14], n[i + 15]);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) acc += ccMax(ccNums.slice(i, i + 16));
    return got === acc;
  }
});

/* ----------------------------------------------------- result discarded */

var ccVoidMap = new Map();
var ccVoidSet = new Set();
var ccVoidArr = [];

bench({
  name: 'rnccall/void-result',
  unit: '128 calls',
  run: function () {
    for (var i = 0; i < CCALL_N; i++) {
      ccVoidMap.set(ccKeys[i], i);
      ccVoidSet.clear();
      ccVoidArr.push(i);
      ccVoidArr.pop();
      ccVoidMap.delete('absent');
    }
    return ccVoidMap.size + ccVoidSet.size + ccVoidArr.length;
  },
  expect: function (got) {
    var seen = {};
    for (var i = 0; i < CCALL_N; i++) seen[ccKeys[i]] = true;
    return got === Object.keys(seen).length;
  }
});

/* ------------------------------------------------------------ strings */

bench({
  name: 'rnccall/str-args',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var s = ccStrs[i];
      acc += s.indexOf('o') + s.charCodeAt(i & 3) + (s.startsWith('pad') ? 1 : 0) +
             s.slice(1, 4).length + (s.endsWith('3') ? 2 : 0);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var s = ccStrs[i], io = -1;
      for (var j = 0; j < s.length; j++) if (s[j] === 'o') { io = j; break; }
      acc += io + s.charCodeAt(i & 3) + (s.substring(0, 3) === 'pad' ? 1 : 0) +
             Math.min(3, s.length - 1) + (s[s.length - 1] === '3' ? 2 : 0);
    }
    return got === acc;
  }
});

/* ------------------------------------------------------------ objects */

bench({
  name: 'rnccall/obj-args',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var o = ccObjs[i];
      acc += (o.hasOwnProperty('padding') ? 1 : 0) + Object.keys(o).length +
             (Object.getPrototypeOf(o) === Object.prototype ? 4 : 0) + (Object.is(o, ccObjs[0]) ? 8 : 0);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) acc += ((i & 1) ? 1 : 0) + ((i & 1) ? 3 : 2) + 4 + (i === 0 ? 8 : 0);
    return got === acc;
  }
});

/* ------------------------------------------------------------ Map / Set */

var ccMap = new Map();
var ccSet = new Set();
(function () {
  for (var i = 0; i < 12; i++) { ccMap.set(ccKeys[i], i); if (i & 1) ccSet.add(ccKeys[i]); }
})();

bench({
  name: 'rnccall/map-set',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var k = ccKeys[i];
      acc += ccMap.get(k) + (ccMap.has(k) ? 1 : 0) + (ccSet.has(k) ? 2 : 0);
    }
    return acc;
  },
  expect: function (got) {
    var idx = {}, odd = {};
    for (var i = 0; i < 12; i++) { if (!(ccKeys[i] in idx)) idx[ccKeys[i]] = i; idx[ccKeys[i]] = i; if (i & 1) odd[ccKeys[i]] = true; }
    var acc = 0;
    for (var j = 0; j < CCALL_N; j++) acc += idx[ccKeys[j]] + 1 + (odd[ccKeys[j]] ? 2 : 0);
    return got === acc;
  }
});

/* ------------------------------------------------------------ parsing */

bench({
  name: 'rnccall/parse',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var s = ccNumStrs[i];
      acc += parseFloat(s) + parseInt(s, 10) + (isNaN(ccNums[i]) ? 1 : 0) + (Number.isInteger(ccNums[i]) ? 2 : 0);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var s = ccNumStrs[i], f = +s, x = ccNums[i];
      acc += f + (f < 0 ? -Math.floor(-f) : Math.floor(f)) + (x !== x ? 1 : 0) + (x % 1 === 0 ? 2 : 0);
    }
    return got === acc;
  }
});

/* ------------------------------------------------------------ arrays */

var ccArr = [3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8];

bench({
  name: 'rnccall/array-methods',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var x = i % 10;
      acc += ccArr.indexOf(x) + (ccArr.includes(x) ? 1 : 0) + ccArr.lastIndexOf(x);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      var x = i % 10, f = -1, l = -1;
      for (var j = 0; j < ccArr.length; j++) if (ccArr[j] === x) { if (f < 0) f = j; l = j; }
      acc += f + (f >= 0 ? 1 : 0) + l;
    }
    return got === acc;
  }
});

/* ------------------------------------------------------------ conversions */

bench({
  name: 'rnccall/convert',
  unit: '128 calls',
  run: function () {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) {
      acc += String(ccInts[i]).length + (Boolean(ccInts[i] & 1) ? 1 : 0) + Number(ccNumStrs[i]);
    }
    return acc;
  },
  expect: function (got) {
    var acc = 0;
    for (var i = 0; i < CCALL_N; i++) acc += ('' + ccInts[i]).length + (ccInts[i] & 1 ? 1 : 0) + +ccNumStrs[i];
    return got === acc;
  }
});
