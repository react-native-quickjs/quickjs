/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "QuickJSAotCode.h"

// Compiled in every Apple build, which takes all sources of this directory.
#if (defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE) || \
    (defined(RNQJS_AOT_UNIT) && RNQJS_AOT_UNIT)

#include <quickjs.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "QuickJSAotSession.h"
#include "QuickJSRuntime.h"

#ifdef __ANDROID__
#include <android/log.h>
#define RNQJS_AOT_LOG(...) \
  __android_log_print(ANDROID_LOG_WARN, "ReactNativeQuickJS", __VA_ARGS__)
#else
#define RNQJS_AOT_LOG(...)                                     \
  (std::fprintf(stderr, "react-native-quickjs: " __VA_ARGS__), \
   std::fputc('\n', stderr))
#endif

namespace fs = std::filesystem;

namespace qjs {

void reportAotUnit(JSRuntime *rt) {
  if (JS_GetJITUnitState(rt) < 0) {
    RNQJS_AOT_LOG(
        "the code compiled ahead of time was made for another engine build or "
        "processor and is not used; the app runs in the interpreter");
  }
}

#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE

namespace {

// The processor and system the code is for, as scripts/aot/jit.js names them.
constexpr const char *kTarget =
#if defined(__ANDROID__)
    "android-"
#elif defined(__APPLE__) && \
    defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__)
    "ios-"
#elif defined(__APPLE__)
    "darwin-"
#else
    "linux-"
#endif
#if defined(__ANDROID__) && defined(__aarch64__)
    "arm64-v8a";
#elif defined(__ANDROID__)
    "x86_64";
#elif defined(__aarch64__)
    "arm64";
#else
    "x64";
#endif

std::string firstWord(const fs::path &file) {
  std::ifstream in(file);
  std::string word;
  in >> word;
  return word;
}

}  // namespace

std::unique_ptr<AotCodeService> AotCodeService::prepare(
    JSRuntime *rt, std::string base) {
  std::unique_ptr<AotCodeService> service(new AotCodeService());
  service->base_ = base.empty() ? aotBaseDir() : std::move(base);
  const fs::path next = fs::path(service->base_) / ("next-" + aotAppName());
  if (firstWord(next / "stage") == "trial") {
    if (JS_LoadJITCode(rt, (next / "app.code").string().c_str()) == 0) {
      service->trial_ = true;
      return service;
    }
    RNQJS_AOT_LOG("the code to try does not fit this engine; training again");
  }
  const fs::path lessons = next / "app.les";
  std::error_code ec;
  const bool learned = fs::exists(lessons, ec);
  if (JS_StartJITTraining(rt, learned ? lessons.string().c_str() : nullptr) !=
      0) {
    RNQJS_AOT_LOG("this engine cannot train here; no code will be made");
    return nullptr;
  }
  return service;
}

void AotCodeService::start(
    QuickJSRuntime &runtime,
    std::function<void(std::function<void()>)> runOnJsThread) {
  AotSession session;
  session.dir = createAotSessionDir(base_);
  if (session.dir.empty()) return;
  session.fields = std::string(", \"kind\": \"code\", \"stage\": \"") +
                   (trial_ ? "trial" : "train") + "\", \"target\": \"" +
                   kTarget + "\", \"engine\": \"" + JS_GetJITBuildID() + "\"";
  const std::string file =
      (fs::path(session.dir) / (trial_ ? "app.les" : "app.code")).string();
  std::error_code ec;
  for (const char *name : {"app.les", "app.code", "app.code.links"})
    fs::remove(fs::path(session.dir) / name, ec);
  session.write = [file, trial = trial_](JSRuntime *rt) {
    return (trial ? JS_WriteJITLessons(rt, file.c_str())
                  : JS_WriteJITCode(rt, file.c_str())) == 0;
  };
  session.writeAtTeardown = true;
  RNQJS_AOT_LOG(
      "%s, session %s",
      trial_ ? "trying the code of an earlier training"
             : "training the compiler",
      session.dir.c_str());
  startAotSession(runtime, std::move(runOnJsThread), std::move(session));
}

#endif  // RNQJS_AOT_CODE

}  // namespace qjs

#endif
