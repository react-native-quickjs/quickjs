/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <functional>
#include <string>

struct JSRuntime;

namespace qjs {

class QuickJSRuntime;

/// What a build that records for the AOT compiler hands to
/// `react-native-quickjs aot pull`, and when. A running app has a session
/// directory, `<base>/<app>-<pid>/`, holding:
///
///   session.json      the app, its pid and start time, written at start, and
///                     `fields`
///   request           created by `aot pull` to ask for the recording; the
///                     session deletes it and calls `write`
///   done              rewritten after each requested recording, with its
///                     number
///
/// and the files `write` makes.
struct AotSession {
  std::string dir;
  /// More members of session.json, each with a comma in front.
  std::string fields;
  /// Writes the recording into `dir`; true when all of it is there. Runs on
  /// the JS thread.
  std::function<bool(JSRuntime *)> write;
  /// Call `write` when the runtime is destroyed as well.
  bool writeAtTeardown{false};
};

/// Creates the session directory of this process under `base` (empty: the
/// default, `aotBaseDir`) and returns it, or "" when it cannot be created.
std::string createAotSessionDir(const std::string &base = {});

/// Announces the session and answers requests until the runtime is destroyed.
///
/// A watcher thread polls for `request` and posts the work to the JS thread
/// through `runOnJsThread`, since what is recorded belongs to the runtime. It
/// stops in the runtime's teardown hooks.
void startAotSession(
    QuickJSRuntime &runtime,
    std::function<void(std::function<void()>)> runOnJsThread,
    AotSession session);

/// Where sessions are created: `RNQJS_AOT_PROFILE_DIR` when set, then what
/// `setAotBaseDir` was given, otherwise the user's cache directory
/// (`$XDG_CACHE_HOME` or `~/.cache` on Linux, `~/Library/Caches` on Apple
/// systems, `%LOCALAPPDATA%` on Windows) under `react-native-quickjs/aot`.
std::string aotBaseDir();

/// For a platform that tells an app its directories at run time (Android).
void setAotBaseDir(std::string dir);

/// The name sessions and saved state of this app go by.
std::string aotAppName();

}  // namespace qjs
