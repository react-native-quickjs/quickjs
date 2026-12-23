// Latin-1 characters whose case folding leaves Latin-1, against patterns and texts of both widths.
var out = [], pats = [/\u03bc/i, /\u0178/i, /\u00b5/i, /\u00ff/i, /\u039c/i, /[\u03bc\u0178]/i, /[\u0370-\u03ff]/i, /[^\u03bc]/i, /\u03bca?/i, /(?:\u0178|z)b?/i, /x*\u0178+/i, /^\u03bc$/i, /a|\u0178b/i, /(\u00b5)\1/i, /\u017f/i, /\u212a/i, /\u00df/i, /\u1e9e/i, /[\u0100-\u0200]/i];
['\u00b5', '\u00ff', 'xx\u00b5', '\u00b5\u00b5', '\u00b5\u03bc', 'zz\u0178b', 'aa\u00ffb', 's', 'k', '\u00df', '\u039c', 'q'].forEach(function (t) {
  out.push(pats.map(function (re) { var m = re.exec(t); return m ? m.index + '/' + m[0].length : '-'; }).join(' '));
  out.push(pats.map(function (re) { return ('ab'.repeat(120) + t).search(re); }).join(' '));
});
print(out.join('\n'));
