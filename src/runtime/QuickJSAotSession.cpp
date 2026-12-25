/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "QuickJSAotSession.h"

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

#include "QuickJSRuntime.h"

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

// Shared by the watcher thread, the work it posts to the JS thread and the
// teardown hook. `runtime` is cleared under the lock before the runtime is
// freed, so work still queued when the app reloads does nothing.
struct SessionState {
  std::mutex lock;
  std::condition_variable wake;
  JSRuntime *runtime{nullptr};
  bool stop{false};
  unsigned answers{0};
  fs::path dir;
  std::function<bool(JSRuntime *)> write;
};

std::string &givenBaseDir() {
  static std::string dir;
  return dir;
}

std::string appName() {
#if defined(__ANDROID__)
  // Every app runs the same executable; the process is named after the app.
  std::string name;
  std::ifstream cmdline("/proc/self/cmdline", std::ios::binary);
  std::getline(cmdline, name, '\0');
  for (char &c : name)
    if (c == ':' || c == '/') c = '_';
  if (!name.empty()) return name;
#elif defined(__linux__)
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

// The lock is held.
void answer(SessionState &state) {
  const bool ok = state.write(state.runtime);
  writeWhole(
      state.dir / "done",
      std::to_string(++state.answers) + (ok ? " ok\n" : " failed\n"));
}

void answerOnJsThread(const std::shared_ptr<SessionState> &state) {
  std::lock_guard<std::mutex> guard(state->lock);
  if (state->runtime != nullptr) answer(*state);
}

}  // namespace

std::string aotAppName() {
  return appName();
}

void setAotBaseDir(std::string dir) {
  givenBaseDir() = std::move(dir);
}

std::string aotBaseDir() {
  if (const char *dir = std::getenv("RNQJS_AOT_PROFILE_DIR"); dir && *dir)
    return dir;
  if (!givenBaseDir().empty()) return givenBaseDir();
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

std::string createAotSessionDir(const std::string &base) {
  const fs::path dir =
      fs::path(base.empty() ? aotBaseDir() : base) /
      (appName() + "-" + std::to_string(static_cast<long>(RNQJS_GETPID())));
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) {
    std::fprintf(
        stderr,
        "react-native-quickjs: cannot create the AOT session "
        "directory %s: %s\n",
        dir.string().c_str(), ec.message().c_str());
    return {};
  }
  // An earlier process with this number may have left its files.
  fs::remove(dir / "request", ec);
  fs::remove(dir / "done", ec);
  return dir.string();
}

void startAotSession(
    QuickJSRuntime &runtime,
    std::function<void(std::function<void()>)> runOnJsThread,
    AotSession session) {
  auto state = std::make_shared<SessionState>();
  state->dir = session.dir;
  state->write = std::move(session.write);
  state->runtime = runtime.runtime();
  writeWhole(
      state->dir / "session.json",
      "{\"app\": " + jsonString(appName()) +
          ", \"pid\": " + std::to_string(static_cast<long>(RNQJS_GETPID())) +
          ", \"started\": " +
          std::to_string(static_cast<long long>(std::time(nullptr))) +
          session.fields + "}\n");

  auto watcher = std::make_shared<std::thread>([state, runOnJsThread] {
    std::unique_lock<std::mutex> guard(state->lock);
    while (!state->stop) {
      state->wake.wait_for(guard, std::chrono::milliseconds(250));
      if (state->stop) break;
      std::error_code err;
      if (!fs::exists(state->dir / "request", err)) continue;
      fs::remove(state->dir / "request", err);
      guard.unlock();
      runOnJsThread([state] { answerOnJsThread(state); });
      guard.lock();
    }
  });
  const bool writeAtTeardown = session.writeAtTeardown;
  runtime.addTeardownHook([state, watcher, writeAtTeardown] {
    {
      std::lock_guard<std::mutex> guard(state->lock);
      state->stop = true;
      if (writeAtTeardown && state->runtime != nullptr) answer(*state);
      state->runtime = nullptr;
    }
    state->wake.notify_all();
    if (watcher->joinable()) watcher->join();
  });
}

}  // namespace qjs
