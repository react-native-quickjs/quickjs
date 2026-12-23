// TZ=America/New_York
// The fields of dates read in turn, in local time and in UTC, with dates that change between the reads.
var out = [], h = 0, a = new Date(2007, 0, 1, 1, 11, 11), b = new Date(2107, 11, 31, 23, 59, 59, 999), i;
function all(d) { return [d.getFullYear(), d.getMonth(), d.getDate(), d.getDay(), d.getHours(), d.getMinutes(), d.getSeconds(), d.getMilliseconds(), d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate(), d.getUTCDay(), d.getUTCHours(), d.getUTCMinutes(), d.getUTCSeconds(), d.getUTCMilliseconds(), d.getTimezoneOffset()]; }
for (i = 0; i < 3000; i++) { all(a).concat(all(b)).forEach(function (x) { h = (h * 31 + x) | 0; }); h = (h * 31 + a.getDate() * 7 + b.getDate()) | 0; a.setTime(a.getTime() + 84266956); b.setDate(b.getDate() - 17); }
out.push(h, all(a).join(), all(b).join(), new Date(0).getUTCDate(), all(new Date(NaN)).join(), all(new Date(0)).join(), all(new Date(8.64e15)).join());
b = new Date(NaN); b.setFullYear(2001); out.push(all(b).join()); b = new Date(NaN); b.setHours(3); out.push(all(b).join()); out.push(a.toISOString(), new Date(-8.64e15).toISOString());
print(out.join('\n'));
