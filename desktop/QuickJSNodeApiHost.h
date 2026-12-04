// Node-API host integration for the QuickJS engine on react-native-gpui: the
// worker pool behind async work and the JS-thread dispatcher behind thread-safe
// functions, handed to the env as a qjs_napi_host.
//
// Adapted from `react-native-node-api` (MIT), `cpp/HermesNapiHost.hpp` and
// `cpp/HermesNapiHost.cpp`, as @react-native-gpui/hermes adapted it:
//   https://github.com/callstack/react-native-node-api
// Copyright (c) Callstack, licensed under the MIT License.
#pragma once

// The host-integration interface of @react-native-quickjs/napi.
#include <rnqjs_napi.h>

#include <functional>
#include <memory>

namespace qjs::desktop {

/// Provides the `qjs_napi_host` integration for the Node-API environment of a
/// runtime: a worker pool backing
/// napi_queue_async_work / napi_cancel_async_work and a JS-thread dispatcher
/// backing thread-safe functions.
///
/// One instance exists per React Native runtime. The JS-thread hop is
/// type-erased as `JsDispatcher` (backed by CallInvoker::invokeAsync in the
/// app) so this class has no React Native dependencies and its threading
/// machinery can be exercised by plain C++ tests.
class HostContext : public std::enable_shared_from_this<HostContext> {
 public:
  /// Dispatches a function onto the JS thread, returning whether it was
  /// accepted for delivery. Implementations must be safe to call from
  /// arbitrary threads, must never run the function inline and must deliver
  /// accepted functions one at a time, in order, on the single JS thread.
  /// Returning false (and dropping the function) is only acceptable once the
  /// JS runtime is gone — callers use the verdict to report outcomes
  /// truthfully, e.g. cancel_work only claims success while the cancelled
  /// completion can actually be delivered.
  using JsDispatcher = std::function<bool(std::function<void()>&&)>;

  static std::shared_ptr<HostContext> create(JsDispatcher dispatchToJs);

  /// Keep `context` alive for the remaining lifetime of the process. The env
  /// reads the host struct while it is torn down, after its cleanup hooks have
  /// run (finalizing thread-safe functions), so no cleanup hook can tell us
  /// when the env is done with the struct. Retaining the context forever guarantees the documented
  /// contract that the struct outlives every env it was passed to, at the
  /// cost of a small allocation per React Native runtime (i.e. per reload).
  static void retainForProcessLifetime(std::shared_ptr<HostContext> context);

  /// The struct to pass to qjs_create_napi_env_for_context. Owned by this
  /// context.
  qjs_napi_host* host() {
    return &host_;
  }

  bool dispatchToJs(std::function<void()>&& fn) {
    return dispatchToJs_(std::move(fn));
  }

  // host_.data points at this object and the static callbacks cast it back,
  // so a copied or moved instance would service callbacks meant for another.
  HostContext(const HostContext&) = delete;
  HostContext& operator=(const HostContext&) = delete;

 private:
  explicit HostContext(JsDispatcher dispatchToJs);

  static void postWork(
      void* loop_data,
      void* work_data,
      void (*execute)(void* work_data),
      void (*complete)(void* work_data, napi_status status)) noexcept;
  static bool cancelWork(void* loop_data, void* work_data) noexcept;
  static void postTask(
      void* loop_data,
      void* task_data,
      void (*callback)(void* task_data)) noexcept;
  static void fatalException(void* data, napi_env env, napi_value err) noexcept;

  JsDispatcher dispatchToJs_;
  qjs_napi_host host_;
  // Reentrancy guard for fatalException(): true for the duration of routing
  // an error through ErrorUtils.reportFatalError. fatalException always runs
  // synchronously on the JS thread (see its doc comment), so a plain member
  // — no atomics or thread_local — is sufficient to detect a handler that
  // itself triggers napi_fatal_exception before the outer call returns.
  bool inFatalException_ = false;
};

} // namespace qjs::desktop
