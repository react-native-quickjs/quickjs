// array binding patterns over arrays that change while bound, short, holey, patched and foreign iterables
var log=[]; function t(n,f){ try { log.push(n+':'+f()); } catch(e){ log.push(n+'!'+e.name); } }
t('plain',()=>{ const [a,b]=[1,2,3]; return a+b; });
t('short',()=>{ let [a,b,c]=[1]; return [a,b,c].map(String); });
t('hole',()=>{ let [a,b]=[,2]; return String(a)+b; });
t('self',()=>{ let x=[[1,2],3]; { let [a,b]=x; x=a; let [c,d]=x; return a+'|'+b+'|'+c+d; } });
t('swapvar',()=>{ var a=[1,2]; var [a,b]=a; return a+','+b; });
t('string',()=>{ const [a,b]='xy'; return a+b; });
t('null',()=>{ const [a]=null; });
t('obj',()=>{ const [a]={}; });
t('param',()=>(([a,b])=>a*b)([3,4]));
t('loop',()=>{ let s=0,g=[]; for (const [k,v] of [[1,2],[3,4]]) g.push(()=>k*v); for (const f of g) s+=f(); return s; });
t('nested',()=>{ function f(i){return i?[f(i-1),i]:0} const [p,q]=f(3); const [r,u]=p; return JSON.stringify([p,q,r,u]); });
globalThis.src=[1,2,3];
Object.defineProperty(globalThis,'gv1',{configurable:true,set(v){ src[1]='changed'; log.push('set'+v); },get(){return 0}});
t('globalset',()=>{ (0,eval)('var [gv1,gv2]=src'); return gv2; });
t('withset',()=>{ var arr=[1,2]; var o={set p(v){ arr[1]='w'; }, q:0}; return Function('arr','o','with(o){ var [p,q]=arr; } return o.q')(arr,o); });
class Sub extends Array{} t('sub',()=>{ const [a,b]=Sub.from([5,6]); return a+b; });
t('own',()=>{ const x=[1,2]; x[Symbol.iterator]=function*(){yield 'o';yield 'w'}; const [a,b]=x; return a+b; });
t('return',()=>{ let n=0; const P=Object.getPrototypeOf([][Symbol.iterator]()); P.return=()=>{n++;return{}}; const [a,b]=[1,2]; delete P.return; return a+b+'r'+n; });
t('patched',()=>{ const o=Array.prototype[Symbol.iterator]; Array.prototype[Symbol.iterator]=function*(){yield 7;yield 8}; try { const [a,b]=[1,2]; return a+b; } finally { Array.prototype[Symbol.iterator]=o; } });
function* g(){ try { yield 1; yield 2; yield 3; } finally { log.push('closed'); } } t('gen',()=>{ const [a,b]=g(); return a+b; });
print(log.join('\n'));
