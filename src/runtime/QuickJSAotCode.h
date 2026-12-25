/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <functional>
#include <memory>
#include <string>

struct JSRuntime;

namespace qjs {

class QuickJSRuntime;

/// The code service of a build that trains the engine's compiler
/// (`"aot": {"mode": "profile"}`, which defines
/// RNQJS_AOT_CODE and builds the engine with QJS_JIT). The app itself makes
/// the machine code, because the compiler learns from the live program.
///
/// A start of the app is one of two kinds:
///
///   training   the engine watches the program; the session's `app.code` and
///              `app.code.links` are the code, compiled when `aot pull` asks
///   trial      the program runs with the code of an earlier training and
///              without the compiler, as the shipped app will; the session's
///              `app.les` says what the code took for granted and was not so,
///              and what ran often without code
///
/// `aot pull` says which kind the next start is, in `<base>/next-<app>/`:
///
///   stage      "trial" or "train"; absent: "train"
///   app.code   the code to try
///   app.les    for a training: what the trials found out
///
/// A trial whose code does not fit this engine becomes a training.
class AotCodeService {
 public:
  /// Prepares the engine. To be called right after JS_NewRuntime, before the
  /// runtime has a context (QuickJSRuntimeConfig::onEngineCreated).
  static std::unique_ptr<AotCodeService> prepare(
      JSRuntime *rt, std::string base = {});

  /// Announces the session and answers `aot pull`.
  void start(
      QuickJSRuntime &runtime,
      std::function<void(std::function<void()>)> runOnJsThread);

 private:
  std::string base_;
  bool trial_{false};
};

/// Says on the error output when code is linked into the app and the engine
/// refuses it: the app then works, slower, and nothing else would tell.
void reportAotUnit(JSRuntime *rt);

}  // namespace qjs
