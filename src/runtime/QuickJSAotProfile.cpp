/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "QuickJSAotProfile.h"

#include "QuickJSRuntime.h"

#include <quickjs.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <process.h>
#define RNQJS_GETPID _getpid
#else
#include <unistd.h>
#define RNQJS_GETPID getpid
#endif

namespace fs = std::filesystem;

namespace qjs {

namespace {

// Shared by the watcher thread, the dumps it posts to the JS thread and the
// teardown hook. `runtime` is cleared under the lock before the runtime is
// freed, so a dump still queued when the app reloads does nothing.
struct ServiceState {
  std::mutex lock;
  std::condition_variable wake;
  JSRuntime *runtime{nullptr};
  bool stop{false};
  unsigned dumps{0};
  fs::path dir;
};

std::string appName() {
#if defined(__linux__)
  std::error_code ec;
  auto exe = fs::read_symlink("/proc/self/exe", ec);
  if (!ec) return exe.filename().string();
#elif defined(__APPLE__)
  if (const char *name = getprogname()) return name;
#endif
  return "app";
}

std::string jsonString(const std::string &s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    if (static_cast<unsigned char>(c) >= 0x20) out += c;
  }
  return out + "\"";
}

// Writes `text` to `path` through a temporary file and a rename, so a reader
// never sees it half-written.
void writeWhole(const fs::path &path, const std::string &text) {
  fs::path tmp = path;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << text;
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
}

void dumpOnJsThread(const std::shared_ptr<ServiceState> &state) {
  std::lock_guard<std::mutex> guard(state->lock);
  if (state->runtime == nullptr) return;
  const fs::path profile = state->dir / "profile.qjsprof";
  const int rc = JS_AotProfileDump(state->runtime, profile.string().c_str());
  ++state->dumps;
  writeWhole(state->dir / "done",
             std::to_string(state->dumps) + (rc == 0 ? " ok\n" : " failed\n"));
}

}  // namespace

std::string aotProfileBaseDir() {
  if (const char *dir = std::getenv("RNQJS_AOT_PROFILE_DIR"); dir && *dir)
    return dir;
  fs::path base;
#if defined(_WIN32)
  if (const char *local = std::getenv("LOCALAPPDATA")) base = local;
#elif defined(__APPLE__)
  if (const char *home = std::getenv("HOME"))
    base = fs::path(home) / "Library" / "Caches";
#else
  if (const char *cache = std::getenv("XDG_CACHE_HOME"); cache && *cache)
    base = cache;
  else if (const char *home = std::getenv("HOME"))
    base = fs::path(home) / ".cache";
#endif
  if (base.empty()) base = fs::temp_directory_path();
  return (base / "react-native-quickjs" / "aot").string();
}

void startAotProfileService(
    QuickJSRuntime &runtime,
    std::function<void(std::function<void()>)> runOnJsThread,
    std::string base) {
  auto state = std::make_shared<ServiceState>();
  const std::string app = appName();
  const long pid = static_cast<long>(RNQJS_GETPID());
  state->dir = fs::path(base.empty() ? aotProfileBaseDir() : base) /
               (app + "-" + std::to_string(pid));
  std::error_code ec;
  fs::create_directories(state->dir, ec);
  if (ec) {
    std::fprintf(stderr,
                 "react-native-quickjs: cannot create the AOT profile "
                 "directory %s: %s\n",
                 state->dir.string().c_str(), ec.message().c_str());
    return;
  }
  fs::remove(state->dir / "request", ec);
  const fs::path profile = state->dir / "profile.qjsprof";
  if (JS_AotProfileEnable(runtime.runtime(), profile.string().c_str()) != 0) {
    std::fprintf(stderr,
                 "react-native-quickjs: this engine has no AOT profiler; "
                 "no profile is recorded\n");
    return;
  }
  state->runtime = runtime.runtime();
  writeWhole(state->dir / "session.json",
             "{\"app\": " + jsonString(app) + ", \"pid\": " +
                 std::to_string(pid) + ", \"started\": " +
                 std::to_string(static_cast<long long>(std::time(nullptr))) +
                 "}\n");
  std::fprintf(stderr,
               "react-native-quickjs: recording an AOT profile in %s\n",
               state->dir.string().c_str());

  auto watcher = std::make_shared<std::thread>([state, runOnJsThread] {
    std::unique_lock<std::mutex> guard(state->lock);
    while (!state->stop) {
      state->wake.wait_for(guard, std::chrono::milliseconds(250));
      if (state->stop) break;
      std::error_code err;
      if (!fs::exists(state->dir / "request", err)) continue;
      fs::remove(state->dir / "request", err);
      guard.unlock();
      runOnJsThread([state] { dumpOnJsThread(state); });
      guard.lock();
    }
  });
  runtime.addTeardownHook([state, watcher] {
    {
      std::lock_guard<std::mutex> guard(state->lock);
      state->stop = true;
      state->runtime = nullptr;
    }
    state->wake.notify_all();
    if (watcher->joinable()) watcher->join();
  });
}

}  // namespace qjs
