#pragma once

#include <jsi/jsi.h>

#include <functional>
#include <memory>
#include <string>

namespace facebook::react {
class CallInvoker;
} // namespace facebook::react

namespace qjs::desktop {

/// Builds the engine's NodeAddons loader (GpuiJsEngine.h) for one runtime: a
/// function that loads the `.node` file at an absolute path into the runtime's
/// Node-API environment and returns its exports. Throws jsi::JSError on
/// failure.
std::function<facebook::jsi::Value(facebook::jsi::Runtime&, const std::string&)>
makeNodeAddonLoader(std::shared_ptr<facebook::react::CallInvoker> jsInvoker);

} // namespace qjs::desktop
