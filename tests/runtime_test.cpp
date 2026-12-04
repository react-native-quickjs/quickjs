/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 *
 * Runtime behaviour that is not part of the JSI surface: when a deferred
 * collection is allowed to run, and which thread the engine believes it is on.
 *
 * Both are invisible from JavaScript and both have failed silently before --
 * a collection that never runs looks like a memory leak, and a stale thread
 * binding looks like a random stack overflow.
 */

#include <gtest/gtest.h>
#include <jsi/jsi.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "QuickJSRuntime.h"

#include <cstdlib>

namespace {
// The engine scans the native stack conservatively when AOT code or the young
// interpreter owns the runtime, as on desktop; QJS_STACKSCAN turns the scan on
// here so the tests run the collector the way an app does. It is read once per
// process, so it is set before any test runs.
const bool kStackScan = (setenv("QJS_STACKSCAN", "1", 0), true);
}  // namespace

using namespace facebook;
using clock_type = std::chrono::steady_clock;

namespace {

jsi::Value eval(jsi::Runtime &runtime, const std::string &source) {
  return runtime.evaluateJavaScript(
      std::make_shared<jsi::StringBuffer>(source), "runtime_test.js");
}

/// Builds and drops cycles until the engine has a collection waiting. Cycles,
/// because acyclic garbage dies at its last decref and never reaches the
/// collector at all.
bool churnUntilPending(qjs::QuickJSRuntime &runtime) {
  for (int i = 0; i < 400; i++) {
    if (JS_HasPendingGC(runtime.runtime())) {
      return true;
    }
    eval(
        runtime,
        "(function () { for (var i = 0; i < 400; i++) {"
        "  var a = {}, b = {}; a.b = b; b.a = a; } })()");
  }
  return JS_HasPendingGC(runtime.runtime());
}

/// Deferral on, idleness unreachable, pressure unreachable: the only thing that
/// can release a collection is the max-deferral valve, which is what these
/// tests are about.
qjs::QuickJSRuntimeConfig valveOnlyConfig() {
  qjs::QuickJSRuntimeConfig config;
  config.deferGC = true;
  config.gcIdleGapMs = 1000000;
  config.gcMaxDeferralMs = 50;
  config.gcPressureBytes = SIZE_MAX;
  return config;
}

}  // namespace

TEST(GCScheduling, MaxDeferralValveFires) {
  qjs::QuickJSRuntime runtime{valveOnlyConfig()};

  // Spend the first safepoint. Until one has been taken there is no previous
  // task to measure a gap from, so every safepoint reads as idle and would
  // collect before the valve was ever consulted.
  runtime.drainMicrotasks();
  ASSERT_TRUE(churnUntilPending(runtime));

  runtime.runPendingGCIfIdle(clock_type::now());
  ASSERT_TRUE(JS_HasPendingGC(runtime.runtime()))
      << "the app is not idle, so this safepoint must decline";

  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  runtime.runPendingGCIfIdle(clock_type::now());
  EXPECT_FALSE(JS_HasPendingGC(runtime.runtime()))
      << "past gcMaxDeferralMs the collection must run anyway";
}

TEST(GCScheduling, EvaluatingDoesNotRestartTheDeferralClock) {
  /*
   * The valve measures from when the collection started waiting. Evaluating a
   * script rebaselines the heap, because growth after it is what the pressure
   * rule cares about -- but it is not a collection, and resetting the wait
   * there lets an app that keeps evaluating defer a collection forever while
   * every individual safepoint looks reasonable.
   */
  qjs::QuickJSRuntime runtime{valveOnlyConfig()};
  runtime.drainMicrotasks();
  ASSERT_TRUE(churnUntilPending(runtime));

  runtime.runPendingGCIfIdle(clock_type::now());
  ASSERT_TRUE(JS_HasPendingGC(runtime.runtime()));

  eval(runtime, "1 + 1");

  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  runtime.runPendingGCIfIdle(clock_type::now());
  EXPECT_FALSE(JS_HasPendingGC(runtime.runtime()))
      << "a script ran between the two safepoints and reset the wait";
}

TEST(GCScheduling, RunPendingGCCollectsUnconditionally) {
  qjs::QuickJSRuntime runtime{valveOnlyConfig()};
  runtime.drainMicrotasks();
  ASSERT_TRUE(churnUntilPending(runtime));

  runtime.runPendingGC();
  EXPECT_FALSE(JS_HasPendingGC(runtime.runtime()));
}

/*
 * React Native builds the runtime on one thread and runs JavaScript on another.
 * Two things are keyed to the thread the engine believes it is on: the
 * recursion bound, which quickjs derives from a stack pointer captured at
 * construction, and the choice between freeing a value inline and queueing it.
 *
 * Getting the first wrong is not a clean failure. The bound is compared against
 * a stack that no longer exists, so it either rejects every call or -- worse --
 * sits past the end of the real stack and the next deep recursion runs off it.
 */
TEST(RuntimeThread, EvaluateAdoptsTheCallingThread) {
  qjs::QuickJSRuntime runtime{qjs::QuickJSRuntimeConfig{}};
  bool adopted = false;
  std::thread worker([&] {
    eval(runtime, "1 + 1");
    adopted = runtime.isOnJSThread();
  });
  worker.join();
  EXPECT_TRUE(adopted);
}

