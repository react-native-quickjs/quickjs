/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "JQuickJSInstance.h"

#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
#include "QuickJSAotSession.h"
#endif

namespace facebook::react {

#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
namespace {

struct JFile : jni::JavaClass<JFile> {
  static constexpr auto kJavaDescriptor = "Ljava/io/File;";
};
struct JApplication : jni::JavaClass<JApplication> {
  static constexpr auto kJavaDescriptor = "Landroid/app/Application;";
};
struct JActivityThread : jni::JavaClass<JActivityThread> {
  static constexpr auto kJavaDescriptor = "Landroid/app/ActivityThread;";
};

// Sessions go to the app's directory on shared storage: adb can read and write
// there without the app being debuggable, which a release build is not.
void useExternalFilesDir() {
  const auto thread = JActivityThread::javaClassStatic();
  const auto app = thread->getStaticMethod<JApplication::javaobject()>(
      "currentApplication")(thread);
  if (!app) return;
  const auto dir = app->getClass()->getMethod<JFile::javaobject(jstring)>(
      "getExternalFilesDir")(app, static_cast<jstring>(nullptr));
  if (!dir) return;
  const auto path =
      dir->getClass()->getMethod<jstring()>("getAbsolutePath")(dir);
  qjs::setAotBaseDir(path->toStdString() + "/react-native-quickjs/aot");
}

}  // namespace
#endif

jni::local_ref<JQuickJSInstance::jhybriddata> JQuickJSInstance::initHybrid(
    jni::alias_ref<jclass>) {
  return makeCxxInstance();
}

std::unique_ptr<JSRuntime> JQuickJSInstance::createJSRuntime(
    std::shared_ptr<MessageQueueThread> msgQueueThread) noexcept {
#if defined(RNQJS_AOT_CODE) && RNQJS_AOT_CODE
  try {
    useExternalFilesDir();
  } catch (const std::exception &) {
    // The default directory is used: the app trains, and only root can pull.
  }
#endif
  return instance_.createJSRuntime(std::move(msgQueueThread));
}

void JQuickJSInstance::registerNatives() {
  registerHybrid(
      {makeNativeMethod("initHybrid", JQuickJSInstance::initHybrid)});
}

}  // namespace facebook::react
