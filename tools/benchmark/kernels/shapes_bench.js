/*
 * shapes_bench.js -- kernels written the way React's reconciler is written: constructor functions that
 * assign two dozen fields, trees walked through child/sibling/return pointers, mutual recursion through
 * `switch (tag)`, try/catch and try/finally around calls, `arguments`, for-in copies over props objects of
 * many shapes, module-level variables read by every function, hook lists, value stacks.
 *
 * compiler_bench.js isolates one language shape at a time; the headless React rows mix everything, so a
 * ratio against another engine does not say which mechanism costs. Each kernel here is one mechanism with
 * the shape of the real code, so the ratio of two engines on it names the mechanism.
 *
 * Same rules and output as compiler_bench.js: a fixed amount of work per call, a checksum asserted at two
 * sizes, no state carried from one call to the next, `##CB2## name ms n sum score inner span` per kernel.
 * The file also runs under node (V8) unchanged; only `print` and `Date.now` are needed.
 */

var CB_REPS = 3;          /* repetitions of the timed region; the minimum is reported */
var CB_SCALE = 3;         /* multiplies every kernel's iteration count */
var CB_TARGET_MS = 100;   /* a timed region spans at least this */
var CB_CALIBRATE = 0;     /* 1 = print a CB_INNER table */
var CB_FILTER = "";       /* substring; "" runs everything */

/* name -> inner repeat count, baked (both engines must use the same value) */
var CB_INNER = {"eq.loose_mixed":1,"eq.strict_objstr":2,"call.method_builtin":3,"call.apply_spread":2,"local.captured_field":4,"conv.computed_keys":1,"iter.for_of_mixed":24,"parse.html":24,"parse.expr":20,"fiber.alloc":1,"fiber.clone_alt":8,"fiber.bubble":2,"tree.walk_iter":7,"tree.commit_rec":11,"tree.commit_try":12,"reconcile.array":7,"reconcile.map":6,"call.try_finally_var":8,"call.try_catch":1,"call.arguments":2,"call.deep_chain":6,"call.method_mega":3,"call.callbacks":58,"call.bound":16,"call.fn_call_apply":13,"exc.throw_depth":1,"props.forin_copy":1,"props.create_element":1,"props.shallow_equal":2,"props.diff":1,"props.assign":1,"props.spread":1,"shape.mega_named":2,"shape.mega_keyed":2,"alloc.element":1,"class.instance":8,"hooks.list":3,"var.module_state":8,"stack.push_pop":3,"bits.lanes":4,"tag.typeof_dispatch":4,"chain.get_field":4,"call.method_shapes":1,"class.this_fields":6,"private.fields":3,"put.field_shapes":2,"eq.string_content":3,"keys.to_propkey":1,"iter.protocol":3,"regexp.exec":2,"json.walk":1,"arith.float_mix":10,"sched.tasks":2,"eq.loose_null_int":4,"constraint.virtual":3,"hashmap.class":6,"private.vec":6,"put.computed":2,"interp.basic":1,"bigint.mulmod":4,"keys.dynamic":1,"str.build_cmp":2,"hash.consts":2,"math.3d":3,"lex.generator":1,"keys.compound":1,"hashmap.java":2};

var results = [];
var failures = [];
var warns = [];

function now() { return Date.now(); }

function bench(name, fn, n, check) {
  if (CB_FILTER && name.indexOf(CB_FILTER) < 0) return;
  n = Math.max(1, (n * CB_SCALE) | 0);
  var small = fn((n / 8) | 0 || 1);
  var full = fn(n);
  if (!check(full, small)) {
    failures.push(name + ": checksum full=" + full + " small=" + small);
    results.push({ name: name, ms: -1, n: n, sum: full, inner: 0, bad: true });
    return;
  }
  fn(n);
  fn(n);
  var inner = CB_INNER[name] | 0;
  if (inner < 1) {
    var pr = 1, pd = 0;
    for (;;) {
      var pt = now();
      for (var pq = 0; pq < pr; pq++) fn(n);
      pd = now() - pt;
      if (pd >= 25 || pr >= 8192) break;
      pr = pr * 2;
    }
    var per = pd / pr;
    inner = per > 0 ? Math.ceil(CB_TARGET_MS / per) : 1;
    if (inner < 1) inner = 1;
    if (inner > 8192) inner = 8192;
    if (!CB_CALIBRATE) warns.push(name + " not in CB_INNER, auto inner=" + inner);
  }
  var best = Infinity, sum = full, q, r, t0, dt;
  for (r = 0; r < CB_REPS; r++) {
    t0 = now();
    for (q = 0; q < inner; q++) sum = fn(n);
    dt = now() - t0;
    if (dt < best) best = dt;
  }
  if (sum !== full) {
    failures.push(name + ": NOT REPEATABLE -- checksum drifted across the timed region (" + full + " -> " + sum + ")");
    results.push({ name: name, ms: -1, n: n, sum: sum, inner: inner, bad: true });
    return;
  }
  results.push({ name: name, ms: best / inner, n: n, sum: sum, inner: inner, span: best, bad: false });
}

function linear(full, small) { return isFinite(full) && isFinite(small) && full !== small; }

/* ------------------------------------------------------------------ *
 * Shared pieces: the fiber, the element, the tree.
 * ------------------------------------------------------------------ */

var REACT_ELEMENT_TYPE = Symbol.for("react.transitional.element");
var hasOwn = Object.prototype.hasOwnProperty;

function FiberNode(tag, pendingProps, key, mode) {
  this.tag = tag;
  this.key = key;
  this.elementType = null;
  this.type = null;
  this.stateNode = null;
  this.return = null;
  this.child = null;
  this.sibling = null;
  this.index = 0;
  this.ref = null;
  this.refCleanup = null;
  this.pendingProps = pendingProps;
  this.memoizedProps = null;
  this.updateQueue = null;
  this.memoizedState = null;
  this.dependencies = null;
  this.mode = mode;
  this.flags = 0;
  this.subtreeFlags = 0;
  this.deletions = null;
  this.lanes = 0;
  this.childLanes = 0;
  this.alternate = null;
}

function createFiber(tag, pendingProps, key, mode) {
  return new FiberNode(tag, pendingProps, key, mode);
}

function createWorkInProgress(current, pendingProps) {
  var workInProgress = current.alternate;
  if (workInProgress === null) {
    workInProgress = createFiber(current.tag, pendingProps, current.key, current.mode);
    workInProgress.elementType = current.elementType;
    workInProgress.type = current.type;
    workInProgress.stateNode = current.stateNode;
    workInProgress.alternate = current;
    current.alternate = workInProgress;
  } else {
    workInProgress.pendingProps = pendingProps;
    workInProgress.type = current.type;
    workInProgress.flags = 0;
    workInProgress.subtreeFlags = 0;
    workInProgress.deletions = null;
  }
  workInProgress.flags = current.flags & 65011712;
  workInProgress.childLanes = current.childLanes;
  workInProgress.lanes = current.lanes;
  workInProgress.child = current.child;
  workInProgress.memoizedProps = current.memoizedProps;
  workInProgress.memoizedState = current.memoizedState;
  workInProgress.updateQueue = current.updateQueue;
  pendingProps = current.dependencies;
  workInProgress.dependencies =
    pendingProps === null ? null : { lanes: pendingProps.lanes, firstContext: pendingProps.firstContext };
  workInProgress.sibling = current.sibling;
  workInProgress.index = current.index;
  workInProgress.ref = current.ref;
  workInProgress.refCleanup = current.refCleanup;
  return workInProgress;
}

function ReactElement(type, key, props) {
  return { $$typeof: REACT_ELEMENT_TYPE, type: type, key: key, ref: null, props: props, _owner: null };
}

/* a tree of fibers: `fanout` children per node down to `depth` levels */
function buildTree(depth, fanout) {
  var root = createFiber(0, null, null, 3);
  var level = [root], next, i, j, p, c, seq = 0, count = 1;
  for (i = 0; i < depth; i++) {
    next = [];
    for (j = 0; j < level.length; j++) {
      p = level[j];
      var prev = null;
      for (var k = 0; k < fanout; k++) {
        seq++;
        c = createFiber((seq * 7) % 5, null, "k" + k, 3);
        c.return = p;
        c.index = k;
        c.flags = (seq & 3) === 0 ? 4 : (seq & 3) === 1 ? 2 : 0;
        c.lanes = 1 << (seq & 7);
        c.pendingProps = { id: seq };
        c.memoizedProps = c.pendingProps;
        if (prev === null) p.child = c; else prev.sibling = c;
        prev = c;
        next.push(c);
        count++;
      }
    }
    level = next;
  }
  root.count = count;
  return root;
}

/* ------------------------------------------------------------------ *
 * fiber: allocation, clone through the alternate, bubbling flags.
 * ------------------------------------------------------------------ */

function k_fiber_alloc(n) {
  var ring = [], i, h = 0, f, g;
  for (i = 0; i < 64; i++) ring.push(null);
  for (i = 0; i < n; i++) {
    f = new FiberNode(i & 7, null, null, 3);
    g = ring[(i + 1) & 63];
    f.return = g;
    f.flags = i & 15;
    ring[i & 63] = f;
    h = (h * 31 + f.tag + f.flags) | 0;
  }
  return h;
}

function k_fiber_clone_alt(n) {
  var pool = [], i, h = 0, cur, wip, props;
  for (i = 0; i < 128; i++) {
    cur = createFiber(i & 3, { id: i }, "k" + i, 3);
    cur.elementType = k_fiber_clone_alt;
    cur.type = k_fiber_clone_alt;
    cur.memoizedProps = cur.pendingProps;
    cur.index = i;
    cur.lanes = 1 << (i & 7);
    if ((i & 3) === 0) cur.dependencies = { lanes: 2, firstContext: null };
    pool.push(cur);
  }
  for (i = 0; i < n; i++) {
    cur = pool[i & 127];
    props = { id: i, c: 1 };
    wip = createWorkInProgress(cur, props);
    wip.index = i & 127;
    wip.sibling = null;
    pool[i & 127] = wip;
    h = (h * 31 + wip.flags + wip.index + wip.lanes) | 0;
  }
  return h;
}

function bubbleProperties(completedWork) {
  var didBailout = completedWork.alternate !== null && completedWork.alternate.child === completedWork.child;
  var newChildLanes = 0, subtreeFlags = 0;
  if (!didBailout) {
    var child = completedWork.child;
    while (child !== null) {
      newChildLanes |= child.lanes | child.childLanes;
      subtreeFlags |= child.subtreeFlags;
      subtreeFlags |= child.flags;
      child.return = completedWork;
      child = child.sibling;
    }
    completedWork.subtreeFlags |= subtreeFlags;
  } else {
    child = completedWork.child;
    while (child !== null) {
      newChildLanes |= child.lanes | child.childLanes;
      subtreeFlags |= child.subtreeFlags & 65011712;
      subtreeFlags |= child.flags & 65011712;
      child.return = completedWork;
      child = child.sibling;
    }
    completedWork.subtreeFlags |= subtreeFlags;
  }
  completedWork.childLanes = newChildLanes;
  return didBailout;
}