TEST(RuntimeThread, DestroyingOnAnotherThreadScansOnlyThatThreadsStack) {
  // React Native's host destroys the runtime on its reload thread. The
  // teardown GC scans the stack up to the top the engine recorded; left at the
  // creating thread's top, a destroyer whose stack lies below it walks across
  // the guard gap between the two stacks and faults.
  std::unique_ptr<qjs::QuickJSRuntime> runtime;
  std::atomic<bool> created{false};
  std::atomic<bool> destroyed{false};
  std::thread creator([&] {
    runtime = std::make_unique<qjs::QuickJSRuntime>(qjs::QuickJSRuntimeConfig{});
    eval(*runtime, "globalThis.kept = [{a: 1}, {b: 2}]; kept.length");
    created = true;
    // Alive while the runtime is destroyed, so its stack stays mapped above
    // the destroyer's.
    while (!destroyed) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  while (!created) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  std::thread destroyer([&] { runtime.reset(); });
  destroyer.join();
  destroyed = true;
  creator.join();
  EXPECT_EQ(runtime, nullptr);
}

TEST(RuntimeTeardown, ValuesHeldPastTheRuntimeAreReleasedSafely) {
  // A native module's call queued on another thread across a reload still holds
  // jsi values when React Native destroys the runtime. Teardown drops their
  // references, so the heap still empties, and releasing them afterwards
  // touches nothing that is gone.
  auto runtime =
      std::make_unique<qjs::QuickJSRuntime>(qjs::QuickJSRuntimeConfig{});
  auto object = std::make_unique<jsi::Object>(
      eval(*runtime, "({nested: {deep: [1, 2, 3]}})").getObject(*runtime));
  auto name = std::make_unique<jsi::PropNameID>(
      jsi::PropNameID::forAscii(*runtime, "nested"));
  auto text = std::make_unique<jsi::String>(
      jsi::String::createFromAscii(*runtime, "kept past teardown"));
  runtime.reset();
  object.reset();
  name.reset();
  text.reset();
  SUCCEED();
}

TEST(RuntimeThread, PrepareJavaScriptAdoptsTheCallingThread) {
  // Compiling recurses once per nesting level, so it needs a bound keyed to the
  // stack it is actually running on just as much as evaluating does.
  qjs::QuickJSRuntime runtime{qjs::QuickJSRuntimeConfig{}};
  bool adopted = false;
  std::thread worker([&] {
    runtime.prepareJavaScript(
        std::make_shared<jsi::StringBuffer>(std::string("1 + 1")), "p.js");
    adopted = runtime.isOnJSThread();
  });
  worker.join();
  EXPECT_TRUE(adopted);
}

TEST(RuntimeThread, DeepCompilationOnAWorkerThrowsRatherThanCrashing) {
  /*
   * A worker thread's stack is much smaller than the one the runtime was built
   * on -- 512 KB against 8 MB on macOS. With the bound still keyed to the
   * constructing thread, compiling something deeply nested here overruns the
   * real stack and takes the process with it. The engine must run out of budget
   * before it runs out of stack, so this has to be a catchable error.
   */
  qjs::QuickJSRuntime runtime{qjs::QuickJSRuntimeConfig{}};
  const std::string deep = std::string(400, '(') + "1" + std::string(400, ')');

  bool threwOrCompiled = false;
  std::thread worker([&] {
    try {
      runtime.prepareJavaScript(
          std::make_shared<jsi::StringBuffer>(deep), "deep.js");
      threwOrCompiled = true;  // enough stack for it; also fine
    } catch (const jsi::JSError &) {
      threwOrCompiled = true;
    }
  });
  worker.join();
  EXPECT_TRUE(threwOrCompiled);
}

/*
 * The young-object nursery and the stack scan's tables are process-wide and serve
 * one runtime at a time. Runtimes on several threads, each made and dropped over
 * and over so the nursery changes hands, allocate short-lived literals and arrays
 * and collect cycles at the same time: a runtime that carved a cell from a
 * nursery another thread had just claimed saw it freed under it.
 */
TEST(RuntimeThread, RuntimesOnSeveralThreadsAllocateAndCollectTogether) {
  constexpr int kThreads = 4, kRounds = 6;
  const std::string source =
      "(function () { var s = 0;"
      "  function lit(i) { return { a: i, b: [i, i + 1] }; }"
      "  for (var i = 0; i < 20000; i++) {"
      "    var o = lit(i), p = { q: o }; o.p = p; s += o.a + o.b[1] + p.q.a; }"
      "  return s; })()";
  // sum of i + (i + 1) + i for i < 20000
  const double expected = 3.0 * (19999.0 * 20000.0 / 2.0) + 20000.0;
  std::atomic<int> wrong{0};
  std::vector<std::thread> workers;
  for (int t = 0; t < kThreads; t++) {
    workers.emplace_back([&] {
      for (int r = 0; r < kRounds; r++) {
        qjs::QuickJSRuntime runtime{qjs::QuickJSRuntimeConfig{}};
        if (eval(runtime, source).getNumber() != expected) {
          wrong++;
        }
        JS_RunGC(runtime.runtime());
      }
    });
  }
  for (auto &w : workers) {
    w.join();
  }
  EXPECT_EQ(wrong.load(), 0);
}
