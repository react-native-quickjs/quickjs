/**
 * Broad-coverage JS program generator for differential fuzzing of the stack and register VMs.
 *
 *   node tools/fuzz/gen-vm.mjs SEED OUT.js
 *
 * A program is a sequence of independent tests, each drawn from a family of language and library
 * features with random parameters and random expressions. Every test runs inside try/catch and prints
 * through one formatter, `show`, which renders any value deterministically (including -0, NaN, holes,
 * cycles and symbols). Errors print only their constructor name, never a message, so the same output
 * is expected from both VMs and from node: any difference is a finding.
 *
 * Hot loops run a function long enough to reach the VMs' cached and specialised paths, then change
 * the types it sees, so fast paths and their fallbacks are both compared.
 */
import fs from 'node:fs';

const seed = Number(process.argv[2] ?? 1) | 0;
const out = process.argv[3];
let s = seed;
function rnd() { s |= 0; s = (s + 0x6d2b79f5) | 0; let t = Math.imul(s ^ (s >>> 15), 1 | s); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 4294967296; }
const ri = n => Math.floor(rnd() * n);
const pick = a => a[ri(a.length)];
const chance = p => rnd() < p;

const NUMS = ['0', '-0', '1', '-1', '2', '3', '7', '10', '31', '32', '255', '256', '1023', '65535', '2147483647', '-2147483648',
  '2147483648', '4294967295', '4294967296', '9007199254740991', '9007199254740992', '0.5', '-0.5', '1.5', '2.5', '0.1', '1e21',
  '1e-7', '123.456', 'NaN', 'Infinity', '-Infinity', 'Number.MAX_VALUE', 'Number.MIN_VALUE', 'Number.EPSILON', '(0.1 + 0.2)'];
// A comparator over these is consistent (no NaN results), so the sorted order is specified.
const FINITE = NUMS.filter(x => !/NaN|Infinity|MAX_VALUE/.test(x));
const STRS = ["''", "'a'", "'abc'", "'10'", "' 12 '", "'-0'", "'1e3'", "'0x1f'", "'abc def'", "'\\u00e9'", "'\\u{1F600}'",
  "'\\ud800'", "'null'", "'true'", "'Infinity'", "'a,b,,c'", "'AbC'", "'  '", "'\\n\\t'", "'ß'"];
const MISC = ['true', 'false', 'null', 'undefined', '[]', '[1, 2, 3]', '[, 1]', '{}', '({a: 1})', '({valueOf() { return 7; }})',
  "({toString() { return 'ts'; }})", '({[Symbol.toPrimitive](h) { return h === "number" ? 42 : "p" + h; }})', '[0]', "['5']",
  '10n', '(-3n)', '0n', 'Symbol.iterator', '/a/g'];

const paren = x => (x[0] === '-' ? `(${x})` : x);
function lit() {
  const r = rnd();
  if (r < 0.5) return paren(pick(NUMS));
  if (r < 0.8) return pick(STRS);
  return pick(MISC);
}
function num() { return chance(0.8) ? paren(pick(NUMS)) : pick(MISC); }

const BIN = ['+', '-', '*', '/', '%', '**', '&', '|', '^', '<<', '>>', '>>>', '==', '===', '!=', '!==', '<', '>', '<=', '>=',
  '&&', '||', '??', ','];
const UN = ['-', '+', '!', '~', 'typeof ', 'void '];
// Implementation-approximated math results go through __ap (see PRELUDE), which the node reference run checks to within
// 4 ulp; parseInt uses the bases whose result the spec makes exact (2, 4, 8, 10, 16, 32), plus invalid ones.
const CALLS = [
  a => `Math.floor(${a()})`, a => `Math.round(${a()})`, a => `Math.trunc(${a()})`, a => `Math.sign(${a()})`, a => `Math.abs(${a()})`,
  a => `Math.max(${a()}, ${a()})`, a => `Math.min(${a()}, ${a()})`, a => `Math.imul(${a()}, ${a()})`, a => `Math.clz32(${a()})`,
  a => `Math.fround(${a()})`, a => `Math.sqrt(${a()})`, a => `__ap(Math.hypot(${a()}, ${a()}))`, a => `__ap(Math.pow(${a()}, ${a()}))`,
  a => `__ap(Math.atan2(${a()}, ${a()}))`, a => `__ap(Math.cbrt(${a()}))`, a => `__ap(Math.sin(${a()}))`, a => `__ap(Math.cos(${a()}))`, a => `__ap(Math.tan(${a()}))`, a => `__ap(Math.exp(${a()}))`, a => `__ap(Math.expm1(${a()}))`, a => `__ap(Math.log(${a()}))`, a => `__ap(Math.log1p(${a()}))`, a => `__ap(Math.log2(${a()}))`, a => `__ap(Math.log10(${a()}))`, a => `__ap(Math.sinh(${a()}))`, a => `__ap(Math.cosh(${a()}))`, a => `__ap(Math.tanh(${a()}))`, a => `__ap(Math.asin(${a()}))`, a => `__ap(Math.acos(${a()}))`, a => `__ap(Math.atan(${a()}))`, a => `__ap(Math.asinh(${a()}))`, a => `__ap(Math.acosh(${a()}))`, a => `__ap(Math.atanh(${a()}))`, a => `String(${a()})`, a => `Number(${a()})`, a => `Boolean(${a()})`, a => `parseInt(${a()})`,
  a => `parseInt(${a()}, ${pick(['2', '8', '16', '32', '0', '37'])})`, a => `parseFloat(${a()})`, a => `isNaN(${a()})`,
  a => `Number.isInteger(${a()})`, a => `Number.isSafeInteger(${a()})`, a => `Object.is(${a()}, ${a()})`,
  a => `String(${a()}).length`, a => `String(${a()}).charCodeAt(${a()})`, a => `String(${a()}).at(${a()})`,
  a => `String(${a()}).slice(${a()}, ${a()})`, a => `String(${a()}).indexOf(${a()})`, a => `String(${a()}).padStart(${ri(8)}, ${a()})`,
  a => `String(${a()}).repeat(${ri(4)})`, a => `String(${a()}).split(${a()})`, a => `[${a()}, ${a()}, ${a()}].indexOf(${a()})`,
  a => `[${a()}, ${a()}].includes(${a()})`, a => `[${a()}, ${a()}, ${a()}].join(${a()})`, a => `JSON.stringify(${a()})`,
  a => `Array.isArray(${a()})`, a => `(${a()}).toString()`, a => `Object.keys(Object(${a()}))`,
];

