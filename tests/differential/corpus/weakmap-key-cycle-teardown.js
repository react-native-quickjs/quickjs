/*
 * Differential corpus: plain objects in a cycle that are each the key of a
 * WeakMap they also hold, found garbage in the same collection as that WeakMap.
 *
 * A collection that takes a plain object's edges out of the counts must also
 * free it without releasing them. Whether an object is plain also depends on
 * whether it is a weak key, and freeing the WeakMap first clears that, so the
 * free has to follow what the scan did, not what the object looks like by then.
 * Otherwise the function every object points to keeps references it should have
 * lost, and the runtime finds it still alive at teardown. Short loops do not
 * reach a collection with this shape; the regression is an abort after the line.
 */
function live() { return 1; }
var held = 0;
for (var i = 0; i < 20000; i++) {
  var a = { f: live };
  a.self = a;
  var wm = new WeakMap();
  wm.set(a, i);
  a.wm = wm;
  var c = { a: a };
  c.c = c;
  held += c.a.f();
}
print(held);
