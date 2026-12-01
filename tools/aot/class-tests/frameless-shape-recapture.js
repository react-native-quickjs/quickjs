// A frameless body's group shapes are re-read from the cells after an exit at one of the group's sites: shapes met in a passing
// phase do not make every later call exit until the function is switched off. The profile sees every phase, so the body covers each
// shape and takes no exit; what holds is that rd stays compiled (off=0) and the output equals the interpreter's.
// expect: fn=rd enters>0 off=0
// groups-shape. After warm-up the object's shape changes between two reads of o.x: a
// callee adds a property (a new shape), a getter shadows nothing but the receiver set
// changes, and a differently-shaped object arrives. Every read after a safepoint must
// re-test the shape; the output must equal the interpreter's.
function mut(o) { o.q = 5; }
function rd(o) {
  var a = o.x;
  mut(o);
  var b = o.x;
  return (a * 3 + b + o.y) | 0;
}
var acc = 0, w, o;
for (w = 0; w < 400; w++) { o = { x: w, y: 2 }; acc = (acc + rd(o)) | 0; }
for (w = 0; w < 40; w++) { o = { y: 2, x: w }; acc = (acc + rd(o)) | 0; }   // another shape
for (w = 0; w < 40; w++) { o = { x: w, y: 2, z: 1 }; acc = (acc + rd(o)) | 0; }
for (w = 0; w < 400; w++) { o = { x: w, y: 2 }; acc = (acc + rd(o)) | 0; }
print(acc);