function expr(d = 0) {
  if (d > 3 || chance(0.3)) return lit();
  const r = rnd();
  const sub = () => expr(d + 1);
  if (r < 0.45) return `(${sub()} ${pick(BIN)} ${sub()})`;
  if (r < 0.6) return `(${pick(UN)} ${sub()})`;
  if (r < 0.7) return `(${sub()} ? ${sub()} : ${sub()})`;
  return pick(CALLS)(sub);
}
function numExpr(d = 0) {
  if (d > 3 || chance(0.35)) return num();
  const sub = () => numExpr(d + 1);
  if (chance(0.7)) return `(${sub()} ${pick(['+', '-', '*', '/', '%', '&', '|', '^', '<<', '>>', '>>>', '**'])} ${sub()})`;
  return pick(CALLS.slice(0, 13))(sub);
}

const PRELUDE = `var __seen = [];
function show(v, d) {
  d = d || 0;
  switch (typeof v) {
    case 'undefined': return 'undefined';
    case 'number': return Object.is(v, -0) ? '-0' : String(v);
    case 'bigint': return v + 'n';
    case 'string': return JSON.stringify(v);
    case 'symbol': return 'Symbol(' + (v.description === undefined ? '' : v.description) + ')';
    case 'function': return 'function:' + typeof v.name;
    case 'boolean': return String(v);
  }
  if (v === null) return 'null';
  if (d > 4 || __seen.indexOf(v) >= 0) return '<cycle-or-deep>';
  __seen.push(v);
  try {
    if (v instanceof Error) return 'Error:' + v.name;
    if (v instanceof Date) return 'Date:' + (isNaN(v.getTime()) ? 'invalid' : v.getTime());
    if (v instanceof RegExp) return 'RegExp:' + v.source + '/' + v.flags;
    if (v instanceof Map) { var m = []; v.forEach(function (x, k) { m.push(show(k, d + 1) + '=>' + show(x, d + 1)); }); return 'Map{' + m.join(',') + '}'; }
    if (v instanceof Set) { var t = []; v.forEach(function (x) { t.push(show(x, d + 1)); }); return 'Set{' + t.join(',') + '}'; }
    if (ArrayBuffer.isView(v)) return Object.prototype.toString.call(v) + '[' + Array.prototype.map.call(v, function (x) { return show(x); }).join(',') + ']';
    if (Array.isArray(v)) { var a = []; for (var i = 0; i < v.length && i < 50; i++) a.push(i in v ? show(v[i], d + 1) : '<hole>'); return '[' + a.join(',') + (v.length > 50 ? ',...' + v.length : '') + ']'; }
    var keys = Reflect.ownKeys(v), o = [];
    for (var j = 0; j < keys.length && j < 40; j++) {
      var desc = Object.getOwnPropertyDescriptor(v, keys[j]);
      var kk = typeof keys[j] === 'symbol' ? show(keys[j]) : keys[j];
      o.push(kk + ':' + (desc && 'value' in desc ? show(desc.value, d + 1) : '<accessor>'));
    }
    var p = Object.getPrototypeOf(v);
    return (p === Object.prototype ? '' : p === null ? 'null-proto' : '~') + '{' + o.join(',') + '}';
  } finally { __seen.pop(); }
}
function out(label, v) { print(label + ' = ' + show(v)); }
// An implementation-approximated math result. QuickJS prints it and returns it unchanged. The node reference run
// defines __apNode, which takes QuickJS's printed value instead of its own when the two are within 4 ulp, so later
// arithmetic cannot magnify a last-digit difference; a larger one is printed as node's own value and reported.
function __ap(x) {
  if (typeof x !== 'number') return x;
  if (typeof __apNode === 'function') return __apNode(x);
  print('@ap ' + show(x));
  return x;
}
function err(label, e) { print(label + ' ! ' + (e && typeof e === 'object' && e.constructor ? e.constructor.name : typeof e)); }
var __log = [];
function note(x) { __log.push(x); }
`;

