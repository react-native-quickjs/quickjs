package com.napi

import com.facebook.react.ReactPackage
import com.facebook.react.bridge.NativeModule
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.uimanager.ViewManager

/**
 * Android entry point for react-native-quickjs-napi.
 *
 * Deliberately empty. Unlike the other modules in this repository, node-api
 * installs no JavaScript global and calls nothing on the Java side -- it is a
 * C ABI that OTHER native modules link against. This class exists so the
 * package can be autolinked and so its native library is packaged into the
 * APK; it contributes no NativeModule and no ViewManager.
 *
 * If you are looking for where an addon gets registered, it is not here: see
 * the README, "How napi_register_module_v1 gets called".
 */
class NapiPackage : ReactPackage {
  override fun createNativeModules(context: ReactApplicationContext): List<NativeModule> =
    emptyList()

  override fun createViewManagers(context: ReactApplicationContext): List<ViewManager<*, *>> =
    emptyList()
}
