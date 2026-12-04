// The QuickJS implementation of core's NodeAddons engine capability
// (GpuiJsEngine.h): one Node-API environment per runtime, shared by every
// addon, and a loader that dlopens a stock `.node` library into it and hands
// the exports back to JSI.
//
// The body follows @react-native-gpui/hermes's HermesNodeAddons.cpp, itself
// ported from `react-native-node-api`'s `CxxNodeApiHostModule::loadNodeAddon`
// (MIT, Copyright (c) Callstack): https://github.com/callstack/react-native-node-api
#include "QuickJSNodeAddons.h"
#include "QuickJSNodeApiHost.h"

#include <QuickJSModule.h>
#include <ReactCommon/CallInvoker.h>
#include <node_api.h>
#include <rnqjs_napi.h>

#include <cassert>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

namespace qjs::desktop {
namespace {

/// Renders the exception left pending on `env` as a message, clearing it so the
/// env is usable again. Empty if the exception cannot be read.
std::string takePendingExceptionMessage(napi_env env) {
  napi_value error = nullptr;
  if (napi_get_and_clear_last_exception(env, &error) != napi_ok ||
      error == nullptr) {
    return {};
  }
  napi_value asString = nullptr;
  if (napi_coerce_to_string(env, error, &asString) != napi_ok) {
    return {};
  }
  size_t length = 0;
  if (napi_get_value_string_utf8(env, asString, nullptr, 0, &length) !=
      napi_ok) {
    return {};
  }
  std::string message(length, '\0');
  if (napi_get_value_string_utf8(
          env, asString, message.data(), length + 1, &length) != napi_ok) {
    return {};
  }
  message.resize(length);
  return message;
}

/// The env of one runtime: made by the first load, freed by the runtime's
/// teardown hook before its context goes away.
struct RuntimeEnv {
  napi_env env = nullptr;
};

napi_env envFor(
    facebook::jsi::Runtime& rt,
    HostContext& hostContext,
    RuntimeEnv& state,
    const std::string& absolutePath) {
  if (state.env != nullptr) {
    return state.env;
  }
  JSContext* context = qjs::contextFromRuntime(rt);
  if (context == nullptr) {
    throw facebook::jsi::JSError(
        rt,
        "Cannot load '" + absolutePath +
            "': this runtime is not a QuickJS runtime, so no Node-API "
            "environment can be created for it");
  }
  napi_env env = nullptr;
  if (qjs_create_napi_env_for_context(&env, context, hostContext.host()) !=
          napi_ok ||
      env == nullptr) {
    throw facebook::jsi::JSError(
        rt,
        "Cannot load '" + absolutePath +
            "': no Node-API environment could be created for this runtime");
  }
  state.env = env;
  qjs::addRuntimeTeardownHook(rt, [&state] {
    qjs_free_napi_env(state.env);
    state.env = nullptr;
  });
  return env;
}

facebook::jsi::Value loadAddon(
    facebook::jsi::Runtime& rt,
    HostContext& hostContext,
    RuntimeEnv& state,
    const std::string& absolutePath) {
  napi_env env = envFor(rt, hostContext, state, absolutePath);

  // A name to reference the exports object by from JSI. The address of the
  // path string's buffer is unique for the duration of this call.
  char generatedName[48];
  std::snprintf(
      generatedName,
      sizeof(generatedName),
      "RN$NodeAddon_%p",
      static_cast<const void*>(absolutePath.data()));

  napi_handle_scope scope = nullptr;
  napi_status status = napi_open_handle_scope(env, &scope);
  assert(status == napi_ok);
  (void)status;

  napi_value exports = nullptr;
  status = qjs_napi_load_module(env, absolutePath.c_str(), &exports);
  if (status == napi_ok) {
    napi_value global = nullptr;
    status = napi_get_global(env, &global);
    assert(status == napi_ok);
    status = napi_set_named_property(env, global, generatedName, exports);
    assert(status == napi_ok);
  }

  const bool failed = status != napi_ok;
  std::string message;
  if (failed) {
    message = takePendingExceptionMessage(env);
    if (message.empty() || message == "undefined") {
      // The status is what tells "the file could not be opened" from "the
      // addon's init function failed".
      message = "Node-API status " + std::to_string(status);
    }
  }
  const napi_status closeStatus = napi_close_handle_scope(env, scope);
  assert(closeStatus == napi_ok);
  (void)closeStatus;

  if (failed) {
    throw facebook::jsi::JSError(
        rt, "Failed to load '" + absolutePath + "': " + message);
  }

  facebook::jsi::Value exportsValue =
      rt.global().getProperty(rt, generatedName);
  rt.global().setProperty(rt, generatedName, facebook::jsi::Value::undefined());
  return exportsValue;
}

} // namespace

std::function<facebook::jsi::Value(facebook::jsi::Runtime&, const std::string&)>
makeNodeAddonLoader(std::shared_ptr<facebook::react::CallInvoker> jsInvoker) {
  // CallInvoker::invokeAsync is callable from any thread, never runs the
  // function inline and delivers in order on the JS thread. The invoker holds
  // its scheduler weakly, so once the runtime is gone a dispatch is a no-op.
  // After every task the deferred finalizers run: the collector cannot run
  // them itself.
  auto state = std::make_shared<RuntimeEnv>();
  auto hostContext = HostContext::create(
      [invoker = std::move(jsInvoker),
       weakState = std::weak_ptr<RuntimeEnv>(state)](
          std::function<void()>&& fn) {
        if (!invoker) {
          std::fputs(
              "NodeAddons: dropping a task posted after runtime teardown\n",
              stderr);
          return false;
        }
        invoker->invokeAsync([fn = std::move(fn), weakState] {
          fn();
          if (auto live = weakState.lock(); live && live->env != nullptr) {
            qjs_napi_run_deferred_finalizers(live->env);
          }
        });
        return true;
      });
  // The host struct must outlive the env, which is freed with the runtime.
  HostContext::retainForProcessLifetime(hostContext);

  return [hostContext, state](
             facebook::jsi::Runtime& rt, const std::string& absolutePath) {
    return loadAddon(rt, *hostContext, *state, absolutePath);
  };
}

} // namespace qjs::desktop