// Each family returns the body of one test function. `L` is the test's label.
const FAMILIES = [
  // Random expressions, evaluated once and inside a hot loop.
  L => {
    const es = Array.from({ length: 1 + ri(4) }, () => expr());
    return es.map((e, i) => `try { out('${L}.e${i}', ${e}); } catch (e) { err('${L}.e${i}', e); }`).join('\n');
  },
  // A hot arithmetic kernel whose operand types change after it warms up.
  L => {
    const op = pick(['+', '-', '*', '/', '%', '&', '|', '^', '<<', '>>', '>>>', '<', '===', '==']);
    const late = pick(['0.5', "'7'", 'null', 'undefined', 'true', '2147483647', '-0', 'NaN', '{valueOf() { return 3; }}', '1n']);
    const n = pick([100, 1000, 5000]);
    return `function k(a, b) { return a ${op} b; }
var acc = 0, r;
for (var i = 0; i < ${n}; i++) { r = k(i, ${num()}); acc = (acc + (typeof r === 'number' ? r | 0 : 1)) | 0; }
out('${L}.warm', acc);
try { out('${L}.late', k(${late}, ${num()})); } catch (e) { err('${L}.late', e); }
try { out('${L}.late2', k(${num()}, ${late})); } catch (e) { err('${L}.late2', e); }
for (var j = 0; j < 50; j++) r = k(j, j + 1);
out('${L}.after', r);`;
  },
  // Integer overflow edges in loops.
  L => `var x = ${pick(['2147483600', '-2147483600', '1073741824', '0x7ffffff0', '1'])}, y = 0;
for (var i = 0; i < ${pick([10, 100, 200])}; i++) { x = x ${pick(['+', '-', '*'])} ${pick(['1', '3', '7', '-5', '65536'])}; y = (y ^ (x | 0)) >>> ${ri(4)}; }
out('${L}.x', x); out('${L}.y', y);
var z = ${pick(['-2147483648', '2147483647', '-1'])};
out('${L}.neg', -z); out('${L}.div', z / ${pick(['-1', '0', '-0', '2'])}); out('${L}.mod', z % ${pick(['-1', '3', '-0', '0'])});`,
  // Closures, recursion, default and rest parameters, arguments.
  L => `function mk(n) { var c = n; return { inc: function (d = ${num()}) { c = c + d; return c; }, get: () => c }; }
var a = mk(${num()}), b = mk(${num()});
for (var i = 0; i < ${ri(20) + 1}; i++) { a.inc(i); if (i % 3 == 0) b.inc(); }
out('${L}.a', a.get()); out('${L}.b', b.get());
function rest(x, ...r) { return [x, r.length, arguments.length, r[r.length - 1]]; }
out('${L}.rest', rest(${expr()}, ${expr()}, ${expr()}));
function sloppyArgs() { return Array.prototype.slice.call(arguments, ${ri(3)}); }
out('${L}.args', sloppyArgs(...[${expr()}, ${expr()}], ...'ab'));
function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
out('${L}.fib', fib(${ri(18)}));
var fs = []; for (let i = 0; i < 4; i++) fs.push(() => i * ${num()});
out('${L}.let', fs.map(f => f()));`,
  // Classes: inheritance, super, accessors, statics, private members, static blocks.
  L => `class A {
  #p = ${expr()}; static s = ${num()}; x;
  constructor(v) { this.x = v; }
  get p() { return this.#p; } set p(v) { this.#p = v; }
  static isA(o) { return #p in o; }
  m(k) { return [this.x, k, this.#priv()]; }
  #priv() { return typeof this.x; }
  static { A.init = A.s + 1; }
  [${pick(["'comp'", 'Symbol.toStringTag', "'m' + 2"])}]() { return 'c'; }
}
class B extends A {
  constructor(v) { super(v * 2); this.y = super.m(${num()}); }
  m(k) { return ['B', super.m(k)]; }
  static make() { return new this(${num()}); }
}
var b = B.make();
out('${L}.b', b); out('${L}.m', b.m(${expr()})); out('${L}.p', b.p); b.p = ${expr()}; out('${L}.p2', b.p);
out('${L}.isA', [A.isA(b), A.isA({}), b instanceof A, Object.getPrototypeOf(B) === A, A.init]);
try { out('${L}.call', A()); } catch (e) { err('${L}.call', e); }
try { out('${L}.priv', A.prototype.m.call({x: 1})); } catch (e) { err('${L}.priv', e); }
var objs = [new A(1), new B(2), new A('s'), b];
var hot = 0; for (var i = 0; i < 2000; i++) hot += objs[i & 3].m(i).length;
out('${L}.hot', hot);`,
  // Destructuring and spread.
  L => `var src = [${expr()}, , ${expr()}, [${expr()}, ${expr()}]];
var [a = ${num()}, b = 'dflt', c, [d, e = 9] = [], ...r] = src;
out('${L}.arr', [a, b, c, d, e, r]);
var {p = ${num()}, q: {w} = {w: ${expr()}}, ...rest} = {q: undefined, z: ${expr()}, [${pick(["'k'", "'0'", '1'])}]: ${expr()}};
out('${L}.obj', [p, w, rest]);
out('${L}.spread', [...'hé\\u{1F600}', ...new Set([${expr()}, ${expr()}, ${expr()}])]);
out('${L}.ospread', {...[${expr()}, ${expr()}], ...'xy', ...null, a: 1, ...{a: 2}});
function f({x, y: [z] = [${num()}]} = {}, ...[m, n]) { return [x, z, m, n]; }
out('${L}.params', f({x: ${expr()}}, ${expr()}, ${expr()}));
try { var {nope} = null; } catch (e) { err('${L}.null', e); }
try { var [it] = ${pick(['{}', '1', 'undefined'])}; } catch (e) { err('${L}.noniter', e); }`,
  // Generators and the iterator protocol, including return/throw and early exits.
  L => `function* g(n) { try { for (var i = 0; i < n; i++) { var got = yield i; if (got) note('got' + got); } return 'done'; } finally { note('fin' + n); } }
var it = g(${ri(5) + 1});
out('${L}.n1', it.next()); out('${L}.n2', it.next('x'));
out('${L}.${pick(['ret', 'thr'])}', (function () { try { return ${pick(["it.return(42)", "it.throw(new RangeError())"])}; } catch (e) { return 'caught:' + e.constructor.name; } })());
out('${L}.n3', it.next());
function* d() { var r = yield* g(2); yield r; yield* [7, 8]; }
out('${L}.deleg', [...d()]);
var custom = { [Symbol.iterator]() { var k = 0; return { next() { k++; if (k == ${ri(5) + 2}) throw new TypeError(); return {value: k, done: k > 4}; }, return() { note('closed'); return {}; } }; } };
try { for (var v of custom) { if (v == ${ri(4) + 1}) break; } } catch (e) { err('${L}.iter', e); }
try { out('${L}.spr', [...custom]); } catch (e) { err('${L}.spr', e); }
out('${L}.log', __log.splice(0));`,
  // Async functions, promise combinators and job ordering.
  L => `var order = [];
async function a1(x) { order.push('a1:' + x); await null; order.push('a1b:' + x); return x * 2; }
async function a2() { try { await Promise.reject(new SyntaxError()); } catch (e) { order.push('caught'); } finally { order.push('fin'); } return a1(${ri(9)}); }
Promise.resolve().then(() => order.push('then1'));
queueMicrotask_ = typeof queueMicrotask === 'function' ? queueMicrotask : function (f) { Promise.resolve().then(f); };
a2().then(v => order.push('a2:' + v));
order.push('sync');
Promise.${pick(['all', 'allSettled', 'race', 'any'])}([a1(1), Promise.reject(new TypeError()), ${pick(['1', 'a1(3)', 'Promise.resolve(5)', 'new Promise(r => r(6))'])}])
  .then(v => order.push(['comb', show(v)]), e => order.push(['combErr', e.constructor.name]));
(async function () { for await (var v of [Promise.resolve(1), 2]) order.push('fa' + v); })();
var thenable = { then(r) { order.push('thenable'); r(${num()}); } };
Promise.resolve(thenable).then(v => order.push('tv:' + show(v)));
Promise.resolve().then(() => Promise.resolve().then(() => Promise.resolve())).then(() => out('${L}.order', order));`.replace('queueMicrotask_ =', 'var queueMicrotask_ ='),
  // try/catch/finally control flow.
  L => `function f(k) {
  outer: for (var i = 0; i < 4; i++) {
    try {
      try { if (i == k) throw new ${pick(['Error', 'TypeError', 'RangeError'])}(); if (i == ${ri(4)}) continue outer; }
      finally { note('f' + i); if (i == ${ri(5)}) ${pick(['break outer', 'continue', 'note("x")'])}; }
      if (i == ${ri(4)}) return 'ret' + i;
    } catch (e) { note('c' + e.constructor.name); ${pick(['', 'return "cr";', 'continue;', 'break outer;'])} }
    finally { ${pick(['', 'note("o");', 'if (i == 2) return "fin";'])} }
  }
  return 'end';
}
for (var k = -1; k < 4; k++) out('${L}.k' + k, [f(k), __log.splice(0)]);
function g() { try { return 'try'; } finally { note('g'); } }
out('${L}.g', [g(), __log.splice(0)]);
try { null.x; } catch ({constructor: c}) { out('${L}.dc', c.name); }
try { undefinedName_${ri(9)}; } catch (e) { err('${L}.ref', e); }
try { throw ${expr()}; } catch (e) { out('${L}.thrown', e); }`,
  // Strings and template literals.
  L => `var s = String(${expr()}) + ${pick(STRS)} + 'Mixed Case \\u00c5\\u{1F600}';
out('${L}.case', [s.toUpperCase(), s.toLowerCase(), s.length, [...s].length]);
out('${L}.cp', [s.codePointAt(${ri(10)}), s.charAt(${ri(10)}), s.at(-${ri(5) + 1})]);
out('${L}.ops', [s.trim(), s.padEnd(${ri(30)}, '-+'), s.split('', ${ri(6)}), s.lastIndexOf(${pick(STRS)}), s.startsWith(${pick(STRS)}, ${ri(3)})]);
out('${L}.repl', [s.replace(/[aeiou]/g, m => m.toUpperCase()), s.replaceAll(${pick(["'a'", "''", "'e'"])}, '$&$&'), s.replace('x', '$\`')]);
function tag(strs, ...vals) { return [strs.raw, strs, vals]; }
out('${L}.tag', tag\`a\${${expr()}}b\\n\${${expr()}}\\u0041\`);
out('${L}.tmpl', \`<\${${expr()}}|\${[1, [2, 3]]}>\`);
out('${L}.norm', ['\\u0041\\u030a'.normalize('NFC').length, 'ﬃ'.normalize('NFKD')]);
out('${L}.from', [String.fromCharCode(${ri(70000)}, 0xd83d, 0xde00), String.fromCodePoint(${ri(0x10ffff)}), String.raw\`\\x\${1}\`]);
var big = ''; for (var i = 0; i < ${pick([10, 300, 3000])}; i++) big += String.fromCharCode(97 + i % 26);
out('${L}.big', [big.length, big.slice(-5), big.indexOf('zab'), big.split('a').length]);
try { out('${L}.bad', 'a'.repeat(-1)); } catch (e) { err('${L}.bad', e); }`,
  // Regular expressions.
  L => {
    const pats = ['(a|b)*c', '\\\\d+', '(?<y>\\\\d{4})-(?<m>\\\\d\\\\d)', '^\\\\s*$', '(?<=\\\\$)\\\\d+', '(?<!a)b', '\\\\bw\\\\w*', '[\\\\u00e0-\\\\u00ff]+',
      '(\\\\w)\\\\1', 'a{2,3}?', '.', '\\\\p{L}+', '[^]', 'x*', '(?:ab)+', '\\\\u{1F600}', '(a)|(b)', '\\\\S+?\\\\s'];
    const p = pick(pats), fl = pick(['', 'g', 'gi', 'm', 's', 'u', 'gu', 'y', 'd', 'gd', 'iu']);
    const needsU = p.includes('\\\\p') || p.includes('\\\\u{');
    const flags = needsU && !fl.includes('u') ? fl + 'u' : fl;
    const subj = pick(["'aabbc abc'", "'2024-01-15 and 1999-12-31'", "'price: $42, $7'", "'ab b cb'", "'été déjà'", "'  '", "''",
      "'hello world wide'", "'aa bb cc'", "'\\u{1F600}x\\u{1F600}'", "'line1\\nline2'"]);
    return `var re = new RegExp('${p}', '${flags}'), s = ${subj};
out('${L}.test', [re.test(s), re.lastIndex]); re.lastIndex = 0;
var m = re.exec(s); out('${L}.exec', m && [m.index, [...m], m.groups, m.indices && [...m.indices]]);
out('${L}.match', s.match(re));
try { out('${L}.all', [...s.matchAll(new RegExp(re.source, re.flags.includes('g') ? re.flags : re.flags + 'g'))].map(x => [x.index, x[0]])); } catch (e) { err('${L}.all', e); }
out('${L}.split', s.split(re, ${ri(6)}));
out('${L}.repl', s.replace(re, (...a) => '<' + a[0] + ':' + typeof a[a.length - 1] + '>'));
out('${L}.str', [re.source, re.flags, String(re)]);
var cnt = 0; for (var i = 0; i < 300; i++) { re.lastIndex = 0; if (re.test(s + i)) cnt++; }
out('${L}.hot', cnt);`;
  },
  // Arrays: sparse, sort, mutation methods, holes, length.
  L => `var a = [${Array.from({ length: ri(8) }, () => (chance(0.15) ? '' : expr())).join(', ')}];
out('${L}.a', [a.length, a]);
var b = a.slice(); b.length = ${ri(10)}; b[${ri(12)}] = ${expr()};
out('${L}.b', b);
out('${L}.sort', a.slice().sort()); out('${L}.sortn', [${Array.from({ length: 6 }, () => paren(pick(FINITE))).join(', ')}].sort((x, y) => x - y));
out('${L}.stable', [{k:1,v:'a'},{k:0,v:'b'},{k:1,v:'c'},{k:0,v:'d'}].sort((x, y) => x.k - y.k).map(o => o.v).join(''));
var c = [1, 2, 3, 4, 5, 6];
out('${L}.splice', [c.splice(${ri(7) - 2}, ${ri(4)}, ${expr()}, ${expr()}), c]);
out('${L}.cw', [1, 2, 3, 4, 5].copyWithin(${ri(5) - 2}, ${ri(5)}, ${ri(6)}));
out('${L}.fill', new Array(${ri(6)}).fill(${expr()}, ${ri(3)}));
out('${L}.flat', [[1, [2, [3, [4]]]], , 5].flat(${pick(['1', '2', 'Infinity'])}));
out('${L}.fm', [1, 2, 3].flatMap(x => [x, [x * ${num()}]]));
out('${L}.find', [[NaN].includes(NaN), [NaN].indexOf(NaN), [-0].includes(0), [1, 2, 3].findLastIndex(x => x < ${ri(4)})]);
out('${L}.red', a.reduce((p, x) => p + typeof x[0], ''));
out('${L}.holes', (function () { var r = []; [1, , 3].forEach((x, i) => r.push(i)); return [r, Object.keys([1, , 3]), [, 'a'].map(x => x)]; })());
out('${L}.from', [Array.from({length: ${ri(5)}}, (_, i) => i * i), Array.of(${expr()}), Array.from('a\\u{1F600}')]);
out('${L}.newer', [[3, 1, 2].toSorted(), [1, 2, 3].toReversed(), [1, 2, 3].with(${ri(3)}, 9), [1, 2, 3, 4].toSpliced(1, 2)]);
try { out('${L}.badlen', new Array(${pick(['-1', '1.5', '4294967296'])})); } catch (e) { err('${L}.badlen', e); }
var big = []; for (var i = 0; i < ${pick([100, 2000])}; i++) big[i] = i % 7 == 0 ? i * 0.5 : i;
big.length = ${pick([50, 1000, 3000])}; out('${L}.big', [big.length, big.lastIndexOf(42), big.reduce((p, x) => p + (x || 0), 0)]);`,
  // Typed arrays, ArrayBuffer and DataView.
  L => {
    const T = pick(['Int8Array', 'Uint8Array', 'Uint8ClampedArray', 'Int16Array', 'Uint16Array', 'Int32Array', 'Uint32Array', 'Float32Array', 'Float64Array']);
    return `var t = new ${T}([${Array.from({ length: 6 }, num).join(', ')}]);
out('${L}.t', t);
t[${ri(8)}] = ${num()}; t.set([${num()}, ${num()}], ${ri(4)});
out('${L}.t2', [t, t.subarray(${ri(4)}, ${ri(7)}), t.slice(-2)]);
out('${L}.sort', t.slice().sort()); out('${L}.map', t.map(x => x * 2));
var buf = new ArrayBuffer(16), dv = new DataView(buf, ${ri(4)});
dv.setFloat64(0, ${num()}, ${pick(['true', 'false'])}); dv.setInt16(${ri(8)}, ${num()});
out('${L}.dv', [new Uint8Array(buf), dv.getUint32(${ri(8)}, true), dv.getFloat32(${ri(8)})]);
try { dv.getInt32(${ri(20) + 10}); } catch (e) { err('${L}.oob', e); }
out('${L}.big', new BigInt64Array([${pick(['1n', '-1n', '2n ** 63n', '0n'])}]));
var acc = 0, w = new Int32Array(64); for (var i = 0; i < 5000; i++) { w[i & 63] += i; acc ^= w[(i * 7) & 63]; }
out('${L}.hot', acc);`;
  },
  // Objects: property order, attributes, freeze, accessors, prototypes.
  L => `var o = {b: 1, 2: 'two', a: ${expr()}, 1: 'one', [Symbol('s')]: 3, '-1': 'neg', '01': 'lead'};
out('${L}.order', [Object.keys(o), JSON.stringify(o)]);
delete o.b; o.b = ${expr()}; o[${ri(4)}] = 'n';
out('${L}.order2', Object.keys(o));
Object.defineProperty(o, 'ro', {value: ${expr()}, writable: false, enumerable: ${pick(['true', 'false'])}});
try { o.ro = 5; } catch (e) { err('${L}.ro', e); }
out('${L}.ro', [o.ro, Object.keys(o).includes('ro'), Object.getOwnPropertyDescriptor(o, 'ro')]);
var f = Object.${pick(['freeze', 'seal', 'preventExtensions'])}({x: 1});
try { f.x = 2; f.y = 3; delete f.x; } catch (e) { err('${L}.frozen', e); }
out('${L}.f', [f, Object.isFrozen(f), Object.isSealed(f), Object.isExtensible(f)]);
var proto = {get g() { return 'pg:' + this.k; }, set s(v) { note('set' + v); }};
var c = Object.create(proto, {k: {value: ${expr()}, enumerable: true}});
c.s = ${num()}; out('${L}.proto', [c.g, Object.keys(c), 'g' in c, Object.hasOwn(c, 'g'), __log.splice(0)]);
Object.setPrototypeOf(c, ${pick(['null', '{g: 1}', 'Array.prototype'])});
out('${L}.reproto', [c.g, typeof c.map]);
var shapes = [];
for (var i = 0; i < 400; i++) { var x = {}; x['p' + (i % 5)] = i; if (i % 3) x.q = i; if (i % 7 == 0) delete x.q; shapes.push(x); }
var sum = 0; for (var j = 0; j < shapes.length; j++) sum += (shapes[j].q | 0) + (shapes[j].p0 | 0);
out('${L}.shapes', sum);
out('${L}.assign', Object.assign({}, ${expr()}, {z: 1}, ${expr()}));
out('${L}.entries', Object.entries({a: 1, b: [2]}).concat(Object.fromEntries([['k', ${expr()}]])));`,
  // Proxy and Reflect, logging every trap.
  L => `var target = {a: 1, b: ${expr()}};
var p = new Proxy(target, {
  get(t, k, r) { note('get:' + String(k)); return Reflect.get(t, k, r); },
  set(t, k, v, r) { note('set:' + String(k)); return Reflect.set(t, k, v, r); },
  has(t, k) { note('has:' + String(k)); return k in t; },
  deleteProperty(t, k) { note('del:' + String(k)); return delete t[k]; },
  ownKeys(t) { note('keys'); return Reflect.ownKeys(t); },
  getOwnPropertyDescriptor(t, k) { note('gopd:' + String(k)); return Reflect.getOwnPropertyDescriptor(t, k); },
  defineProperty(t, k, d) { note('def:' + String(k)); return Reflect.defineProperty(t, k, d); },
});
p.c = ${expr()}; var x = p.a + ${num()}; 'z' in p; delete p.b; var ks = Object.keys(p); var cp = {...p};
out('${L}.p', [x, ks, cp]); out('${L}.log', __log.splice(0));
try { out('${L}.json', JSON.stringify(p)); } catch (e) { err('${L}.json', e); }
__log.splice(0);
var fp = new Proxy(function (a, b) { return a + b; }, { apply(t, th, args) { note('apply' + args.length); return t(...args) * 2; }, construct(t, args) { return {made: args}; } });
out('${L}.fp', [fp(${num()}, ${num()}), new fp(1, 2), __log.splice(0)]);
var rev = Proxy.revocable({}, {}); rev.revoke();
try { rev.proxy.x; } catch (e) { err('${L}.revoked', e); }
out('${L}.reflect', [Reflect.has({x: 1}, 'x'), Reflect.ownKeys([1]), Reflect.apply(Math.max, null, [${num()}, ${num()}]), Reflect.construct(Date, [0]).getTime()]);`,
  // Map, Set, WeakMap, WeakRef.
  L => `var m = new Map([[${expr()}, 1], [-0, 'mz'], [NaN, 'nan'], ['1', 's'], [1, 'n']]);
m.set(0, 'zero'); m.set(NaN, 'nan2'); m.delete(${expr()});
out('${L}.m', [m, m.size, m.get(-0), m.has(NaN)]);
var st = new Set([${Array.from({ length: 5 }, expr).join(', ')}]);
var seen = []; st.forEach(v => { seen.push(v); if (seen.length == 1) { st.delete(v); st.add('late'); } });
out('${L}.s', [seen, st.size]);
var it = m.keys(); m.set('added', 1); out('${L}.live', [...it].length);
var wm = new WeakMap(), k1 = {}, k2 = {};
wm.set(k1, ${expr()}); out('${L}.wm', [wm.get(k1), wm.has(k2), wm.delete(k1), wm.has(k1)]);
try { wm.set(1, 1); } catch (e) { err('${L}.wmbad', e); }
var held = {v: 1}, wr = new WeakRef(held); out('${L}.wr', wr.deref() === held);
var big = new Map(); for (var i = 0; i < 3000; i++) big.set('k' + (i % 1000), i); for (var j = 0; j < 500; j++) big.delete('k' + j * 2);
out('${L}.big', [big.size, big.get('k999'), [...big.keys()].slice(0, 3)]);
out('${L}.group', Object.groupBy([1, 2, 3, 4, 5], x => x % ${ri(3) + 1} ? 'odd' : 'even'));`,
  // BigInt.
  L => {
    const b = () => pick(['0n', '1n', '-1n', '7n', '2n ** 64n', '-(2n ** 63n)', '123456789012345678901234567890n', 'BigInt(' + pick(NUMS.slice(0, 16)) + ')']);
    return `var x = ${b()}, y = ${b()};
try { out('${L}.ops', [x + y, x - y, x * y, x ** 3n, -x, x & y, x | y, x ^ y, x << 5n, x >> 3n, ~x]); } catch (e) { err('${L}.ops', e); }
try { out('${L}.div', [x / y, x % y]); } catch (e) { err('${L}.div', e); }
out('${L}.cmp', [x < y, x == ${num()}, x === y, x > ${num()}, typeof x, String(x), x.toString(${pick(['2', '16', '36'])})]);
out('${L}.int', [BigInt.asIntN(${ri(70)}, x), BigInt.asUintN(${ri(70)}, y)]);
try { out('${L}.mix', x + ${num()}); } catch (e) { err('${L}.mix', e); }
try { out('${L}.conv', [BigInt(${pick(["'0x1f'", "' 12 '", "'1.5'", '1.5', "''"])}), Number(x)]); } catch (e) { err('${L}.conv', e); }
var f = 1n; for (var i = 1n; i < ${ri(40) + 1}n; i++) f *= i; out('${L}.fact', f);`;
  },
  // Number formatting and parsing.
  L => {
    const n = num();
    return `var n = ${n};
// A non-decimal radix prints safe integers only: past 2^53, and for fractions, the digits in another base are
// implementation-defined (QuickJS prints the shortest digits that round-trip, V8 the exact value).
out('${L}.str', [String(n), n + '', (Math.trunc(${n}) % 9007199254740991).toString(${pick(['2', '3', '8', '16', '36'])})]);
try { out('${L}.fixed', [n.toFixed(${ri(21)}), n.toPrecision(${ri(21) + 1}), n.toExponential(${ri(21)})]); } catch (e) { err('${L}.fixed', e); }
out('${L}.parse', [Number(${pick(STRS)}), parseFloat(${pick(["'1e1000'", "'.5'", "'-.e1'", "'0x10'", "'1_000'", "'  3.14abc'", "'Infinityx'"])}), +${pick(["'0b101'", "'0o17'", "' \\n42\\t'", "'1e'", "'-0'"])}]);
out('${L}.lits', [0.1 * 3, 1e21, 1e-7, 123456789012345680000, 5e-324, 2 ** 53 + 1, 0.000001, -1e-7, 100 / 3]);
var acc = ''; for (var i = 0; i < 200; i++) acc = String(i * ${pick(['0.1', '1.7', '3', '1e10', '-0.25'])}); out('${L}.loop', acc);`;
  },
  // JSON.
  L => `var v = {a: [${expr()}, ${expr()}], b: {c: ${expr()}, d: undefined, e: function () {}}, f: new Date(${ri(2e12)}), g: ${pick(['NaN', '-0', 'Infinity', '1e21'])}, toJ: {toJSON(k) { return 'tj:' + k; }}};
out('${L}.s', JSON.stringify(v));
out('${L}.sp', JSON.stringify(v, ${pick(["['a', 'g']", '(k, x) => typeof x === "number" ? x + 1 : x', 'null'])}, ${pick(['2', "'--'", '20', '0'])}));
try { out('${L}.p', JSON.parse(${pick(["'[1, \"a\", {\"b\": null}]'", "'{\"__proto__\": 1, \"a\": 2}'", "'\"\\\\ud800\"'", "'1e400'", "'[1,]'", "' {} '", "'tru'"])}, (k, x) => typeof x === 'number' ? -x : x)); } catch (e) { err('${L}.p', e); }
var cyc = {}; cyc.self = cyc; try { JSON.stringify(cyc); } catch (e) { err('${L}.cyc', e); }
try { JSON.stringify(1n); } catch (e) { err('${L}.big', e); }
out('${L}.str', JSON.stringify('\\u2028\\ud800"\\\\\\x01'));`,
  // Coercion order with side effects.
  L => `function obj(n) { return {valueOf() { note('v' + n); return ${num()}; }, toString() { note('s' + n); return 'S' + n; }}; }
try { out('${L}.r', [obj(1) ${pick(BIN.slice(0, 20))} obj(2), __log.splice(0)]); } catch (e) { err('${L}.r', e); }
try { out('${L}.t', [\`\${obj(3)}\`, String(obj(4)), obj(5) + '', [obj(6)] + '', __log.splice(0)]); } catch (e) { err('${L}.t', e); }
var o = {}; try { o[obj(7)] = 1; out('${L}.key', [Object.keys(o), __log.splice(0)]); } catch (e) { err('${L}.key', e); }
var i = 0, arr = [10, 20, 30]; arr[i++] += i++ * ${num()}; out('${L}.order', [arr, i]);
var x = 1; x += (x = ${num()}, x); out('${L}.assign', x);
try { out('${L}.sym', Symbol() + ''); } catch (e) { err('${L}.sym', e); }
out('${L}.cmp', [null == 0, null >= 0, undefined == null, NaN != NaN, '10' < '9', 10 < '9', [2] > 1, 'b' > 'a']);`,
  // Switch, labels, comma, optional chaining, nullish, logical assignment.
  L => `function sw(x) {
  var r = [];
  switch (x) {
    case ${num()}: r.push('n');
    case ${pick(STRS)}: r.push('s'); break;
    case (r.push('evaluated'), ${num()}): r.push('side');
    default: r.push('d');
    case null: r.push('null');
  }
  return r;
}
var vals = [${Array.from({ length: 5 }, lit).join(', ')}];
out('${L}.sw', vals.map(sw));
var o = {a: {b: null, c: () => 'called', d: [${expr()}]}};
out('${L}.opt', [o?.a?.b?.x, o.a.c?.(), o.z?.(), o.a.d?.[0], o.a?.['c']?.call(), (null)?.x.y.z]);
var a = null, b = 0, c = '';
a ??= ${expr()}; b ||= ${expr()}; c &&= 'no';
out('${L}.logical', [a, b, c, (0 ?? 'n'), (null || undefined) ?? 'dflt']);
blk: { if (${pick(['true', 'false'])}) break blk; note('not broken'); }
out('${L}.blk', __log.splice(0));
var n = 0; lp: do { n++; for (;;) { if (n < 3) continue lp; break lp; } } while (true); out('${L}.lp', n);`,
  // Dates with explicit UTC values.
  L => `var d = new Date(${pick(['0', '-1', '1e12', '8.64e15', '8.64e15 + 1', 'Date.UTC(2024, 1, 29, 12)', 'NaN', "'2024-03-10T10:00:00Z'", "'2024-03-10'", "'garbage'"])});
out('${L}.d', [d.getTime(), isNaN(d) ? 'invalid' : d.toISOString()]);
out('${L}.utc', [d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate(), d.getUTCDay(), d.getUTCHours()]);
var e = new Date(Date.UTC(${ri(200) + 1900}, ${ri(14) - 1}, ${ri(33)}, ${ri(30)}, ${ri(70)}));
out('${L}.e', isNaN(e) ? 'invalid' : e.toISOString());
e.setUTCMonth(e.getUTCMonth() + ${ri(30)}); out('${L}.set', e.getTime());
out('${L}.parse', [Date.parse('2000-01-01T00:00:00.000Z'), Date.parse('2000-01-01T00:00:00.5Z'), Date.UTC(2000), Date.UTC()]);
try { out('${L}.json', d.toJSON()); out('${L}.iso', d.toISOString()); } catch (e2) { err('${L}.iso', e2); }`,
  // eval, Function, getters on functions, sloppy-mode features inside a nested function.
  L => `out('${L}.ev', (0, eval)(${JSON.stringify(`var __g${L} = ${num()}; typeof __g${L}`)}));
out('${L}.fn', new Function('a', 'b = ' + ${ri(9)}, 'return a + b;')(${num()}));
out('${L}.ev2', (function () { var local = ${expr()}; return eval('local'); })());
try { new Function('return (')(); } catch (e) { err('${L}.syntax', e); }
try { eval('let x = 1; let x = 2;'); } catch (e) { err('${L}.redecl', e); }
out('${L}.props', [(function f(a, b = 1, ...c) {}).length, (() => {}).name, (function () {}).name, ({ m() {} }).m.name, (class Q {}).name]);
var bound = function (a, b) { return [this && this.t, a, b]; }.bind({t: ${expr()}}, ${expr()});
out('${L}.bind', [bound(${expr()}), bound.name, bound.length]);
out('${L}.call', [Math.max.apply(null, [${num()}, ${num()}, ${num()}]), Array.prototype.map.call('ab', x => x + x)]);`,
  // Symbols and well-known symbol protocols.
  L => `var s1 = Symbol('k'), s2 = Symbol.for('shared');
var o = {[s1]: 1, [s2]: 2, k: 3};
out('${L}.syms', [Object.getOwnPropertySymbols(o).length, Symbol.keyFor(s2), Symbol.keyFor(s1), s1.toString(), o[s1]]);
class Even { static [Symbol.hasInstance](x) { return x % 2 === 0; } }
out('${L}.inst', [${ri(10)} instanceof Even, ${num()} instanceof Even]);
var spreadable = {length: 2, 0: 'a', 1: 'b', [Symbol.isConcatSpreadable]: ${pick(['true', 'false'])}};
out('${L}.concat', [1].concat(spreadable));
var tag = {[Symbol.toStringTag]: 'Custom'}; out('${L}.tag', Object.prototype.toString.call(tag));
var spc = class extends Array { static get [Symbol.species]() { return Array; } };
var sa = spc.from([1, 2, 3]); out('${L}.species', [sa instanceof spc, sa.map(x => x) instanceof spc]);
var re = {[Symbol.match]: false, toString() { return '/x/'; }}; try { out('${L}.ism', '/x/'.startsWith(re)); } catch (e) { err('${L}.ism', e); }`,
  // Errors.
  L => `var es = [new Error('m', {cause: ${expr()}}), new TypeError(), new RangeError('r'), new AggregateError([1], 'ag'), new SyntaxError()];
out('${L}.e', es.map(e => [e.name, e instanceof Error, 'cause' in e ? show(e.cause) : '-', Object.prototype.toString.call(e)]));
class MyErr extends ${pick(['Error', 'TypeError'])} { constructor() { super('x'); this.name = 'My'; } }
try { throw new MyErr(); } catch (e) { out('${L}.my', [e.name, e instanceof MyErr, e instanceof Error, String(e)]); }
var stackDepth = 0; function deep() { stackDepth++; deep(); }
try { deep(); } catch (e) { err('${L}.overflow', e); }
try { [].reduce((a, b) => a); } catch (e) { err('${L}.reduce', e); }
try { new (function () {}.bind())(); out('${L}.newbound', 'ok'); } catch (e) { err('${L}.newbound', e); }
try { Symbol() * 1; } catch (e) { err('${L}.symnum', e); }
try { ({}).x.y; } catch (e) { err('${L}.undef', e); }
try { (void 0)(); } catch (e) { err('${L}.notfn', e); }`,
  // Getters/setters and accessor-heavy hot loops (inline caches on accessors and prototype chains).
  L => `function P(x) { this.x = x; }
Object.defineProperty(P.prototype, 'dbl', {get() { return this.x * 2; }, configurable: true});
P.prototype.inc = function () { this.x++; return this; };
var ps = []; for (var i = 0; i < 8; i++) ps.push(new P(i));
var sum = 0; for (var j = 0; j < 3000; j++) { var p = ps[j & 7]; sum += p.dbl; if (j == ${ri(3000)}) Object.defineProperty(P.prototype, 'dbl', {get() { return ${num()}; }}); if (j == ${ri(3000)}) ps[3] = {dbl: 'own', x: 0}; }
out('${L}.sum', sum);
var chain = Object.create(Object.create({deep: ${expr()}}));
var r = []; for (var k = 0; k < 100; k++) { r.push(chain.deep); if (k == 50) Object.getPrototypeOf(Object.getPrototypeOf(chain)).deep = 'changed'; }
out('${L}.chain', [r[0], r[99]]);
var o = {}; Object.defineProperty(o, 'n', {get: () => { note('g'); return 1; }, set: v => note('s' + v), enumerable: true});
o.n = o.n + 1; o.n++; out('${L}.acc', [__log.splice(0), {...o}]);`,
  // Polymorphic call sites and late-changing callees.
  L => `var fns = [x => x + 1, function (x) { return x * 2; }, Math.abs, String, (x) => [x], class { constructor() {} }.prototype.constructor, Object];
var res = []; for (var i = 0; i < 2000; i++) { var f = fns[i % ${3 + ri(5)}]; try { var r = f(i); res[i % 10] = typeof r === 'object' ? 'o' : r; } catch (e) { res[i % 10] = e.constructor.name; } }
out('${L}.res', res);
var obj = {m() { return 1; }}; var tot = 0;
for (var j = 0; j < 1000; j++) { tot += obj.m(); if (j == ${ri(1000)}) obj.m = function () { return ${num()}; }; if (j == ${ri(1000)}) delete obj.m, obj.m = () => 3; }
out('${L}.tot', tot);
function callN(f, n) { var a = 0; for (var k = 0; k < n; k++) a = f(a, k); return a; }
out('${L}.cb', [callN((a, k) => a + k, 500), callN((a, k) => a + String(k).length, 300), callN(Math.max, 200)]);`,
  // Global and scope edge cases.
  L => `var g${L} = ${expr()};
out('${L}.global', [typeof globalThis.g${L}, 'g${L}' in globalThis]);
globalThis.dyn${L} = 5; out('${L}.dyn', typeof dyn${L});
{ function inner() { return 'block fn'; } out('${L}.blockfn', inner()); }
let shadow = 1; { let shadow = 2; out('${L}.shadow', shadow); } out('${L}.shadow2', shadow);
try { tdz; let tdz = 1; } catch (e) { err('${L}.tdz', e); }
const cst = {}; try { cst = 1; } catch (e) { err('${L}.const', e); }
var fns = []; for (const k of [1, 2, 3]) fns.push(() => k); out('${L}.forof', fns.map(f => f()));
var ks = []; for (var key in {b: 1, a: 2, 1: 3, [Symbol()]: 4}) ks.push(key); out('${L}.forin', ks);
var inh = Object.create({inherited: 1}); inh.own = 2; var ks2 = []; for (var k2 in inh) ks2.push(k2); out('${L}.forin2', ks2);
var del = {a: 1, b: 2, c: 3}, ks3 = []; for (var k3 in del) { ks3.push(k3); delete del.b; } out('${L}.forindel', ks3);`,
];

const nTests = 6 + ri(10);
const body = [];
for (let t = 0; t < nTests; t++) {
  const L = `t${t}`;
  const fam = ri(FAMILIES.length);
  let code;
  try { code = FAMILIES[fam](L); } catch (e) { code = `out('${L}', 'gen-error')`; }
  body.push(`function ${L}() {\n${code}\n}\ntry { ${L}(); } catch (e) { err('${L}.top', e); }`);
}
// A test may be repeated: a second run sees warmed-up caches and shapes left by the first.
if (chance(0.5)) body.push(`try { t${ri(nTests)}(); } catch (e) { err('again', e); }`);
body.push("out('end', __log.length);");
// Strict and sloppy mode compile differently (arguments, this, eval scope), so both are generated.
fs.writeFileSync(out, (chance(0.5) ? '"use strict";\n' : '') + PRELUDE + body.join('\n') + '\n');
