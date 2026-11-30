// A call made inside an inlined callee (a task's run calls the scheduler's queue, whose copy is expanded there, and queue calls the block's add, which itself calls): the
// nested call runs through add's inline copy with the out-of-line call as the copy's fallback. add has side effects (it links the packet and counts),
// so the call must run exactly once whichever path takes it.
const out = typeof print === "function" ? print : console.log;
out((function () {
  function Packet(id, v) { this.id = id; this.v = v; this.link = null; }
  function Block(pri) { this.pri = pri; this.queue = null; this.adds = 0; this.marks = 0; }
  Block.prototype.mark = function () { this.marks++; };
  Block.prototype.add = function (cur, p) {
    this.adds++;
    if (this.queue === null) {
      this.queue = p;
      this.mark();
      if (this.pri > cur.pri) return this;
      return cur;
    }
    p.link = this.queue;
    this.queue = p;
    return cur;
  };
  function Scheduler() { this.blocks = [new Block(1), new Block(5)]; this.cur = this.blocks[0]; this.count = 0; }
  Scheduler.prototype.queue = function (p) {
    const t = this.blocks[p.id];
    if (t == null) return t;
    this.count++;
    p.link = null;
    return t.add(this.cur, p);
  };
  function Sender(s, id) { this.s = s; this.id = id; this.sent = 0; }
  Sender.prototype.run = function (k) {
    this.sent++;
    return this.s.queue(new Packet(this.id, k));
  };
  function main(n) {
    const s = new Scheduler();
    const a = new Sender(s, 0), b = new Sender(s, 1);
    let hi = 0;
    for (let i = 0; i < n; i++) {
      const r = (i & 1) ? a.run(i) : b.run(i);
      if (r.pri === 5) hi++;
      if ((i & 15) === 15) { s.blocks[0].queue = null; s.blocks[1].queue = null; }
    }
    return [hi, s.count, s.blocks[0].adds, s.blocks[1].adds, s.blocks[0].marks, s.blocks[1].marks, a.sent, b.sent];
  }
  return main(100000);
})());
