// Work of a few kinds: objects, arrays, calls, strings and a regular expression.
(function () {
  function Vec(x, y) { this.x = x; this.y = y; }
  Vec.prototype.add = function (o) { return new Vec(this.x + o.x, this.y + o.y); };
  Vec.prototype.len2 = function () { return this.x * this.x + this.y * this.y; };
  function sum(a) { let s = 0; for (let i = 0; i < a.length; i++) s += a[i]; return s; }
  function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
  function word(s) { return s.replace(/[aeiou]+/g, '-').length; }
  function work(rounds) {
    let v = new Vec(0, 0), n = 0;
    const d = new Vec(1, 2), a = [];
    for (let i = 0; i < 100; i++) a.push(i);
    for (let r = 0; r < rounds; r++) {
      v = v.add(d);
      n += v.len2() % 7 + sum(a) + word('a quick brown fox');
    }
    return n + fib(18);
  }
  // Runs only while the app is open.
  function area(b) { return b.w * b.h + (b.d ? b.d : 0); }
  globalThis.tick = function () {
    let n = 0;
    for (let i = 0; i < 3000; i++) n += area({ w: i, h: 2 });
    globalThis.ticked = n;
  };
  globalThis.result = String(work(20000));
})();
