/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// A small stand-in for an app: a runtime made as QuickJSInstance makes it, a
// bytecode bundle, and a JavaScript thread that works off a queue.
//
//   aot-jit-app <bundle.bc> [--wait]
//
// --wait keeps the app running after the bundle, until the file `<bundle>.quit`
// is there, calling the bundle's `tick` as an app's timers would.

#include <jsi/jsi.h>
#include <quickjs.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>

#include "QuickJSAotCode.h"
#include "QuickJSRuntime.h"
#include "QuickJSRuntimeFactory.h"

namespace {

struct Queue {
  std::mutex lock;
  std::condition_variable wake;
  std::deque<std::function<void()>> work;

  void post(std::function<void()> f) {
    {
      std::lock_guard<std::mutex> guard(lock);
      work.push_back(std::move(f));
    }
    wake.notify_one();
  }

  void runFor(std::chrono::milliseconds time) {
    std::unique_lock<std::mutex> guard(lock);
    wake.wait_for(guard, time, [this] { return !work.empty(); });
    while (!work.empty()) {
      auto f = std::move(work.front());
      work.pop_front();
      guard.unlock();
      f();
      guard.lock();
    }
  }
};

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  const std::string bundle = argv[1];
  std::ifstream in(bundle, std::ios::binary);
  std::string code{std::istreambuf_iterator<char>(in), {}};
  Queue queue;

  qjs::QuickJSRuntimeConfig config;
#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
  std::unique_ptr<qjs::AotCodeService> service;
  config.onEngineCreated = [&service](JSRuntime *rt) {
    service = qjs::AotCodeService::prepare(rt);
  };
#endif
  auto runtime = qjs::makeQuickJSRuntime(config);
  auto &quickjs = dynamic_cast<qjs::QuickJSRuntime &>(*runtime);
#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
  if (!service) return 3;
  service->start(
      quickjs, [&queue](std::function<void()> f) { queue.post(std::move(f)); });
#endif
  runtime->evaluateJavaScript(
      std::make_shared<facebook::jsi::StringBuffer>(std::move(code)), bundle);
#if defined(RNQJS_AOT_UNIT) && RNQJS_AOT_UNIT
  qjs::reportAotUnit(quickjs.runtime());
  std::printf("unit %d\n", JS_GetJITUnitState(quickjs.runtime()));
#else
  (void)quickjs;
#endif
  auto result = [&runtime] {
    return runtime->global()
        .getProperty(*runtime, "result")
        .toString(*runtime)
        .utf8(*runtime);
  };
  std::printf("result %s\n", result().c_str());
  std::fflush(stdout);
  if (argc > 2 && std::string(argv[2]) == "--wait") {
    int ticks = 0;
    while (!std::filesystem::exists(bundle + ".quit")) {
      runtime->global().getPropertyAsFunction(*runtime, "tick").call(*runtime);
      ++ticks;
      queue.runFor(std::chrono::milliseconds(20));
    }
    std::printf("ticks %s %s\n", ticks > 0 ? "yes" : "no", result().c_str());
  }
  return 0;
}
