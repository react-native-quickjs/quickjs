// An async generator next() promise is settled directly; an Object.prototype.then getter still sees the iterator result.
async function* g(){ yield 1; await null; yield 2; return 3; }
Object.defineProperty(Object.prototype,'then',{configurable:true,get(){ log.push('then'); return undefined; }});
var log=[];
(async()=>{ const it=g(); const a=await it.next(); const b=await it.next(); const c=await it.next(); const d=await it.next();
 delete Object.prototype.then;
 print(JSON.stringify([a,b,c,d]), log.length>0);
 try{ await g.prototype.next.call({}); }catch(e){ print(e instanceof TypeError); }
 const it2=g(); const ps=[it2.next(),it2.next(),it2.next(),it2.next()]; print(JSON.stringify(await Promise.all(ps)));
})();
