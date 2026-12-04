/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <functional>
#include <string>

namespace qjs {

class QuickJSRuntime;

/// The AOT profile service of a profile build (`"aot": {"mode": "profile"}`,
/// which defines RNQJS_AOT_PROFILE and builds the engine with its profiler).
///
/// It turns the engine's profiler on and gives the running app a session
/// directory, `<base>/<app>-<pid>/`, holding:
///
///   session.json      the app, its pid and start time, written at start
///   profile.qjsprof   the profile; written on request, and again at teardown
///   request           created by `react-native-quickjs aot pull` to ask for a
///                     dump; the service deletes it and writes the profile
///   done              rewritten after each requested dump, with its number
///
/// A watcher thread polls for `request` and posts the dump to the JS thread
/// through `runOnJsThread`, since the profiler's records belong to the runtime.
/// The service stops in the runtime's teardown hooks, before the engine writes
/// the final profile.
///
/// `base` empty: the platform's default (`aotProfileBaseDir`).
void startAotProfileService(
    QuickJSRuntime &runtime,
    std::function<void(std::function<void()>)> runOnJsThread,
    std::string base = {});

/// Where sessions are created by default: `RNQJS_AOT_PROFILE_DIR` when set,
/// otherwise the user's cache directory (`$XDG_CACHE_HOME` or `~/.cache` on
/// Linux, `~/Library/Caches` on macOS, `%LOCALAPPDATA%` on Windows) under
/// `react-native-quickjs/aot`.
std::string aotProfileBaseDir();

}  // namespace qjs
