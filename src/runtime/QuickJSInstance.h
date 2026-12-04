/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <react/runtime/JSRuntimeFactory.h>

#include <memory>
#include <utility>

#include "QuickJSRuntimeConfig.h"

namespace facebook::react {

class MessageQueueThread;

/**
 * The React Native engine entry point: hands a QuickJS-backed jsi::Runtime to
 * ReactInstance. Shared by the Android and Apple layers, which do nothing but
 * construct this and pass it through.
 */
class QuickJSInstance : public JSRuntimeFactory {
 public:
  /**
   * Default construction turns the debugger on in debug builds.
   *
   * Decided here rather than in the two platform layers, which would otherwise
   * each need the same decision and fail silently on getting it wrong: the app
   * runs, DevTools attaches, and no breakpoint ever binds -- on that platform
   * only.
   *
   * It cannot be deferred until a frontend connects. Statement traps are
   * emitted at parse time, so a runtime that was not instrumented before the
   * bundle ran cannot be made debuggable afterwards. "Is this app debuggable?"
   * is therefore a build-time question, and the honest default is yes in debug
   * and no in release -- matching where React Native enables its own inspector.
   */
  QuickJSInstance() : config_(appConfig()) {}

  explicit QuickJSInstance(qjs::QuickJSRuntimeConfig config)
      : config_(std::move(config)) {}

  ~QuickJSInstance() override = default;

  /// Exposed so an embedder building a config by hand can ask for the same
  /// answer rather than re-deriving it. DEBUG is what CocoaPods defines for
  /// Debug configurations and NDEBUG what CMake defines for Release; neither
  /// platform sets the other's macro, so both are checked.
  static constexpr bool debuggerEnabledByDefault() {
#if !defined(RNQJS_ENABLE_CDP) || !RNQJS_ENABLE_CDP
    // No debugger compiled into this binary, so setting the flag would only buy
    // parse-time instrumentation nothing can use.
    return false;
#elif (defined(DEBUG) && DEBUG) || !defined(NDEBUG)
    return true;
#else
    return false;
#endif
  }

  /// The config the app asked for: the "react-native-quickjs".runtime options
  /// of its package.json, which the build passes in as RNQJS_CFG_* defines,
  /// over the engine defaults, and the debugger default above.
  static qjs::QuickJSRuntimeConfig appConfig() {
    qjs::QuickJSRuntimeConfig config;
    config.enableDebugger = debuggerEnabledByDefault();
#ifdef RNQJS_CFG_MEMORY_LIMIT
    config.memoryLimit = RNQJS_CFG_MEMORY_LIMIT;
#endif
#ifdef RNQJS_CFG_STACK_SIZE
    config.stackSize = RNQJS_CFG_STACK_SIZE;
#endif
#ifdef RNQJS_CFG_GC_DEFER
    config.deferGC = RNQJS_CFG_GC_DEFER != 0;
#endif
#ifdef RNQJS_CFG_GC_IDLE_GAP_MS
    config.gcIdleGapMs = RNQJS_CFG_GC_IDLE_GAP_MS;
#endif
#ifdef RNQJS_CFG_GC_MAX_DEFERRAL_MS
    config.gcMaxDeferralMs = RNQJS_CFG_GC_MAX_DEFERRAL_MS;
#endif
#ifdef RNQJS_CFG_GC_PRESSURE_BYTES
    config.gcPressureBytes = RNQJS_CFG_GC_PRESSURE_BYTES;
#endif
    return config;
  }

  std::unique_ptr<JSRuntime> createJSRuntime(
      std::shared_ptr<MessageQueueThread> msgQueueThread) noexcept override;

 private:
  qjs::QuickJSRuntimeConfig config_;
};

}  // namespace facebook::react
