// TZ=Australia/Lord_Howe
// The offset of local time is kept for a while: walks over many days and over the
// changes of offset of a year, both ways, and the times around 1970 and at the ends.
var out = [], h = 0, t, d, i;
function add(x) { h = (h * 31 + x) | 0; }
for (t = Date.UTC(1995, 0, 1); t < Date.UTC(1997, 0, 1); t += 1799e3) { d = new Date(t); add(d.getTimezoneOffset()); add(d.getHours() * 60 + d.getMinutes()); }
out.push(h);
for (t = Date.UTC(2031, 0, 1); t > Date.UTC(2029, 0, 1); t -= 7201e3) { d = new Date(t); add(d.getTimezoneOffset()); add(+new Date(d.getFullYear(), d.getMonth(), d.getDate(), d.getHours(), d.getMinutes()) % 1e9 | 0); }
out.push(h);
for (t of [0, -1, -999, -1000, 1000, 259199999, 259200000, -259200000, -259200001]) { d = new Date(t); out.push([d.getHours(), d.getMinutes(), d.getSeconds(), d.getDate()].join()); }
for (t of [8.64e15, 8.64e15 - 1]) { d = new Date(t); out.push(d.getTimezoneOffset() + ' ' + d.getMinutes()); }
out.push(+new Date(1e6, 0), +new Date(-1e6, 0), +new Date(NaN, 1), new Date(NaN).getTimezoneOffset());
// the days of the changes, built from local fields: skipped and repeated times
for (const [y, m, day] of [[2030, 3, 7], [2030, 9, 6], [2005, 2, 27], [2005, 9, 30], [1995, 9, 29]])
  for (i = -4; i < 30; i++) { d = new Date(y, m, day, i, 30); out.push(+d + ' ' + d.getHours()); d.setHours(i + 1); out.push(+d); }
print(out.join('\n'));
