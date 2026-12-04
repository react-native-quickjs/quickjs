// Registers QuickJS with react-native-gpui (GpuiJsEngine.h): the runtime
// factory iOS and Android use, Node-API addon loading, and the app's feature
// flags.
#include "AppFeatureFlagsOverrides.h"
#include "GpuiJsEngine.h"
#include "QuickJSNodeAddons.h"

#include <QuickJSInstance.h>

#include <memory>

#ifndef RNQJS_VERSION
#define RNQJS_VERSION ""
#endif

extern "C" void rn_gpui_register_js_engine_quickjs() {
  rngpui::GpuiJsEngine engine{
      .info = {.name = "quickjs", .version = RNQJS_VERSION},
      .makeRuntimeFactory =
          [] { return std::make_shared<facebook::react::QuickJSInstance>(); },
      .nodeAddons =
          rngpui::GpuiJsEngine::NodeAddons{
              .makeLoader = qjs::desktop::makeNodeAddonLoader},
      .makeFeatureFlagsOverrides =
          [] { return std::make_unique<qjs::desktop::AppFeatureFlagsOverrides>(); },
  };
  rngpui::registerJsEngine(std::move(engine));
}