function k_fiber_bubble(n) {
  var parents = [], i, j, p, c, prev, h = 0;
  for (i = 0; i < 256; i++) {
    p = createFiber(0, null, null, 3);
    prev = null;
    for (j = 0; j < 6; j++) {
      c = createFiber(1, null, null, 3);
      c.flags = (i + j) & 31;
      c.lanes = 1 << ((i + j) & 7);
      c.subtreeFlags = (i * j) & 15;
      if (prev === null) p.child = c; else prev.sibling = c;
      prev = c;
    }
    parents.push(p);
  }
  for (i = 0; i < n; i++) {
    p = parents[i & 255];
    bubbleProperties(p);
    h = (h * 31 + p.subtreeFlags + p.childLanes) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * tree: the work loop and the commit walk.
 * ------------------------------------------------------------------ */

var workInProgress = null;
var acc = 0;
var bailouts = 0;

function beginWork(wip) {
  switch (wip.tag) {
    case 0:
      wip.flags |= 1;
      return wip.child;
    case 1:
      wip.lanes = wip.lanes & 255;
      if (wip.pendingProps === wip.memoizedProps) bailouts++;
      return wip.child;
    case 2:
      acc = (acc + wip.index) | 0;
      return wip.child;
    case 3:
      wip.memoizedState = wip.pendingProps;
      return wip.child;
    default:
      return wip.child;
  }
}

function completeWork(wip) {
  switch (wip.tag) {
    case 0:
    case 1:
      bubbleProperties(wip);
      acc = (acc + wip.subtreeFlags) | 0;
      break;
    case 2:
      acc = (acc ^ wip.lanes) | 0;
      break;
    default:
      acc = (acc + 1) | 0;
  }
}

function completeUnitOfWork(unitOfWork) {
  var completedWork = unitOfWork;
  do {
    var returnFiber = completedWork.return;
    completeWork(completedWork);
    var siblingFiber = completedWork.sibling;
    if (siblingFiber !== null) {
      workInProgress = siblingFiber;
      return;
    }
    completedWork = returnFiber;
    workInProgress = completedWork;
  } while (completedWork !== null);
}

function performUnitOfWork(unitOfWork) {
  var next = beginWork(unitOfWork);
  unitOfWork.memoizedProps = unitOfWork.pendingProps;
  if (next === null) completeUnitOfWork(unitOfWork);
  else workInProgress = next;
}

function workLoopSync() {
  while (workInProgress !== null) performUnitOfWork(workInProgress);
}

function k_tree_walk_iter(n) {
  var root = buildTree(5, 4);
  var passes = ((n / root.count) | 0) + 1, i;
  acc = 0;
  bailouts = 0;
  for (i = 0; i < passes; i++) {
    workInProgress = root;
    workLoopSync();
  }
  return (acc + bailouts * 3) | 0;
}

function recursivelyTraverseMutationEffects(parentFiber) {
  var child = parentFiber.child;
  while (child !== null) {
    commitMutationEffectsOnFiber(child);
    child = child.sibling;
  }
}

function commitReconciliationEffects(finishedWork) {
  var flags = finishedWork.flags;
  if (flags & 2) {
    acc = (acc + finishedWork.index) | 0;
    finishedWork.flags &= -3;
  }
}

function commitMutationEffectsOnFiber(finishedWork) {
  var flags = finishedWork.flags;
  switch (finishedWork.tag) {
    case 0:
    case 1:
      recursivelyTraverseMutationEffects(finishedWork);
      commitReconciliationEffects(finishedWork);
      if (flags & 4) acc = (acc + 1) | 0;
      break;
    case 2:
      recursivelyTraverseMutationEffects(finishedWork);
      if (flags & 4) acc = (acc ^ finishedWork.lanes) | 0;
      break;
    case 3:
      recursivelyTraverseMutationEffects(finishedWork);
      commitReconciliationEffects(finishedWork);
      break;
    default:
      recursivelyTraverseMutationEffects(finishedWork);
  }
}

function k_tree_commit_rec(n) {
  var root = buildTree(5, 4);
  var passes = ((n / root.count) | 0) + 1, i;
  acc = 0;
  for (i = 0; i < passes; i++) commitMutationEffectsOnFiber(root);
  return acc;
}

function commitTry(finishedWork) {
  var flags = finishedWork.flags;
  var current = finishedWork.alternate;
  var instance = finishedWork.stateNode;
  var newProps = finishedWork.memoizedProps;
  var oldProps = current !== null ? current.memoizedProps : newProps;
  var type = finishedWork.type;
  var payload = finishedWork.updateQueue;
  var a = 0, b = 0, c = 0;
  try {
    if (flags & 4) {
      a = newProps !== null && newProps !== undefined ? newProps.id : 0;
      b = oldProps !== null && oldProps !== undefined ? oldProps.id : 0;
      if (payload !== null) c = 1;
      acc = (acc + a - b + c) | 0;
    }
    if (instance !== null) acc = (acc + 7) | 0;
    if (type !== null) acc = (acc + 11) | 0;
  } catch (error) {
    acc = (acc - 1) | 0;
  }
}

function recursivelyTraverseTry(parentFiber) {
  var child = parentFiber.child;
  while (child !== null) {
    commitTryOnFiber(child);
    child = child.sibling;
  }
}

function commitTryOnFiber(finishedWork) {
  recursivelyTraverseTry(finishedWork);
  switch (finishedWork.tag) {
    case 0:
    case 1:
    case 3:
      commitTry(finishedWork);
      break;
    case 2:
      if (finishedWork.flags & 2) acc = (acc + 2) | 0;
      break;
  }
}

function k_tree_commit_try(n) {
  var root = buildTree(5, 4);
  var passes = ((n / root.count) | 0) + 1, i;
  acc = 0;
  for (i = 0; i < passes; i++) commitTryOnFiber(root);
  return acc;
}

/* ------------------------------------------------------------------ *
 * reconcile: reconcileChildrenArray and the keyed Map.
 * ------------------------------------------------------------------ */

function Comp() {}

function createFiberFromElement(element, returnFiber) {
  var fiber = createFiber(2, element.props, element.key, 3);
  fiber.elementType = element.type;
  fiber.type = element.type;
  fiber.return = returnFiber;
  return fiber;
}

function useFiber(fiber, pendingProps) {
  var clone = createWorkInProgress(fiber, pendingProps);
  clone.index = 0;
  clone.sibling = null;
  return clone;
}

function updateElement(returnFiber, current, element) {
  var elementType = element.type;
  if (current !== null) {
    if (current.elementType === elementType) {
      var existing = useFiber(current, element.props);
      existing.ref = element.ref;
      existing.return = returnFiber;
      return existing;
    }
  }
  return createFiberFromElement(element, returnFiber);
}

function updateSlot(returnFiber, oldFiber, newChild) {
  var key = oldFiber !== null ? oldFiber.key : null;
  if (typeof newChild === "object" && newChild !== null) {
    if (newChild.$$typeof === REACT_ELEMENT_TYPE) {
      if (newChild.key === key) return updateElement(returnFiber, oldFiber, newChild);
      return null;
    }
  }
  return null;
}

function placeChild(newFiber, lastPlacedIndex, newIndex) {
  newFiber.index = newIndex;
  var current = newFiber.alternate;
  if (current !== null) {
    var oldIndex = current.index;
    if (oldIndex < lastPlacedIndex) {
      newFiber.flags |= 67108866;
      return lastPlacedIndex;
    }
    return oldIndex;
  }
  newFiber.flags |= 67108866;
  return lastPlacedIndex;
}

function reconcileChildrenArray(returnFiber, currentFirstChild, newChildren) {
  var resultingFirstChild = null, previousNewFiber = null, oldFiber = currentFirstChild;
  var lastPlacedIndex = 0, newIdx = 0, nextOldFiber = null;
  for (; oldFiber !== null && newIdx < newChildren.length; newIdx++) {
    if (oldFiber.index > newIdx) {
      nextOldFiber = oldFiber;
      oldFiber = null;
    } else nextOldFiber = oldFiber.sibling;
    var newFiber = updateSlot(returnFiber, oldFiber, newChildren[newIdx]);
    if (newFiber === null) {
      if (oldFiber === null) oldFiber = nextOldFiber;
      break;
    }
    lastPlacedIndex = placeChild(newFiber, lastPlacedIndex, newIdx);
    if (previousNewFiber === null) resultingFirstChild = newFiber;
    else previousNewFiber.sibling = newFiber;
    previousNewFiber = newFiber;
    oldFiber = nextOldFiber;
  }
  return resultingFirstChild;
}

function k_reconcile_array(n) {
  var parent = createFiber(0, null, null, 3), keys = [], elements = [], i, j, h = 0, first;
  var COUNT = 24;
  for (i = 0; i < COUNT; i++) keys.push("k" + i);
  for (j = 0; j < 4; j++) {
    var list = [];
    for (i = 0; i < COUNT; i++) list.push(ReactElement(Comp, keys[i], { id: i + j * 100 }));
    elements.push(list);
  }
  /* mount: the first list as the current children */
  var prev = null;
  parent.child = null;
  for (i = 0; i < COUNT; i++) {
    var f = createFiberFromElement(elements[0][i], parent);
    f.index = i;
    f.memoizedProps = f.pendingProps;
    if (prev === null) parent.child = f; else prev.sibling = f;
    prev = f;
  }
  var passes = ((n / COUNT) | 0) + 1;
  for (i = 0; i < passes; i++) {
    first = reconcileChildrenArray(parent, parent.child, elements[i & 3]);
    parent.child = first;
    h = (h * 31 + first.index + first.flags + first.pendingProps.id) | 0;
  }
  return h;
}

function k_reconcile_map(n) {
  var COUNT = 32, keys = [], fibers = [], i, j, h = 0, passes = ((n / COUNT) | 0) + 1;
  for (i = 0; i < COUNT; i++) {
    keys.push("k" + i);
    var f = createFiber(2, null, keys[i], 3);
    f.index = i;
    fibers.push(f);
  }
  var order = [];
  for (i = 0; i < COUNT; i++) order.push((i * 7) % COUNT);
  for (j = 0; j < passes; j++) {
    var existingChildren = new Map();
    for (i = 0; i < COUNT; i++) {
      var child = fibers[i];
      if (child.key !== null) existingChildren.set(child.key, child);
      else existingChildren.set(child.index, child);
    }
    for (i = 0; i < COUNT; i++) {
      var key = keys[order[i]];
      var matched = existingChildren.get(key);
      if (matched !== undefined) {
        existingChildren.delete(key);
        matched.index = i;
        h = (h * 31 + matched.index) | 0;
      }
    }
    h = (h + existingChildren.size) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * call: wrappers with try, arguments, small chains, receivers of many shapes.
 * ------------------------------------------------------------------ */

var executionContext = 0;

function renderWork(fiber, i) {
  return (fiber.lanes + i + executionContext) | 0;
}

function performWork(fiber, i) {
  var prevExecutionContext = executionContext;
  executionContext |= 2;
  try {
    return renderWork(fiber, i);
  } finally {
    executionContext = prevExecutionContext;
  }
}

function k_call_try_finally_var(n) {
  var fiber = createFiber(0, null, null, 3), i, h = 0;
  fiber.lanes = 5;
  executionContext = 0;
  for (i = 0; i < n; i++) h = (h * 31 + performWork(fiber, i)) | 0;
  return (h + executionContext) | 0;
}

function mayThrow(i) {
  if ((i & 63) === 63) throw new Error("e");
  return i * 3;
}

function guarded(i) {
  try {
    return mayThrow(i) + 1;
  } catch (e) {
    return -1;
  }
}

function k_call_try_catch(n) {
  var i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + guarded(i)) | 0;
  return h;
}

function argsLen(a, b) {
  var len = arguments.length - 2, s = 0, i;
  if (len === 1) s = arguments[2];
  else if (len > 1) for (i = 0; i < len; i++) s += arguments[i + 2];
  return s + a + b;
}

function k_call_arguments(n) {
  var i, h = 0;
  for (i = 0; i < n; i++) {
    h = (h * 31 + argsLen(i, 1) + argsLen(i, 2, 3) + argsLen(i, 2, 3, 4, 5)) | 0;
  }
  return h;
}

function cc6(o, x) { return x + o.v; }
function cc5(o, x) { return cc6(o, x + 1) + o.k; }
function cc4(o, x) { var r = cc5(o, x); return r > 1000000 ? r - 1000000 : r; }
function cc3(o, x) { return cc4(o, x ^ 5) + 1; }
function cc2(o, x) { return cc3(o, x + 2); }
function cc1(o, x) { return cc2(o, x) + o.v; }

function k_call_deep_chain(n) {
  var o = { v: 3, k: 4 }, i, h = 0;
  for (i = 0; i < n; i++) h = (h * 31 + cc1(o, i & 1023)) | 0;
  return h;
}

function mkClass(extra) {
  function C(a) { this.a = a; this.pad = extra; }
  C.prototype.render = function (i) { return this.a + i + extra; };
  return C;
}

function k_call_method_mega(n) {
  var classes = [], objs = [], i, h = 0;
  for (i = 0; i < 6; i++) classes.push(mkClass(i * 3 + 1));
  for (i = 0; i < 6; i++) {
    var o = new classes[i](i);
    if (i & 1) o["x" + i] = i;
    objs.push(o);
  }
  for (i = 0; i < n; i++) h = (h * 31 + objs[i % 6].render(i)) | 0;
  return h;
}

function k_call_callbacks(n) {
  var arr = [], i, h = 0, limit = 0, total, passes = ((n / 64) | 0) + 1;
  for (i = 0; i < 64; i++) arr.push(i * 3 + 1);
  for (i = 0; i < passes; i++) {
    limit = i & 15;
    if (arr.every(function (x) { return x >= limit; })) h = (h + 1) | 0;
    if (arr.some(function (x) { return x === limit * 3 + 1000; })) h = (h + 2) | 0;
    total = arr.reduce(function (s, x) { return (s + x + limit) | 0; }, 0);
    arr.forEach(function (x) { h = (h + (x & limit)) | 0; });
    h = (h * 31 + total) | 0;
  }
  return h;
}

function dispatchSetState(fiber, queue, action) {
  queue.pending = action;
  fiber.lanes = (fiber.lanes + action) | 0;
  return fiber.lanes;
}

function k_call_bound(n) {
  var fiber = createFiber(0, null, null, 3), queue = { pending: 0 }, i, h = 0, d;
  for (i = 0; i < n; i++) {
    d = dispatchSetState.bind(null, fiber, queue);
    h = (h * 31 + d(i & 7)) | 0;
  }
  return h;
}

function targetFn(a, b) { return (a * 3 + b + (this === null ? 0 : this.k)) | 0; }

function fwdCall(a, b) { return targetFn.call(this, a, b); }
function fwdApply() { return targetFn.apply(this, arguments); }

function k_call_fn_call_apply(n) {
  var self = { k: 5, fwdCall: fwdCall, fwdApply: fwdApply }, i, h = 0;
  for (i = 0; i < n; i++) {
    h = (h * 31 + self.fwdCall(i, 1) + self.fwdApply(i, 2)) | 0;
  }
  return h;
}

function throwAt(depth, i) {
  var r;
  try {
    if (depth === 0) throw { code: i };
    r = throwAt(depth - 1, i);
  } finally {
    acc = (acc + 1) | 0;
  }
  return r;
}

function k_exc_throw_depth(n) {
  var i, h = 0;
  acc = 0;
  for (i = 0; i < n; i++) {
    try {
      throwAt(6, i);
    } catch (e) {
      h = (h * 31 + e.code) | 0;
    }
  }
  return (h + acc) | 0;
}

/* ------------------------------------------------------------------ *
 * props: createElement, for-in copies, equality, diff, assign, spread.
 * ------------------------------------------------------------------ */

/* configs of ten shapes: the same few names in different orders and counts */
function makeConfigs() {
  var names = ["style", "onPress", "testID", "accessible", "children", "numberOfLines", "disabled", "hitSlop", "pointerEvents", "key", "ref", "nativeID"];
  var out = [], s, j, o, count;
  for (s = 0; s < 10; s++) {
    o = {};
    count = 4 + (s % 7);
    for (j = 0; j < count; j++) o[names[(j * 5 + s) % names.length]] = (s * 13 + j) | 0;
    o.id = s;
    out.push(o);
  }
  return out;
}

function copyProps(config) {
  var props = {}, propName;
  for (propName in config)
    if (hasOwn.call(config, propName) && propName !== "key" && propName !== "__self" && propName !== "__source")
      props[propName] = config[propName];
  return props;
}

function k_props_forin_copy(n) {
  var configs = makeConfigs(), i, h = 0, p;
  for (i = 0; i < n; i++) {
    p = copyProps(configs[i % 10]);
    h = (h * 31 + p.id) | 0;
  }
  return h;
}

function createElement(type, config, children) {
  var propName, props = {}, key = null;
  if (null != config) {
    if (config.key !== undefined) key = "" + config.key;
    for (propName in config)
      if (hasOwn.call(config, propName) && propName !== "key" && propName !== "__self" && propName !== "__source")
        props[propName] = config[propName];
  }
  var childrenLength = arguments.length - 2;
  if (childrenLength === 1) props.children = children;
  else if (childrenLength > 1) {
    var childArray = Array(childrenLength);
    for (var i = 0; i < childrenLength; i++) childArray[i] = arguments[i + 2];
    props.children = childArray;
  }
  if (type && type.defaultProps) {
    var defaults = type.defaultProps;
    for (propName in defaults) if (props[propName] === undefined) props[propName] = defaults[propName];
  }
  return ReactElement(type, key, props);
}

function k_props_create_element(n) {
  var configs = makeConfigs(), i, h = 0, e;
  Comp.defaultProps = { id: -1, extra: 1 };
  for (i = 0; i < n; i++) {
    e = (i & 3) === 0 ? createElement(Comp, configs[i % 10], i, 2) : createElement(Comp, configs[i % 10], i);
    h = (h * 31 + e.props.id + e.props.extra) | 0;
  }
  Comp.defaultProps = undefined;
  return h;
}

function shallowEqual(objA, objB) {
  if (Object.is(objA, objB)) return true;
  if (typeof objA !== "object" || objA === null || typeof objB !== "object" || objB === null) return false;
  var keysA = Object.keys(objA), keysB = Object.keys(objB);
  if (keysA.length !== keysB.length) return false;
  for (keysB = 0; keysB < keysA.length; keysB++) {
    var currentKey = keysA[keysB];
    if (!hasOwn.call(objB, currentKey) || !Object.is(objA[currentKey], objB[currentKey])) return false;
  }
  return true;
}

function k_props_shallow_equal(n) {
  var configs = makeConfigs(), copies = [], i, h = 0;
  for (i = 0; i < 10; i++) copies.push(i === 3 ? { z: 1 } : copyProps(configs[i]));
  for (i = 0; i < n; i++) {
    var j = i % 10;
    if (shallowEqual(configs[j], copies[j])) h = (h + 1) | 0;
    else h = (h + 5) | 0;
  }
  return h;
}

function deepDiffer(a, b, depth) {
  if (a === b) return false;
  if (depth === 0) return true;
  if (typeof a !== "object" || typeof b !== "object" || a === null || b === null) return true;
  var k;
  for (k in a) if (deepDiffer(a[k], b[k], depth - 1)) return true;
  for (k in b) if (!(k in a)) return true;
  return false;
}

function diffProperties(prevProps, nextProps) {
  var updatePayload = null, propKey, prevProp, nextProp, changed = 0;
  for (propKey in nextProps) {
    nextProp = nextProps[propKey];
    prevProp = prevProps[propKey];
    if (nextProp === prevProp) continue;
    if (typeof nextProp === "object" && nextProp !== null && typeof prevProp === "object" && prevProp !== null) {
      if (!deepDiffer(prevProp, nextProp, 3)) continue;
    }
    if (updatePayload === null) updatePayload = {};
    updatePayload[propKey] = nextProp;
    changed++;
  }
  for (propKey in prevProps) {
    if (nextProps[propKey] === undefined && prevProps[propKey] !== undefined) {
      if (updatePayload === null) updatePayload = {};
      updatePayload[propKey] = null;
      changed++;
    }
  }
  return updatePayload === null ? 0 : changed;
}

function k_props_diff(n) {
  var prevs = [], nexts = [], i, j, o, p, h = 0;
  for (i = 0; i < 8; i++) {
    o = {};
    p = {};
    for (j = 0; j < 40; j++) {
      o["p" + j] = j % 5 === 0 ? { w: j, h: 2, c: { r: 1 } } : j;
      p["p" + j] = j % 5 === 0 ? { w: j, h: 2, c: { r: 1 } } : (j % 7 === i ? j + 1 : j);
    }
    p.extra = i;
    prevs.push(o);
    nexts.push(p);
  }
  for (i = 0; i < n; i++) h = (h * 31 + diffProperties(prevs[i & 7], nexts[i & 7])) | 0;
  return h;
}

function k_props_assign(n) {
  var configs = makeConfigs(), i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = Object.assign({}, configs[i % 10], configs[(i + 3) % 10]);
    h = (h * 31 + o.id) | 0;
  }
  return h;
}

function k_props_spread(n) {
  var configs = makeConfigs(), i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = { ...configs[i % 10], ...configs[(i + 3) % 10] };
    h = (h * 31 + o.id) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * shape: one site, many receiver shapes.
 * ------------------------------------------------------------------ */

function makeShapes16() {
  var out = [], i, o;
  for (i = 0; i < 16; i++) {
    o = {};
    if (i & 1) o.pre1 = i;
    if (i & 2) o.pre2 = i;
    o.a = i;
    if (i & 4) o.mid = i;
    o.b = i * 2;
    o.c = i * 3;
    if (i & 8) o.post = i;
    out.push(o);
  }
  return out;
}

function k_shape_mega_named(n) {
  var objs = makeShapes16(), i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + o.a + o.b + o.c) | 0;
  }
  return h;
}

function k_shape_mega_keyed(n) {
  var objs = makeShapes16(), keys = ["a", "b", "c", "pre1", "mid", "post"], i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i & 15];
    h = (h * 31 + (o[keys[i % 6]] | 0)) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * alloc: elements, classes.
 * ------------------------------------------------------------------ */

function k_alloc_element(n) {
  var ring = [], i, h = 0, e;
  for (i = 0; i < 16; i++) ring.push(null);
  for (i = 0; i < n; i++) {
    e = { $$typeof: REACT_ELEMENT_TYPE, type: Comp, key: null, ref: null, props: { id: i, children: ring[(i + 1) & 15] }, _owner: null };
    ring[i & 15] = e;
    h = (h * 31 + e.props.id) | 0;
  }
  return h;
}

class Base {
  constructor(x) { this.x = x; this.y = 0; }
  get z() { return this.x + 1; }
  inc() { this.y++; return this; }
}
class Derived extends Base {
  constructor(x) { super(x); this.w = 1; }
  inc() { super.inc(); this.w++; return this; }
}

function k_class_instance(n) {
  var i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = (i & 1) ? new Derived(i) : new Base(i);
    o.inc().inc();
    h = (h * 31 + o.z + o.y + (o.w | 0)) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * state: hooks, module variables, value stack, lanes.
 * ------------------------------------------------------------------ */

var currentlyRenderingFiber = null;
var currentHook = null;
var workInProgressHook = null;
var ReactSharedInternals = { H: null };

function mountWorkInProgressHook() {
  var hook = { memoizedState: null, baseState: null, baseQueue: null, queue: null, next: null };
  if (workInProgressHook === null) currentlyRenderingFiber.memoizedState = workInProgressHook = hook;
  else workInProgressHook = workInProgressHook.next = hook;
  return workInProgressHook;
}

function updateWorkInProgressHook() {
  var nextCurrentHook;
  if (currentHook === null) {
    var current = currentlyRenderingFiber.alternate;
    nextCurrentHook = current !== null ? current.memoizedState : null;
  } else nextCurrentHook = currentHook.next;
  currentHook = nextCurrentHook;
  var newHook = {
    memoizedState: currentHook.memoizedState, baseState: currentHook.baseState,
    baseQueue: currentHook.baseQueue, queue: currentHook.queue, next: null
  };
  if (workInProgressHook === null) currentlyRenderingFiber.memoizedState = workInProgressHook = newHook;
  else workInProgressHook = workInProgressHook.next = newHook;
  return workInProgressHook;
}

function mountState(initial) {
  var hook = mountWorkInProgressHook();
  hook.memoizedState = hook.baseState = initial;
  hook.queue = { pending: null, lanes: 0, lastRenderedState: initial };
  return [hook.memoizedState, dispatchSetState.bind(null, currentlyRenderingFiber, hook.queue)];
}

function updateState() {
  var hook = updateWorkInProgressHook();
  return [hook.memoizedState, dispatchSetState.bind(null, currentlyRenderingFiber, hook.queue)];
}

function mountMemo(create, deps) {
  var hook = mountWorkInProgressHook();
  var v = create();
  hook.memoizedState = [v, deps];
  return v;
}

function updateMemo(create, deps) {
  var hook = updateWorkInProgressHook();
  var prev = hook.memoizedState;
  if (prev !== null && deps !== null) {
    var prevDeps = prev[1];
    var same = prevDeps.length === deps.length;
    for (var i = 0; same && i < deps.length; i++) if (!Object.is(deps[i], prevDeps[i])) same = false;
    if (same) return prev[0];
  }
  var v = create();
  hook.memoizedState = [v, deps];
  return v;
}

var HooksOnMount = { useState: mountState, useMemo: mountMemo };
var HooksOnUpdate = { useState: updateState, useMemo: updateMemo };

function Component(props) {
  var a = ReactSharedInternals.H.useState(props.id);
  var b = ReactSharedInternals.H.useState(1);
  var m = ReactSharedInternals.H.useMemo(function () { return props.id * 3; }, [props.id, a[0]]);
  return a[0] + b[0] + m;
}

function renderWithHooks(current, wip, Comp2, props) {
  currentlyRenderingFiber = wip;
  wip.memoizedState = null;
  currentHook = null;
  workInProgressHook = null;
  ReactSharedInternals.H = current === null || current.memoizedState === null ? HooksOnMount : HooksOnUpdate;
  var children = Comp2(props);
  ReactSharedInternals.H = null;
  currentlyRenderingFiber = null;
  currentHook = null;
  workInProgressHook = null;
  return children;
}

function k_hooks_list(n) {
  var pool = [], i, h = 0, cur, wip;
  for (i = 0; i < 32; i++) pool.push(createFiber(0, null, null, 3));
  for (i = 0; i < n; i++) {
    cur = pool[i & 31];
    wip = createWorkInProgress(cur, { id: i & 63 });
    h = (h * 31 + renderWithHooks(i < 32 ? null : cur, wip, Component, wip.pendingProps)) | 0;
    pool[i & 31] = wip;
  }
  return h;
}

var wipRoot = 0, wipLanes = 0, wipPhase = 0, ctxDepth = 0, renderStart = 0, didSchedule = 0, rootExit = 0, pendingCount = 0;

function ms5(x) { return wipRoot + x + ctxDepth; }
function ms4(x) { ctxDepth++; var r = ms5(x) + renderStart; ctxDepth--; return r; }
function ms3(x) { if (wipPhase === 2) didSchedule = (didSchedule + 1) | 0; return ms4(x) + wipLanes; }
function ms2(x) { var prev = rootExit; rootExit = x & 3; var r = ms3(x) ^ rootExit; rootExit = prev; return r; }
function ms1(x) { pendingCount = (pendingCount + 1) | 0; return ms2(x) + pendingCount; }

function k_var_module_state(n) {
  var i, h = 0;
  wipRoot = 7; wipLanes = 3; wipPhase = 0; ctxDepth = 0; renderStart = 11; didSchedule = 0; rootExit = 0; pendingCount = 0;
  for (i = 0; i < n; i++) {
    wipPhase = i & 3;
    h = (h * 31 + ms1(i & 255)) | 0;
  }
  return (h + didSchedule + pendingCount) | 0;
}

var valueStack = [], stackIndex = -1;

function createCursor(defaultValue) { return { current: defaultValue }; }
function pop(cursor) {
  if (stackIndex < 0) return;
  cursor.current = valueStack[stackIndex];
  valueStack[stackIndex] = null;
  stackIndex--;
}
function push(cursor, value) {
  stackIndex++;
  valueStack[stackIndex] = cursor.current;
  cursor.current = value;
}

function k_stack_push_pop(n) {
  var c1 = createCursor(0), c2 = createCursor(null), c3 = createCursor(1), c4 = createCursor(0), i, h = 0, o = { v: 2 };
  valueStack = [];
  stackIndex = -1;
  for (i = 0; i < n; i++) {
    push(c1, i);
    push(c2, o);
    push(c3, i & 7);
    push(c4, c2.current.v);
    h = (h * 31 + c1.current + c3.current + c4.current) | 0;
    pop(c4);
    pop(c3);
    pop(c2);
    pop(c1);
  }
  return (h + stackIndex) | 0;
}

function getHighestPriorityLane(lanes) { return lanes & -lanes; }
function includesSomeLane(a, b) { return (a & b) !== 0; }
function mergeLanes(a, b) { return a | b; }
function pickArbitraryLane(lanes) { return 31 - Math.clz32(lanes); }

function k_bits_lanes(n) {
  var i, h = 0, lanes = 0, pending = 0;
  for (i = 0; i < n; i++) {
    lanes = mergeLanes(1 << (i & 15), (i * 2654435761) >>> 20);
    pending = mergeLanes(pending, getHighestPriorityLane(lanes));
    if (includesSomeLane(pending, 0xff)) pending &= ~getHighestPriorityLane(pending);
    h = (h * 31 + pickArbitraryLane(lanes | 1) + pending) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * tag: type dispatch over mixed values.
 * ------------------------------------------------------------------ */

function k_tag_typeof_dispatch(n) {
  var vals = ["a", 3, null, { $$typeof: REACT_ELEMENT_TYPE, type: Comp }, [1, 2], { x: 1 }, undefined, true, 2.5, function () {}, { $$typeof: 5 }, ""];
  var i, h = 0, v;
  for (i = 0; i < n; i++) {
    v = vals[i % 12];
    if (typeof v === "object" && v !== null) {
      if (v.$$typeof === REACT_ELEMENT_TYPE) h = (h + 3) | 0;
      else if (Array.isArray(v)) h = (h + v.length) | 0;
      else h = (h + 1) | 0;
    } else if (typeof v === "string") h = (h + v.length + 7) | 0;
    else if (typeof v === "function") h = (h ^ 5) | 0;
    else if (typeof v === "number") h = (h + (v | 0)) | 0;
    else h = (h + 2) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * eq: loose and strict equality on values that are not small integers.
 * ------------------------------------------------------------------ */

function k_eq_loose_mixed(n) {
  var vals = [null, undefined, 0, "0", "", 1, "1", false, true, 2.5, "x", {}], i, h = 0, a, b;
  for (i = 0; i < n; i++) {
    a = vals[i % 12];
    b = vals[(i * 7 + 3) % 12];
    if (a == b) h = (h + 1) | 0;
    if (a != null) h = (h + 2) | 0;
    if (a == null) h = (h + 3) | 0;
    if (b != a) h = (h ^ 5) | 0;
  }
  return h;
}

function k_eq_strict_objstr(n) {
  var o1 = {}, o2 = {}, strs = [], i, h = 0, a, b;
  for (i = 0; i < 8; i++) strs.push("s" + (i & 3) + "x".repeat(i & 1));
  var vals = [o1, o2, null, undefined, strs[0], strs[1], strs[4], strs[5], 3, 3.5, true, o1];
  for (i = 0; i < n; i++) {
    a = vals[i % 12];
    b = vals[(i * 5 + 1) % 12];
    if (a === b) h = (h + 1) | 0;
    if (a !== b) h = (h + 2) | 0;
    if (a === null) h = (h + 4) | 0;
    if (b !== undefined) h = (h ^ 3) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * call: methods whose callee is a built-in, spread, apply, rest.
 * ------------------------------------------------------------------ */

function k_call_method_builtin(n) {
  var arr = [1, 2, 3, 4], str = "hello world", m = new Map(), st = new Set(), i, h = 0, o = { push: function (x) { return x + 1; } };
  m.set("a", 1); st.add(3);
  for (i = 0; i < n; i++) {
    h = (h + str.charCodeAt(i & 7) + arr.indexOf(i & 3) + (m.get("a") | 0) + (st.has(i & 3) ? 1 : 0)) | 0;
    h = (h + o.push(i & 7) + str.indexOf("o") + Math.max(i & 15, 7)) | 0;
    arr.push(i & 7); arr.pop();
  }
  return h;
}

function sum3(a, b, c) { return (a + b + c) | 0; }
function restSum() {
  var s = 0, i;
  for (i = 0; i < arguments.length; i++) s += arguments[i];
  return s | 0;
}
function restParam(first, ...rest) { return (first + rest.length + (rest.length ? rest[0] : 0)) | 0; }

function k_call_apply_spread(n) {
  var args = [1, 2, 3], i, h = 0, other = [4, 5], merged;
  for (i = 0; i < n; i++) {
    args[0] = i & 15;
    h = (h + sum3.apply(null, args) + sum3(...args) + restParam(i, ...other) + restSum.apply(null, other)) | 0;
    merged = [...args, ...other];
    h = (h + merged.length + merged[i & 3]) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * local: captured variables read and written through closures, two levels up.
 * ------------------------------------------------------------------ */

function k_local_captured_field(n) {
  var state = { a: 1, b: 2, c: 3 }, count = 0, total = 0;
  function outer() {
    var cfg = { k: 5 };
    function mid() {
      function inner(i) {
        count++;
        total = (total + state.a + state.b + cfg.k + i) | 0;
        state.c = (state.c + 1) | 0;
        return total;
      }
      return inner;
    }
    return mid();
  }
  var fn = outer(), i, h = 0;
  for (i = 0; i < n; i++) h = (h + fn(i & 7)) | 0;
  return (h + count + state.c) | 0;
}

/* ------------------------------------------------------------------ *
 * conv: computed keys and object coercion.
 * ------------------------------------------------------------------ */

function k_conv_computed_keys(n) {
  var o = { a: 1, b: 2, c: 3, 1: 4, 2: 5 }, keys = ["a", "b", "c", 1, 2, "d"], i, h = 0, k;
  for (i = 0; i < n; i++) {
    k = keys[i % 6];
    o[k] = ((o[k] | 0) + 1) | 0;
    o[k] += 2;
    h = (h + o[k] + (k in o ? 1 : 0)) | 0;
    if ((i & 255) === 255) { o = { a: 1, b: 2, c: 3, 1: 4, 2: 5 }; }
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * iter: for-of over arrays, strings, maps and generators, destructuring.
 * ------------------------------------------------------------------ */

function* gen3(n) { yield n; yield n + 1; yield n + 2; }

function k_iter_for_of_mixed(n) {
  var arr = [1, 2, 3, 4, 5, 6], str = "abcdef", m = new Map([["a", 1], ["b", 2], ["c", 3]]), i, h = 0, x, k, v, p, q;
  var passes = ((n / 24) | 0) + 1;
  for (i = 0; i < passes; i++) {
    for (x of arr) h = (h + x) | 0;
    for (x of str) h = (h + x.charCodeAt(0)) | 0;
    for ([k, v] of m) h = (h + v + k.length) | 0;
    for (x of gen3(i & 7)) h = (h + x) | 0;
    [p, q] = [i & 3, h & 3];
    h = (h + p + q) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * parse: the shape of a tokenizer and a recursive-descent parser: a text scanned by
 * charCodeAt in a state machine, substrings cut out, token objects pushed.
 * ------------------------------------------------------------------ */

var HTML = "<div class=\"a b\" id=x><p>Hello <b>big</b> world</p><img src=\"u.png\" alt=''/><!-- c --><ul><li>1</li><li>2</li></ul></div>";

function tokenizeHtml(src) {
  var tokens = [], i = 0, len = src.length, state = 0, start = 0, c, tagName = "", attrs = null, attrName = "", quote = 0, valStart = 0, closing = false;
  while (i < len) {
    c = src.charCodeAt(i);
    switch (state) {
      case 0:                                   /* data */
        if (c === 60) {
          if (i > start) tokens.push({ type: 1, text: src.slice(start, i) });
          state = 1; start = i + 1; closing = false;
        }
        i++;
        break;
      case 1:                                   /* tag open */
        if (c === 47) { closing = true; start = i + 1; i++; }
        else if (c === 33) { state = 6; i++; }
        else { state = 2; }
        break;
      case 2:                                   /* tag name */
        if (c === 32 || c === 62 || c === 47) {
          tagName = src.slice(start, i).toLowerCase();
          attrs = {};
          state = c === 62 ? 5 : 3;
        }
        i++;
        break;
      case 3:                                   /* before attribute name */
        if (c === 62) state = 5;
        else if (c !== 32 && c !== 47) { start = i; state = 4; }
        i++;
        break;
      case 4:                                   /* attribute name, then value */
        if (c === 61) {
          attrName = src.slice(start, i);
          i++;
          quote = src.charCodeAt(i);
          if (quote === 34 || quote === 39) { i++; valStart = i; while (i < len && src.charCodeAt(i) !== quote) i++; }
          else { valStart = i; while (i < len && src.charCodeAt(i) !== 32 && src.charCodeAt(i) !== 62) i++; }
          attrs[attrName] = src.slice(valStart, i);
          if (quote === 34 || quote === 39) i++;
          state = 3;
        } else if (c === 32 || c === 62) {
          attrs[src.slice(start, i)] = "";
          state = c === 62 ? 5 : 3;
          i++;
        } else i++;
        break;
      case 5:                                   /* emit tag */
        tokens.push({ type: closing ? 3 : 2, name: tagName, attrs: attrs });
        state = 0; start = i;
        break;
      case 6:                                   /* comment */
        if (c === 62) { state = 0; start = i + 1; }
        i++;
        break;
    }
  }
  if (state === 5) tokens.push({ type: closing ? 3 : 2, name: tagName, attrs: attrs });
  return tokens;
}

var VOID_TAGS = { img: true, br: true, hr: true, input: true };

function buildDom(tokens) {
  var root = { name: "#root", children: [], parent: null }, cur = root, i, t, node, count = 0;
  for (i = 0; i < tokens.length; i++) {
    t = tokens[i];
    if (t.type === 1) {
      cur.children.push({ name: "#text", text: t.text, parent: cur });
      count++;
    } else if (t.type === 2) {
      node = { name: t.name, attrs: t.attrs, children: [], parent: cur };
      cur.children.push(node);
      count++;
      if (!VOID_TAGS[t.name]) cur = node;
    } else {
      while (cur !== root && cur.name !== t.name) cur = cur.parent;
      if (cur !== root) cur = cur.parent;
    }
  }
  root.count = count;
  return root;
}

function k_parse_html(n) {
  var passes = ((n / 128) | 0) + 1, i, h = 0, toks, dom;
  for (i = 0; i < passes; i++) {
    toks = tokenizeHtml(HTML);
    dom = buildDom(toks);
    h = (h * 31 + toks.length + dom.count + dom.children[0].children.length) | 0;
  }
  return h;
}

var EXPR = "(12 + 3 * x) - 4 * (y / 2 + 7) % 5 + f(1, 2) * 3 - (x * y) + 100";

function parseExpr(src) {
  var pos = 0, len = src.length;
  function skip() { while (pos < len && src.charCodeAt(pos) === 32) pos++; }
  function number() {
    var s = pos, c;
    while (pos < len && (c = src.charCodeAt(pos)) >= 48 && c <= 57) pos++;
    return { k: 0, v: +src.slice(s, pos) };
  }
  function ident() {
    var s = pos, c;
    while (pos < len && ((c = src.charCodeAt(pos)) >= 97 && c <= 122)) pos++;
    return src.slice(s, pos);
  }
  function primary() {
    var c, node, args;
    skip();
    c = src.charCodeAt(pos);
    if (c === 40) { pos++; node = expr(0); skip(); pos++; return node; }
    if (c >= 48 && c <= 57) return number();
    node = { k: 1, name: ident() };
    skip();
    if (src.charCodeAt(pos) === 40) {
      pos++; args = [];
      skip();
      if (src.charCodeAt(pos) !== 41) {
        for (;;) { args.push(expr(0)); skip(); if (src.charCodeAt(pos) === 44) pos++; else break; }
      }
      pos++;
      return { k: 3, name: node.name, args: args };
    }
    return node;
  }
  function prec(c) { return c === 43 || c === 45 ? 1 : c === 42 || c === 47 || c === 37 ? 2 : 0; }
  function expr(minPrec) {
    var left = primary(), c, p, right;
    for (;;) {
      skip();
      c = src.charCodeAt(pos);
      p = prec(c);
      if (p === 0 || p <= minPrec - 1 + (minPrec ? 0 : 0) && p < minPrec) break;
      if (p < minPrec) break;
      pos++;
      right = expr(p + 1);
      left = { k: 2, op: c, l: left, r: right };
    }
    return left;
  }
  return expr(0);
}

function evalNode(node, env) {
  switch (node.k) {
    case 0: return node.v;
    case 1: return env[node.name] | 0;
    case 3: return env.f(evalNode(node.args[0], env), evalNode(node.args[1], env));
    default: {
      var a = evalNode(node.l, env), b = evalNode(node.r, env);
      switch (node.op) {
        case 43: return a + b;
        case 45: return a - b;
        case 42: return a * b;
        case 47: return b === 0 ? 0 : (a / b) | 0;
        default: return b === 0 ? 0 : a % b;
      }
    }
  }
}

function k_parse_expr(n) {
  var passes = ((n / 64) | 0) + 1, i, h = 0, ast, env = { x: 3, y: 9, f: function (a, b) { return a * 10 + b; } };
  for (i = 0; i < passes; i++) {
    env.x = i & 15;
    ast = parseExpr(EXPR);
    h = (h * 31 + evalNode(ast, env)) | 0;
  }
  return h;
}

/* ------------------------------------------------------------------ *
 * The table.
 * ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ *
 * Property chains, receivers of several shapes, private fields, stores that add properties, string
 * comparison, computed keys, iterator protocol, regexp, JSON walking: the mechanisms parsers,
 * interpreters and object-graph code run that the kernels above do not isolate.
 * ------------------------------------------------------------------ */

function k_chain_get_field(n) {
  var roots = [], i, h = 0, r;
  for (i = 0; i < 6; i++) {
    var leaf = i & 1 ? { z: i, w: 1 } : { w: 1, z: i };
    var mid = i & 2 ? { a: 0, b: leaf, c: 2 } : { b: leaf, a: 0 };
    var top = i & 4 ? { p: 1, q: 2, m: mid } : { m: mid, p: 1 };
    roots.push({ top: top, k: i });
  }
  for (i = 0; i < n; i++) {
    r = roots[i % 6];
    h = (h + r.top.m.b.z + r.top.p + r.k) | 0;
    h = (h ^ r.top.m.b.w) | 0;
  }
  return h;
}

function Shape0(v) { this.v = v; this.n = null; }
Shape0.prototype.get = function () { return this.v; };
Shape0.prototype.bump = function (d) { this.v = (this.v + d) | 0; return this; };
function Shape1(v) { this.pad = 1; this.v = v; this.n = null; }
Shape1.prototype = Object.create(Shape0.prototype);
Shape1.prototype.get = function () { return this.v + this.pad; };
function Shape2(v) { this.n = null; this.v = v; this.a = 1; this.b = 2; }
Shape2.prototype = Object.create(Shape0.prototype);
function Shape3(v) { this.v = v; this.n = null; this.own = function () { return 7; }; }
Shape3.prototype = Object.create(Shape0.prototype);
function Shape4(v) { this.q = 0; this.r = 0; this.v = v; this.n = null; }
Shape4.prototype = Object.create(Shape1.prototype);
Shape4.prototype.bump = function (d) { this.v = (this.v + d * 2) | 0; return this; };

function k_call_method_shapes(n) {
  var objs = [new Shape0(1), new Shape1(2), new Shape2(3), new Shape3(4), new Shape4(5), new Shape0(6)];
  var i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i % 6];
    h = (h + o.get()) | 0;
    o.bump(i & 3);
    h = (h ^ o.bump(1).get()) | 0;
  }
  return h;
}

class ShBase {
  constructor(a) { this.a = a; this.b = a + 1; }
  sum() { return this.a + this.b; }
  scale(k) { return this.a * k + this.b; }
}
class ShDerX extends ShBase {
  constructor(a) { super(a); this.x = a * 2; }
  sum() { return super.sum() + this.x; }
}
class ShDerY extends ShBase {
  constructor(a) { super(a); this.y = 3; this.z = a; }
  sum() { return this.y + this.z + this.a; }
}
class ShDerXY extends ShDerX {
  constructor(a) { super(a); this.y = 1; }
  scale(k) { return super.scale(k) + this.y + this.x; }
}

function k_class_this_fields(n) {
  var objs = [new ShBase(1), new ShDerX(2), new ShDerY(3), new ShDerXY(4), new ShBase(5), new ShDerX(6)];
  var i, h = 0, o;
  for (i = 0; i < n; i++) {
    o = objs[i % 6];
    h = (h + o.sum() + o.scale(i & 7)) | 0;
  }
  return h;
}

class ShPriv {
  #x; #y = 5; static #count = 0;
  constructor(x) { this.#x = x; ShPriv.#count++; }
  get x() { return this.#x; }
  #inc(d) { this.#x = (this.#x + d) | 0; return this.#y; }
  step(d) { return this.#inc(d) + this.#x; }
  static has(o) { return #x in o; }
  static count() { return ShPriv.#count; }
}

function k_private_fields(n) {
  var c0 = ShPriv.count(), ps = [new ShPriv(1), new ShPriv(2), new ShPriv(3), new ShPriv(4)], i, h = 0, p;
  var plain = { x: 1 };
  for (i = 0; i < n; i++) {
    p = ps[i & 3];
    h = (h + p.step(i & 7) + p.x) | 0;
    if (ShPriv.has(i & 8 ? p : plain)) h = (h + 1) | 0;
  }
  return (h + ShPriv.count() - c0) | 0;
}

function k_put_field_shapes(n) {
  var i, h = 0, o, k;
  for (i = 0; i < n; i++) {
    k = i & 7;
    o = {};
    o.a = i;
    if (k & 1) o.b = i + 1;
    if (k & 2) o.c = i + 2;
    if (k & 4) o.d = i + 3;
    o.e = k;
    o.a = o.a + 1;
    if (k === 3) o.b = o.c;
    h = (h + o.a + o.e + (o.b | 0)) | 0;
  }
  return h;
}

function k_eq_string_content(n) {
  var words = ["div", "span", "class", "href", "style", "id", "onclick", "data-x"];
  var built = [], i, h = 0, a, b;
  for (i = 0; i < 8; i++) built.push(("x" + words[i]).slice(1));
  for (i = 0; i < n; i++) {
    a = words[i & 7];
    b = built[(i >> 1) & 7];
    if (a === b) h = (h + 3) | 0;
    if (a !== b) h = (h + 1) | 0;
    if (b == "class") h = (h ^ 5) | 0;
    if (a !== "div" && a !== "span") h = (h + 2) | 0;
  }
  return h;
}

function k_keys_to_propkey(n) {
  var o = { alpha: 1, beta: 2, gamma: 3, delta: 4 }, arr = [1, 2, 3, 4, 5, 6, 7, 8];
  var keys = ["alpha", "beta", "gamma", "delta"], sy = Symbol("s"), i, h = 0, k;
  o[sy] = 9;
  for (i = 0; i < n; i++) {
    k = keys[i & 3];
    h = (h + o[k] + arr[i & 7] + o[sy]) | 0;
    o[k] = (o[k] + 1) | 0;
    k = i & 7;
    h = (h + arr[k] + (o[k] | 0)) | 0;
    o["k" + (i & 15)] = i;
    if (k === 7) delete o["k" + (i & 15)];
  }
  return h;
}

function k_iter_protocol(n) {
  var m = new Map([[1, 2], [3, 4], [5, 6]]), s = new Set([1, 2, 3, 4]), i, h = 0, it, r, a, b;
  function* gen(c) { for (var j = 0; j < c; j++) yield j; }
  for (i = 0; i < n; i++) {
    it = m.entries();
    for (r = it.next(); !r.done; r = it.next()) { a = r.value[0]; b = r.value[1]; h = (h + a * b) | 0; }
    it = s.values();
    while (!(r = it.next()).done) h = (h + r.value) | 0;
    var pair = [i & 15, 3];
    var x = pair[0], y = pair[1];
    var [p, q] = pair;
    h = (h + x + y + p + q) | 0;
    for (var g of gen(3)) h = (h + g) | 0;
  }
  return h;
}

function k_regexp_exec(n) {
  var re1 = /^[a-z]+(\d+)/, re2 = /\s*(\w+)\s*=\s*"([^"]*)"/g, re3 = /[<>&]/g;
  var strs = ["abc123", "item42 rest", "zz9", "name = \"v\" id=\"x y\"", "a<b>&c"], i, h = 0, m, s;
  for (i = 0; i < n; i++) {
    s = strs[i % 5];
    m = re1.exec(s);
    if (m) h = (h + m[1].length) | 0;
    re2.lastIndex = 0;
    while ((m = re2.exec(s)) !== null) h = (h + m[2].length + m.index) | 0;
    h = (h + s.replace(re3, "_").length) | 0;
    if (/\d/.test(s)) h = (h + 1) | 0;
  }
  return h;
}

function k_json_walk(n) {
  var doc = JSON.stringify({ id: 1, name: "n", kids: [{ id: 2, tag: "a", v: [1, 2, 3] }, { id: 3, tag: "b", meta: { k: "v", z: null } }], ok: true });
  var i, h = 0, root;
  function walk(v, d) {
    var t = typeof v, k, c = 0;
    if (v === null) return 1;
    if (t === "object") {
      if (Array.isArray(v)) { for (k = 0; k < v.length; k++) c += walk(v[k], d + 1); return c + 1; }
      for (k in v) c += walk(v[k], d + 1) + k.length;
      return c + d;
    }
    return t === "number" ? v : v === true ? 2 : v.length;
  }
  for (i = 0; i < n; i++) {
    root = JSON.parse(doc);
    root.id = i & 255;
    root.extra = { depth: i & 3 };
    h = (h + walk(root, 0)) | 0;
  }
  return h;
}

function k_arith_float_mix(n) {
  var i, h = 0, a = 1.5, b = 2.25, c = 3, d = 0.5, x, o = { u: 2, v: 3.5 };
  for (i = 0; i < n; i++) {
    x = a * b - c * d;
    x = x + o.u * o.v - (i & 7) * d;
    a = a + 0.001;
    h = (h + (x * 8 | 0)) | 0;
  }
  return h;
}

/* A scheduler in the shape of the Richards benchmark: task objects of four constructors whose `run`
 * lives on each prototype, a control block that forwards to `this.task.run`, `== null` tests on links,
 * flag tests `(x & m) != 0` and comparisons against module constants. */
var SC_HELD = 4, SC_SUSP = 2, SC_RUN = 0;
function ScPacket(link, id, kind) { this.link = link; this.id = id; this.kind = kind; this.a1 = 0; this.a2 = 0; }
function ScTask(sched) { this.sched = sched; this.count = 0; }
function ScIdle(sched) { ScTask.call(this, sched); this.v = 1; }
function ScWork(sched) { ScTask.call(this, sched); this.dest = 0; }
function ScHandler(sched) { ScTask.call(this, sched); this.wq = null; this.dq = null; }
function ScDevice(sched) { ScTask.call(this, sched); this.pending = null; }
ScIdle.prototype.run = function (p) { this.count++; if (this.count == 40) return null; this.v = (this.v & 1) == 0 ? this.v >> 1 : (this.v >> 1) ^ 0xd008; return this.sched.pick(this.v & 3); };
ScWork.prototype.run = function (p) { if (p == null) return this.sched.hold(); this.dest = this.dest == 1 ? 2 : 1; p.id = this.dest; p.a1 = (p.a1 + 1) | 0; this.count++; return this.sched.queue(p); };
ScHandler.prototype.run = function (p) { if (p != null) { if (p.kind == 1) this.wq = p; else this.dq = p; } if (this.wq != null) { var w = this.wq; this.wq = w.link; return this.sched.queue(w); } return this.sched.hold(); };
ScDevice.prototype.run = function (p) { if (p == null) { if (this.pending == null) return this.sched.hold(); p = this.pending; this.pending = null; return this.sched.queue(p); } this.pending = p; return this.sched.hold(); };
function ScTcb(id, task) { this.id = id; this.task = task; this.queue = null; this.state = SC_SUSP; this.next = null; }
ScTcb.prototype.isHeldOrSuspended = function () { return (this.state & SC_HELD) != 0 || (this.state == SC_SUSP); };
ScTcb.prototype.run = function () { var p = this.queue; if (p != null) { this.queue = p.link; this.state = this.queue == null ? SC_RUN : SC_SUSP; } return this.task.run(p); };
function ScSched() { this.head = null; this.cur = null; this.tcbs = []; this.hits = 0; }
ScSched.prototype.add = function (t) { var b = new ScTcb(this.tcbs.length, t); b.next = this.head; this.head = b; this.tcbs.push(b); return b; };
ScSched.prototype.pick = function (i) { this.hits++; return this.tcbs[i]; };
ScSched.prototype.hold = function () { this.cur.state |= SC_HELD; return this.cur.next; };
ScSched.prototype.queue = function (p) { var b = this.tcbs[p.id & 3]; if (b == null) return b; if (b.queue == null) { b.queue = p; b.state = SC_RUN; } else { var q = b.queue; while (q.link != null) q = q.link; q.link = p; } p.link = null; return b.isHeldOrSuspended() ? this.cur : b; };
ScSched.prototype.go = function (steps) { this.cur = this.head; var s = 0; while (this.cur != null && s < steps) { if (this.cur.isHeldOrSuspended()) { this.cur.state &= ~SC_HELD; this.cur = this.cur.next; } else this.cur = this.cur.run(); s++; } return s; };
function k_sched_tasks(n) {
  var h = 0, i, s, t;
  for (i = 0; i < n; i++) {
    s = new ScSched();
    s.add(new ScIdle(s)); s.add(new ScWork(s)); s.add(new ScHandler(s)); s.add(new ScDevice(s));
    for (t = 0; t < 4; t++) { var p = new ScPacket(null, t, t & 1); s.tcbs[t].queue = p; s.tcbs[t].state = SC_RUN; }
    h = (h + s.go(60) + s.hits) | 0;
  }
  return h;
}

function k_eq_loose_null_int(n) {
  var objs = [{ a: 1 }, null, { a: 2 }, null, { a: 3 }], K = 3, i, h = 0, o, s, f;
  for (i = 0; i < n; i++) {
    o = objs[i % 5]; s = i & 7; f = i & 12;
    if (o == null) h = (h + 1) | 0;
    if (o != null) h = (h + o.a) | 0;
    if (s == K) h = (h + 2) | 0;
    if (s != 0) h = (h ^ 1) | 0;
    if ((f & 4) != 0) h = (h + 3) | 0;
    if ((f & 8) == 0) h = (h + 5) | 0;
    if (o == undefined) h = (h + 7) | 0;
  }
  return h;
}

/* A constraint solver's class hierarchy: virtual methods called on `this` and on fields,
 * results compared to constants and to other objects. */
function CsVar(v) { this.value = v; this.cons = []; this.mark = 0; this.walk = null; }
function CsCon(strength) { this.strength = strength; this.out = null; this.sat = false; }
CsCon.prototype.isSat = function () { return this.sat; };
CsCon.prototype.markInputs = function (m) { return 0; };
CsCon.prototype.output = function () { return this.out; };
CsCon.prototype.exec = function () { this.out.value = this.out.value + 1; return this; };
function CsUnary(v, s) { CsCon.call(this, s); this.out = v; }
CsUnary.prototype = Object.create(CsCon.prototype);
CsUnary.prototype.exec = function () { this.out.value = (this.out.value + this.strength) | 0; return this; };
function CsBin(v1, v2, s) { CsCon.call(this, s); this.v1 = v1; this.out = v2; this.dir = 1; }
CsBin.prototype = Object.create(CsCon.prototype);
CsBin.prototype.markInputs = function (m) { this.v1.mark = m; return m; };
CsBin.prototype.output = function () { return this.dir == 1 ? this.out : this.v1; };
CsBin.prototype.exec = function () { var o = this.output(); o.value = (this.v1.value + this.out.value) | 0; return this; };
function CsScale(a, b, c, s) { CsBin.call(this, a, b, s); this.scale = c; }
CsScale.prototype = Object.create(CsBin.prototype);
CsScale.prototype.exec = function () { this.output().value = (this.v1.value * this.scale.value) | 0; return this; };
function k_constraint_virtual(n) {
  var vs = [], cs = [], i, j, h = 0, c, m = 1;
  for (i = 0; i < 6; i++) vs.push(new CsVar(i));
  cs.push(new CsUnary(vs[0], 2)); cs.push(new CsBin(vs[0], vs[1], 1)); cs.push(new CsScale(vs[1], vs[2], vs[3], 3));
  cs.push(new CsCon(1)); cs[3].out = vs[4]; cs.push(new CsBin(vs[2], vs[5], 2));
  for (i = 0; i < cs.length; i++) cs[i].sat = (i & 1) == 0;
  for (i = 0; i < n; i++) {
    for (j = 0; j < cs.length; j++) {
      c = cs[j];
      if (c.isSat()) { c.exec(); h = (h + c.output().value) | 0; }
      else { m++; h = (h + c.markInputs(m)) | 0; }
      if (c.output() == vs[1]) h = (h ^ 1) | 0;
    }
    if (vs[1].value > 100000) vs[1].value = 3;
    if (vs[2].value > 100000 || vs[2].value < -100000) vs[2].value = 5;
  }
  return h;
}

/* A hash table over its own fields: `this.table`, `this.size`, bucket chains compared by key. */
function HmEntry(k, v, n) { this.key = k; this.val = v; this.next = n; }
function HmMap() { this.table = new Array(16).fill(null); this.size = 0; this.mask = 15; }
HmMap.prototype.hash = function (k) { var x = k | 0; x = (x ^ (x >>> 16)) * 0x45d9f3b | 0; return x ^ (x >>> 13); };
HmMap.prototype.get = function (k) { var e = this.table[this.hash(k) & this.mask]; while (e != null) { if (e.key == k) return e.val; e = e.next; } return undefined; };
HmMap.prototype.put = function (k, v) {
  var i = this.hash(k) & this.mask, e = this.table[i];
  while (e != null) { if (e.key == k) { e.val = v; return; } e = e.next; }
  this.table[i] = new HmEntry(k, v, this.table[i]);
  if (++this.size > this.mask * 2) this.grow();
};
HmMap.prototype.grow = function () {
  var old = this.table, i, e, nx;
  this.mask = this.mask * 2 + 1; this.table = new Array(this.mask + 1).fill(null);
  for (i = 0; i < old.length; i++) for (e = old[i]; e != null; e = nx) { nx = e.next; var j = this.hash(e.key) & this.mask; e.next = this.table[j]; this.table[j] = e; }
};
function k_hashmap_class(n) {
  var m = new HmMap(), i, h = 0, v;
  for (i = 0; i < n; i++) {
    m.put(i * 7 & 1023, i);
    v = m.get((i * 3) & 1023);
    if (v !== undefined) h = (h + v) | 0;
  }
  return (h + m.size) | 0;
}

/* Vector math on a class with private fields and accessors, as the private-field raytracer writes it. */
class PvVec {
  #x; #y; #z;
  constructor(x, y, z) { this.#x = x; this.#y = y; this.#z = z; }
  get x() { return this.#x; } get y() { return this.#y; } get z() { return this.#z; }
  dot(o) { return this.#x * o.#x + this.#y * o.#y + this.#z * o.#z; }
  add(o) { return new PvVec(this.#x + o.#x, this.#y + o.#y, this.#z + o.#z); }
  scale(k) { return new PvVec(this.#x * k, this.#y * k, this.#z * k); }
}
class PvRay { constructor(o, d) { this.o = o; this.d = d; } at(t) { return this.o.add(this.d.scale(t)); } }
function k_private_vec(n) {
  var r = new PvRay(new PvVec(0, 0, 0), new PvVec(1, 0.5, 0.25)), i, h = 0, p;
  for (i = 0; i < n; i++) {
    p = r.at(i & 15);
    h = (h + (p.dot(r.d) * 8 | 0) + p.x + p.y) | 0;
  }
  return h;
}

/* Objects filled by stores through a computed key and a key chosen at run time, then read back
 * through the same keys, as a debugger's object inspector builds its output. */
function k_put_computed(n) {
  var names = ["id", "name", "type", "value", "flag", "extra"], i, j, o, h = 0, k;
  for (i = 0; i < n; i++) {
    o = {};
    for (j = 0; j < 3 + (i & 3); j++) { k = names[(i + j) % 6]; o[k] = i + j; }
    o.size = j;
    for (k in o) h = (h + o[k]) | 0;
  }
  return h;
}

/* A BASIC interpreter's inner loop: variables in a table keyed by name, each holding a number or a
 * string, `==` and `+` across both, locals that change type, statements dispatched by token text. */
function k_interp_basic(n) {
  var vars = { A: 0, B: 1, S$: "x", T$: "" }, prog = [["LET", "A", "A+1"], ["LET", "B", "B*2"], ["IF", "A", "B"], ["LET", "S$", "S$"], ["PRINT", "T$", "A"]];
  var i, j, h = 0, st, v, cur, out;
  for (i = 0; i < n; i++) {
    for (j = 0; j < prog.length; j++) {
      st = prog[j];
      cur = st[0];
      if (cur == "LET") {
        v = vars[st[1]];
        if (v == 0 || v == "") v = 1;
        if (typeof v == "string") v = v + "y"; else v = (v + 1) % 1000;
        vars[st[1]] = v;
      } else if (cur == "IF") {
        if (vars[st[1]] == vars[st[2]]) h = (h + 1) | 0;
        if (vars.A != vars.B) h = (h + 2) | 0;
      } else {
        out = vars[st[1]] + ":" + vars[st[2]];
        h = (h + out.length) | 0;
      }
    }
    vars.T$ = (i & 7) == 0 ? "" : "t";
    if (vars.S$.length > 6) vars.S$ = "x";
  }
  return h;
}

function k_bigint_mulmod(n) {
  var P = (1n << 255n) - 19n, a = 123456789012345678901234567890n, b = 987654321098765432109876543210n, i, h = 0n, t;
  for (i = 0; i < n; i++) {
    t = (a * b) % P;
    a = (t + BigInt(i)) & ((1n << 200n) - 1n);
    b = (b >> 3n) + (t >> 120n) + 1n;
    if (b > P) b = b % P;
    h = (h + (t & 0xffffn)) % 1000003n;
  }
  return Number(h);
}

/* Keys that are built at run time (concatenated or numeric strings, numbers, a key read from another object). */
function k_keys_dynamic(n) {
  var cache = {}, i, h = 0, k, names = ["file", "line", "col"], rec = { key: "file", num: 5 };
  for (i = 0; i < n; i++) {
    k = names[i % 3] + (i & 31);
    cache[k] = (cache[k] | 0) + 1;
    h = (h + cache[k] + (k in cache ? 1 : 0)) | 0;
    k = "" + (i & 15);
    cache[k] = i;
    h = (h + cache[(i & 15)] + cache[rec.key + (i & 31)] + (cache[rec.num] | 0)) | 0;
    if ((i & 63) == 0) cache = {};
  }
  return h;
}

/* String assembly from parts of several types and strict comparisons across types. */
function k_str_build_cmp(n) {
  var parts = ["a", 1, "bc", 2.5, true, null, "d"], i, j, s, h = 0, x, y;
  for (i = 0; i < n; i++) {
    s = "";
    for (j = 0; j < 4; j++) s += parts[(i + j) % 7];
    s = s + ":" + (i & 63);
    h = (h + s.length) | 0;
    x = parts[i % 7]; y = parts[(i + 3) % 7];
    if (x === y) h = (h + 1) | 0;
    if (x !== "a") h = (h + 2) | 0;
    if (typeof x === "number" && x === 1) h = (h + 3) | 0;
    if (y === null || y === true) h = (h + 4) | 0;
  }
  return h;
}

/* 32-bit hashing with large constants and `!=` loops. */
function k_hash_consts(n) {
  var h = 2166136261 | 0, i, c, k = 0, m = 0;
  for (i = 0; i < n; i++) {
    c = (i * 31 + 7) & 255;
    h = Math.imul(h ^ c, 16777619);
    h = (h ^ (h >>> 15)) * 0x85ebca6b | 0;
    h = (h ^ (h >>> 13)) * 0xc2b2ae35 | 0;
    if (c != 7) k = (k + 1) | 0;
    if (c != 255 && c != 0) m = (m + 3) | 0;
    h ^= 0x9e3779b9;
  }
  return (h ^ k ^ m) | 0;
}

/* Math library classes: three-component vectors and 4x4 matrices with float fields, stores of
 * computed floats into fields and into arrays, objects created from literals. */
function Th3(x, y, z) { this.x = x || 0; this.y = y || 0; this.z = z || 0; }
Th3.prototype.set = function (x, y, z) { this.x = x; this.y = y; this.z = z; return this; };
Th3.prototype.addScaled = function (v, s) { this.x += v.x * s; this.y += v.y * s; this.z += v.z * s; return this; };
Th3.prototype.applyM4 = function (m) { var e = m.te, x = this.x, y = this.y, z = this.z, w = 1 / (e[3] * x + e[7] * y + e[11] * z + e[15]);
  this.x = (e[0] * x + e[4] * y + e[8] * z + e[12]) * w; this.y = (e[1] * x + e[5] * y + e[9] * z + e[13]) * w; this.z = (e[2] * x + e[6] * y + e[10] * z + e[14]) * w; return this; };
function ThM4() { this.te = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]; }
ThM4.prototype.mul = function (a, b) { var ae = a.te, be = b.te, te = this.te, i, j;
  for (i = 0; i < 4; i++) for (j = 0; j < 4; j++) te[j * 4 + i] = ae[i] * be[j * 4] + ae[4 + i] * be[j * 4 + 1] + ae[8 + i] * be[j * 4 + 2] + ae[12 + i] * be[j * 4 + 3]; return this; };
function k_math3d(n) {
  var a = new ThM4(), b = new ThM4(), c = new ThM4(), v = new Th3(1, 2, 3), i, h = 0, box;
  a.te[12] = 0.5; b.te[0] = 0.99; b.te[5] = 1.01;
  for (i = 0; i < n; i++) {
    c.mul(a, b);
    v.set(i & 7, 1.5, 0.25).applyM4(c).addScaled(v, 0.001);
    box = { min: new Th3(v.x, v.y, v.z), max: { x: v.x + 1, y: v.y + 1, z: v.z + 1 }, id: i };
    h = (h + (box.max.x * 64 | 0) + (box.min.y * 8 | 0) + box.id) | 0;
  }
  return h;
}

/* A lexer written as a generator: the text left to scan and the helpers live in the generator's frame,
 * tokens are objects whose fields are read after the yield, characters are compared as strings. */
var LX_KEYWORD = /^(LET|PRINT|IF|THEN|GOTO)\b/i, LX_IDENT = /^[a-z][a-z0-9]*\$?/i, LX_NUMBER = /^\d+(\.\d+)?/, LX_STRING = /^"(""|[^"])*"/, LX_OP = /^[-+*\/=<>,;()]+/;
function* lxTokens(text) {
  var line = text, pos = 0;
  function consume(kind) { var s = RegExp.lastMatch; line = RegExp.rightContext; pos += s.length; return { kind: kind, string: s, pos: pos }; }
  function skip() { while (line.length && line.charAt(0) == " ") { line = line.substring(1); pos++; } }
  skip();
  while (line.length) {
    if (LX_KEYWORD.test(line)) yield consume("keyword");
    else if (LX_IDENT.test(line)) yield consume("identifier");
    else if (LX_NUMBER.test(line)) { var t = consume("number"); t.value = +t.string; yield t; }
    else if (LX_STRING.test(line)) {
      var st = consume("string"); st.value = "";
      for (var i = 1; i < st.string.length - 1; ++i) { var ch = st.string.charAt(i); if (ch == "\"") i++; st.value += ch; }
      yield st;
    } else if (LX_OP.test(line)) yield consume("operator");
    else throw new Error("cannot lex: " + line);
    skip();
  }
}
function k_lex_generator(n) {
  var srcs = ["LET A = 12 + B1", "PRINT \"HELLO \"\"X\"\"\"; A$", "IF A < 3 THEN GOTO 40", "LET S$ = \"abc\" + \"def\""], i, h = 0, t, it;
  for (i = 0; i < n; i++) {
    it = lxTokens(srcs[i & 3]);
    for (t of it) {
      h = (h + t.string.length + t.pos) | 0;
      if (t.kind == "number") h = (h + (t.value | 0)) | 0;
      else if (t.kind == "string") h = (h + t.value.length) | 0;
    }
  }
  return h;
}

/* Read-modify-write through a computed key: `o[k] += v`, `o[k]++`, `o[k] = o[k] || []`, `o[k] ||= x`. */
function k_keys_compound(n) {
  var counts = {}, lists = {}, flags = {}, names = ["alpha", "beta", "gamma", "delta", "eps"], i, h = 0, k, kk;
  for (i = 0; i < n; i++) {
    k = names[i % 5];
    kk = k + (i & 7);
    counts[k] = (counts[k] || 0) + 1;
    counts[kk] = counts[kk] === undefined ? 1 : counts[kk] + 2;
    counts[k] += i & 3;
    counts[k]++;
    lists[k] = lists[k] || [];
    if (lists[k].length < 4) lists[k].push(i); else lists[k].length = 0;
    flags[kk] = flags[kk] || i;
    h = (h + counts[k] + lists[k].length + flags[kk]) | 0;
  }
  return h;
}

/* A hash map written the way Java's is: entries chained through `_next`, hash compared before keys,
 * an `equals` that compares types first, a length that is always a power of two, a modification count. */
function JmEntry(key, hash, val, next) { this._key = key; this._origKeyHash = hash; this._val = val; this._next = next; }
function jmEquals(a, b) { if (typeof a != typeof b) return false; if (typeof a == "object") return a === b; return a == b; }
function jmHash(k) { if (typeof k == "number") return k | 0; var h = 0, i; for (i = 0; i < k.length; i++) h = (h * 31 + k.charCodeAt(i)) | 0; return h; }
function JmMap() { this._table = new Array(16); for (var i = 0; i < 16; i++) this._table[i] = null; this._size = 0; this._modCount = 0; }
JmMap.prototype._index = function (h) { return (h ^ (h >>> 16)) & (this._table.length - 1); };
JmMap.prototype.get = function (key) {
  var hash = jmHash(key), entry = this._table[this._index(hash)];
  while (entry != null && !(entry._origKeyHash == hash && jmEquals(key, entry._key))) entry = entry._next;
  return entry == null ? undefined : entry._val;
};
JmMap.prototype.put = function (key, val) {
  var hash = jmHash(key), idx = this._index(hash), entry = this._table[idx];
  while (entry && (entry._origKeyHash != hash || !jmEquals(key, entry._key))) entry = entry._next;
  if (entry) { entry._val = val; return; }
  this._table[idx] = new JmEntry(key, hash, val, this._table[idx]);
  this._modCount++;
  if (++this._size >= this._table.length * 2) this._resize();
};
JmMap.prototype._resize = function () {
  var old = this._table, i, e, nx, j, cap = old.length << 1;
  this._table = new Array(cap);
  for (i = 0; i < cap; i++) this._table[i] = null;
  for (i = 0; i < old.length; i++) for (e = old[i]; e != null; e = nx) { nx = e._next; j = this._index(e._origKeyHash); e._next = this._table[j]; this._table[j] = e; }
};
JmMap.prototype.remove = function (key) {
  var hash = jmHash(key), idx = this._index(hash), entry = this._table[idx], cur;
  if (entry == null) return;
  if (entry._origKeyHash == hash && jmEquals(key, entry._key)) { this._table[idx] = entry._next; this._size--; this._modCount++; return; }
  for (cur = entry; cur._next != null; cur = cur._next) if (cur._next._origKeyHash == hash && jmEquals(key, cur._next._key)) { cur._next = cur._next._next; this._size--; this._modCount++; return; }
};
function k_hashmap_java(n) {
  var m = new JmMap(), i, h = 0, v, keys = ["k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7"];
  for (i = 0; i < n; i++) {
    m.put(i & 511, i);
    m.put(keys[i & 7] + (i & 63), i);
    v = m.get((i * 5) & 511);
    if (v != undefined) h = (h + v) | 0;
    if ((i & 15) == 0) m.remove(i & 511);
  }
  return (h + m._size + m._modCount) | 0;
}

bench("fiber.alloc",           k_fiber_alloc,           300000, linear);
bench("fiber.clone_alt",       k_fiber_clone_alt,       300000, linear);
bench("fiber.bubble",          k_fiber_bubble,          600000, linear);
bench("tree.walk_iter",        k_tree_walk_iter,        300000, linear);
bench("tree.commit_rec",       k_tree_commit_rec,       400000, linear);
bench("tree.commit_try",       k_tree_commit_try,       400000, linear);
bench("reconcile.array",       k_reconcile_array,       300000, linear);
bench("reconcile.map",         k_reconcile_map,         100000, linear);
bench("call.try_finally_var",  k_call_try_finally_var, 1000000, linear);
bench("call.try_catch",        k_call_try_catch,       1000000, linear);
bench("call.arguments",        k_call_arguments,        400000, linear);
bench("call.deep_chain",       k_call_deep_chain,      1000000, linear);
bench("call.method_mega",      k_call_method_mega,     1000000, linear);
bench("call.callbacks",        k_call_callbacks,        100000, linear);
bench("call.bound",            k_call_bound,            300000, linear);
bench("call.fn_call_apply",    k_call_fn_call_apply,    500000, linear);
bench("exc.throw_depth",       k_exc_throw_depth,        60000, linear);
bench("props.forin_copy",      k_props_forin_copy,      300000, linear);
bench("props.create_element",  k_props_create_element,  200000, linear);
bench("props.shallow_equal",   k_props_shallow_equal,   200000, linear);
bench("props.diff",            k_props_diff,             30000, linear);
bench("props.assign",          k_props_assign,          300000, linear);
bench("props.spread",          k_props_spread,          300000, linear);
bench("shape.mega_named",      k_shape_mega_named,     2000000, linear);
bench("shape.mega_keyed",      k_shape_mega_keyed,     2000000, linear);
bench("alloc.element",         k_alloc_element,         600000, linear);
bench("class.instance",        k_class_instance,        400000, linear);
bench("hooks.list",            k_hooks_list,            100000, linear);
bench("var.module_state",      k_var_module_state,     1000000, linear);
bench("stack.push_pop",        k_stack_push_pop,        600000, linear);
bench("bits.lanes",            k_bits_lanes,           2000000, linear);
bench("tag.typeof_dispatch",   k_tag_typeof_dispatch,  2000000, linear);
bench("eq.loose_mixed",        k_eq_loose_mixed,       2000000, linear);
bench("eq.strict_objstr",      k_eq_strict_objstr,     2000000, linear);
bench("call.method_builtin",   k_call_method_builtin,   600000, linear);
bench("call.apply_spread",     k_call_apply_spread,     200000, linear);
bench("local.captured_field",  k_local_captured_field, 2000000, linear);
bench("conv.computed_keys",    k_conv_computed_keys,   1000000, linear);
bench("iter.for_of_mixed",     k_iter_for_of_mixed,     200000, linear);
bench("parse.html",            k_parse_html,            100000, linear);
bench("parse.expr",            k_parse_expr,             60000, linear);
bench("chain.get_field",        k_chain_get_field,      2000000, linear);
bench("call.method_shapes",     k_call_method_shapes,   1000000, linear);
bench("class.this_fields",      k_class_this_fields,    1000000, linear);
bench("private.fields",         k_private_fields,        600000, linear);
bench("put.field_shapes",       k_put_field_shapes,      600000, linear);
bench("eq.string_content",      k_eq_string_content,    2000000, linear);
bench("keys.to_propkey",        k_keys_to_propkey,       400000, linear);
bench("iter.protocol",          k_iter_protocol,          60000, linear);
bench("regexp.exec",            k_regexp_exec,           100000, linear);
bench("json.walk",              k_json_walk,              40000, linear);
bench("arith.float_mix",        k_arith_float_mix,      2000000, linear);
bench("sched.tasks",            k_sched_tasks,            30000, linear);
bench("eq.loose_null_int",      k_eq_loose_null_int,    2000000, linear);
bench("constraint.virtual",     k_constraint_virtual,    300000, linear);
bench("hashmap.class",          k_hashmap_class,         500000, linear);
bench("private.vec",            k_private_vec,           600000, linear);
bench("put.computed",           k_put_computed,          200000, linear);
bench("interp.basic",           k_interp_basic,          400000, linear);
bench("bigint.mulmod",          k_bigint_mulmod,          20000, linear);
bench("keys.dynamic",           k_keys_dynamic,          600000, linear);
bench("str.build_cmp",          k_str_build_cmp,         400000, linear);
bench("hash.consts",            k_hash_consts,          2000000, linear);
bench("math.3d",                k_math3d,                300000, linear);
bench("lex.generator",          k_lex_generator,         100000, linear);
bench("keys.compound",          k_keys_compound,         600000, linear);
bench("hashmap.java",           k_hashmap_java,          300000, linear);

/* ------------------------------------------------------------------ *
 * Report (same format as compiler_bench.js).
 * ------------------------------------------------------------------ */

var i, r;
for (i = 0; i < results.length; i++) {
  r = results[i];
  var sc = r.ms > 0 ? (r.n / r.ms) : 0;
  print("##CB2## " + r.name + " " + (r.ms > 0 ? r.ms.toFixed(5) : r.ms) + " " + r.n + " " + r.sum + " " +
        sc.toFixed(1) + " " + (r.inner | 0) + " " + (r.span || 0) + (r.bad ? " WRONG" : ""));
}
var logsum = 0, cnt = 0;
for (i = 0; i < results.length; i++) {
  r = results[i];
  if (r.bad || !(r.ms > 0)) continue;
  logsum += Math.log(r.ms);
  cnt++;
}
var geo = cnt ? Math.exp(logsum / cnt) : 0;
print("##CBSUM## kernels " + results.length + " scored " + cnt + " failed " + failures.length + " warns " + warns.length);
for (i = 0; i < failures.length; i++) print("##CBFAIL## " + failures[i]);
for (i = 0; i < warns.length; i++) print("##CBWARN## " + warns[i]);
if (CB_CALIBRATE) {
  var parts = [];
  for (i = 0; i < results.length; i++)
    if (results[i].inner) parts.push('"' + results[i].name + '":' + results[i].inner);
  print("##CBINNER## var CB_INNER = {" + parts.join(",") + "};");
}
if (failures.length) print("Alert: " + failures.length + " kernel(s) computed the wrong answer");
print("Geomean-ms: " + geo.toFixed(4));
print("Score: " + (cnt ? (10000 / geo).toFixed(2) : 0));
