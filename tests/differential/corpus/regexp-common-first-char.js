// A pattern whose first character is a common one in the text: the scan looks at the sets of several characters before it calls the matcher.
var out = [], s = 7, i, t, big = '';
function rnd(n) { s = (s * 1103515245 + 12345) & 0x7fffffff; return (s >> 8) % n; }
for (i = 0; i < 6000; i++) big += 'acgt'[rnd(4)];
var texts = [big, big.toUpperCase() + 'tttaccct', 'a'.repeat(400) + 'aggt', 'ab'.repeat(200) + 'a', big.slice(0, 500) + '\u0178' + big.slice(500, 900), '\u00b5\u00ff'.repeat(200) + '\u00ffs\u00b5'];
var pats = [/agggtaaa|tttaccct/ig, /[cgt]gggta|ttta[acg]c/g, /a[act]g|tt/g, /ag{2,3}t|c(?=gg)g/g, /a(?!c)g(t|c)*a/g, /(?:a|b)+a$/g, /ab(?:ab){3}/g, /a?gt|at/g, /\bagg|a\Bc.t/g, /(?<=a)a(?<!cc)gg/g,
  /(a)\1gg/g, /\u00ffs|\u00ff\u03bc/ig, /\u0178\u00b5s?/ig, /[^c]a[^g]\w\S/g, /aaaaaaaaaaaa(g+)t/g, /a[^]{3}\s?c/g, /a|^$/g];
for (t of texts) for (var re of pats) {
  var n = 0, h = 0, m; re.lastIndex = 0;
  while ((m = re.exec(t)) && n < 5000) { n++; h = (h * 31 + m.index * 3 + m[0].length + m.length) | 0; if (!m[0]) re.lastIndex++; }
  out.push(n + ':' + h);
}
print(out.join('\n'));
