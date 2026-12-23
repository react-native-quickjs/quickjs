// eval of a parenthesised literal that is JSON gives what the literal gives, also where JSON.parse differs from it, and what is not JSON is still a program.
const out = [];
function show(v) {
  if (typeof v === 'function') return 'function ' + v.name;
  if (typeof v !== 'object' || v === null) return Object.is(v, -0) ? '-0' : typeof v + ' ' + (typeof v === 'string' ? JSON.stringify(v) : String(v));
  const proto = Object.getPrototypeOf(v), tag = proto === Object.prototype ? '' : proto === Array.prototype ? '' : proto === null ? 'null-proto ' : 'proto ' + JSON.stringify(proto) + ' ';
  return tag + (Array.isArray(v) ? '[' + v.length + ': ' : '{') + Reflect.ownKeys(v).filter((k) => k !== 'length').map((k) => {
    const d = Object.getOwnPropertyDescriptor(v, k);
    return String(k) + (d.writable && d.enumerable && d.configurable ? '' : '!') + '=' + ('value' in d ? show(d.value) : 'accessor');
  }).join(', ') + (Array.isArray(v) ? ']' : '}');
}
function run(src) {
  const r = [];
  for (const f of [(s) => eval(s), (s) => (0, eval)(s), (s) => { 'use strict'; return eval(s); }]) {
    try { r.push(show(f(src))); } catch (e) { r.push(e.name); }
  }
  out.push(JSON.stringify(src) + ' -> ' + (r[0] === r[1] && r[1] === r[2] ? r[0] : r.join(' / ')));
}
for (const s of [
  '({"a":1,"b":[1,2,{"c":null}],"d":"x"})', '([])', '({})', ' ( { "a" : [ ] } ) ; ', '\n([1,2.5,-0,1e3,-1E-2,true,false,null,"s"])\n', '([1,2,3]);;',
  '({"b":1,"a":2,"1":3,"0":4})', '({"a":1,"a":2,"b":3,"a":4})', '({"length":1,"constructor":2,"toString":3})', '(["\\n\\t\\"\\\\\\/\\b"])', '(["\\u0041\\ud83d"])', '(["é€😀"])',
  '({"__proto__":null,"a":1})', '({"__proto__":{"x":1}})', '({"__proto__":5})', '({"\\u005f_proto__":{"y":2}})', '({"a":{"__proto__":[]}})', '({"a":"__proto__"})', '({"__proto__":1,"__proto__":2})',
  '({"a":1}).a', '([1,2,3])[1]', '([1,2,3]).length', '({"a":1}, 5)', '({"a":1}) + 1', '([1],[2])', '({"a":1})\n[2]', '([1,2])/1', '({"a":[1,2,3]}) // end', '/* c */ ({"a":1})',
  '([1,,2])', '([1,2,])', '({"a":1,})', '([,])', "({'a':1})", '({a:1})', '({"a":b1})', '({"a":function f(){}})', '({"a":1,"b":()=>2})', '({"a"(){}})', '({get "a"(){return 1}})',
  '([01])', '([1.])', '([.5])', '([+1])', '([0x10])', '([1n])', '([-1])', '([- 1])', '([1_0])', '([--1])', '([NaN])', '([undefined])', '([1e999])', '([123456789012345678901234567890])', '([0.1e1])', '([-])',
  '(["a\tb"])', '(["a\nb"])', '(["a\\x41"])', '(["a\\\nb"])', '(["\u2028"])', '\u00a0([1])', '([1]\u00a0)', '\ufeff([1])', '\v([1])',
  '([1]', '([1)', '({"a":1}', '({"a"})', '({"a":})', '(["a)', '([1] 2)', '([1]))', '(', '()', '([', '({', '([1])\0', '([1\0])', '("a")', '(1)', '(null)', '[1,2]', '{"a":1}', '"\\',
]) run(s);
// each evaluation makes new objects, and keys and strings are like those of any other object
const text = '({"list":[{"tag":"one","n":1},{"tag":"two","n":2}],"k":{"tag":"three"}})';
const x = eval(text), y = eval(text);
x.list[0].tag += '!'; x.list.push(3); delete x.k;
out.push(show(x), show(y), String(x.list !== y.list), Object.keys(y).join());
// what the program around has changed does not reach a literal
Object.defineProperty(Object.prototype, 'trap', { set() { throw new Error('setter ran'); }, configurable: true });
Object.defineProperty(Array.prototype, '0', { set() { throw new Error('setter ran'); }, configurable: true });
const saved = JSON.parse; JSON.parse = () => 'replaced';
out.push(show(eval('({"trap":1,"q":[7]})')));
JSON.parse = saved; delete Object.prototype.trap; delete Array.prototype[0];
let deep = '1'; for (let i = 0; i < 200; i++) deep = i & 1 ? '[' + deep + ']' : '{"a":' + deep + '}';
let d = eval('(' + deep + ')'), n = 0; while (typeof d === 'object') { d = Array.isArray(d) ? d[0] : d.a; n++; }
out.push('deep ' + n + ' ' + d);
const big = '([' + Array.from({ length: 5000 }, (_, i) => '{"id":' + i + ',"name":"n' + (i % 50) + '","v":' + i / 8 + '}').join() + '])';
out.push('big ' + eval(big).reduce((s, o) => s + o.id + o.name.length + o.v, 0));
{ const eval = (s) => 'mine ' + s; out.push(eval('([1])')); }
print(out.join('\n'));
