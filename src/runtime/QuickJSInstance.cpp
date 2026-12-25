/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "QuickJSInstance.h"

#include "QuickJSRuntimeFactory.h"

#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
#include <cxxreact/MessageQueueThread.h>

#include "QuickJSAotCode.h"
#include "QuickJSRuntime.h"
#elif defined(RNQJS_AOT_UNIT) && RNQJS_AOT_UNIT
#include "QuickJSAotCode.h"
#include "QuickJSRuntime.h"
#endif

#if defined(RNQJS_ENABLE_CDP) && RNQJS_ENABLE_CDP
#include "QuickJSInspector.h"
#endif

namespace facebook::react {

std::unique_ptr<JSRuntime> QuickJSInstance::createJSRuntime(
    std::shared_ptr<MessageQueueThread> msgQueueThread) noexcept {
  // The debugger's work on the JS thread is routed through React Native's
  // RuntimeExecutor; the message queue thread serves only the AOT service of
  // a profile build.
  auto config = config_;
#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
  std::unique_ptr<qjs::AotCodeService> aotCode;
  config.onEngineCreated = [&aotCode](::JSRuntime *rt) {
    aotCode = qjs::AotCodeService::prepare(rt);
  };
#endif
  auto runtime = qjs::makeQuickJSRuntime(std::move(config));

#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
  if (auto *quickjs = dynamic_cast<qjs::QuickJSRuntime *>(runtime.get());
      quickjs != nullptr && aotCode != nullptr && msgQueueThread != nullptr) {
    std::weak_ptr<MessageQueueThread> queue = msgQueueThread;
    aotCode->start(*quickjs, [queue](std::function<void()> work) {
      if (auto q = queue.lock()) q->runOnQueue(std::move(work));
    });
  }
#else
  (void)msgQueueThread;
#endif

#if defined(RNQJS_AOT_UNIT) && RNQJS_AOT_UNIT
  if (auto *quickjs = dynamic_cast<qjs::QuickJSRuntime *>(runtime.get()))
    qjs::reportAotUnit(quickjs->runtime());
#endif

#if defined(RNQJS_ENABLE_CDP) && RNQJS_ENABLE_CDP
  if (config_.enableDebugger) {
    return std::make_unique<qjs::QuickJSInspectorRuntime>(std::move(runtime));
  }
#endif

  // JSIRuntimeHolder's base class vends a FallbackRuntimeTargetDelegate, which
  // is the honest answer for a runtime that was never instrumented: DevTools
  // still gets the Runtime domain through generic JSI, and the Debugger domain
  // reports that it cannot bind breakpoints.
  return std::make_unique<JSIRuntimeHolder>(std::move(runtime));
}

}  // namespace facebook::react
