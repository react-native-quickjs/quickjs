// A cached add-transition store (this.x = v in a constructor) after the prototype chain changes: a setter or a read-only property appearing on the prototype must be honoured; overwriting or adding plain data on a prototype must not break the store.
function P() { this.a = 1; this.x = 2; this.b = 3; }
var log = [], i;
function mk() { return new P(); }
for (i = 0; i < 50; i++) mk();
log.push(JSON.stringify(mk()));
P.prototype.q = 10;                        // plain data add on the prototype
P.prototype.q = 11;                        // overwrite
for (i = 0; i < 50; i++) mk();
log.push(JSON.stringify(mk()), Object.keys(mk()).join());
var setterHits = 0;
Object.defineProperty(P.prototype, "x", { set(v) { setterHits++; }, get() { return "proto-x"; }, configurable: true });
log.push(JSON.stringify(mk()), setterHits);
delete P.prototype.x;
for (i = 0; i < 50; i++) mk();
log.push(JSON.stringify(mk()));
Object.defineProperty(P.prototype, "b", { value: "ro", writable: false, configurable: true });
var o = mk();
log.push(JSON.stringify(o), o.b);
delete P.prototype.b;
log.push(JSON.stringify(mk()));
var base = { y: 1 }, kid = Object.create(base);
function K() { this.y = 5; this.z = 6; }
K.prototype = kid;
for (i = 0; i < 50; i++) new K();
Object.defineProperty(base, "y", { set(v) { log.push("base-set"); }, configurable: true });
log.push(JSON.stringify(new K()));
Object.setPrototypeOf(kid, { set z(v) { log.push("z-set"); } });
log.push(JSON.stringify(new K()));
print(log.join("|"));
