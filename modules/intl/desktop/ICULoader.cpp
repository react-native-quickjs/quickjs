/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

/*
 * Finds the system ICU and fills the function table in ICULoader.h.
 *
 *   Linux    libicui18n.so.N and libicuuc.so.N, N from 100 down to 64. The
 *            symbols carry the version suffix ("ucol_open_78"); the plain
 *            name is tried as well, for an ICU built without renaming.
 *   macOS    /usr/lib/libicucore.A.dylib, plain names.
 *   Windows  icu.dll from System32 (Windows 10 1903 and later), else the
 *            icuuc.dll + icuin.dll pair of Windows 10 1703-1809. Plain names.
 */

#include "ICULoader.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <string>

namespace rnqjs::intl::icu {

namespace {

constexpr int kMinimumVersion = 64;

#ifdef _WIN32
using Library = HMODULE;
void *findSymbol(Library library, const std::string &name) {
  return reinterpret_cast<void *>(GetProcAddress(library, name.c_str()));
}
void closeLibrary(Library library) {
  FreeLibrary(library);
}
Library openSystemLibrary(const wchar_t *name) {
  return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}
#else
using Library = void *;
void *findSymbol(Library library, const std::string &name) {
  return dlsym(library, name.c_str());
}
void closeLibrary(Library library) {
  dlclose(library);
}
Library openLibrary(const std::string &name) {
  return dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
}
#endif

/// Looks `name` up in each library, suffixed with `_<version>` first when
/// `version` is not -1. Either library may be null.
void *resolve(Library a, Library b, const char *name, int version) {
  const Library libraries[] = {a, b};
  if (version >= 0) {
    const std::string suffixed =
        std::string(name) + "_" + std::to_string(version);
    for (Library l : libraries) {
      if (l == nullptr) continue;
      if (void *s = findSymbol(l, suffixed)) return s;
    }
  }
  for (Library l : libraries) {
    if (l == nullptr) continue;
    if (void *s = findSymbol(l, name)) return s;
  }
  return nullptr;
}

Functions gTable;

/// Fills gTable from the pair. True only when every required entry resolved
/// and the library reports ICU 64 or later.
bool fill(Library i18n, Library uc, int version) {
  Functions t{};
  bool complete = true;
#define RNQJS_ICU_FILL_REQUIRED(name, ret, params)                           \
  t.name = reinterpret_cast<decltype(t.name)>(resolve(i18n, uc, #name, version)); \
  complete = complete && t.name != nullptr;
#define RNQJS_ICU_FILL_OPTIONAL(name, ret, params) \
  t.name = reinterpret_cast<decltype(t.name)>(resolve(i18n, uc, #name, version));
  RNQJS_ICU_REQUIRED(RNQJS_ICU_FILL_REQUIRED)
  RNQJS_ICU_OPTIONAL(RNQJS_ICU_FILL_OPTIONAL)
#undef RNQJS_ICU_FILL_REQUIRED
#undef RNQJS_ICU_FILL_OPTIONAL
  if (!complete) return false;
  uint8_t v[4] = {0, 0, 0, 0};
  t.u_getVersion(v);
  if (v[0] < kMinimumVersion) return false;
  t.majorVersion = v[0];
  gTable = t;
  return true;
}

/// RNQJS_ICU_VERSION: -1 when unset (search), 0 to disable loading, else the
/// one Linux major version to try.
int requestedVersion() {
  const char *value = std::getenv("RNQJS_ICU_VERSION");
  if (value == nullptr || *value == '\0') return -1;
  char *end = nullptr;
  const long v = std::strtol(value, &end, 10);
  if (end == value || *end != '\0' || v < 0 || v > 1000) return -1;
  return static_cast<int>(v);
}

#if defined(_WIN32)

const Functions *search(int requested) {
  if (requested == 0) return nullptr;
  if (Library icu = openSystemLibrary(L"icu.dll")) {
    if (fill(icu, nullptr, -1)) return &gTable;
    closeLibrary(icu);
  }
  Library i18n = openSystemLibrary(L"icuin.dll");
  Library uc = openSystemLibrary(L"icuuc.dll");
  if (i18n != nullptr && uc != nullptr && fill(i18n, uc, -1)) return &gTable;
  if (i18n != nullptr) closeLibrary(i18n);
  if (uc != nullptr) closeLibrary(uc);
  return nullptr;
}

#elif defined(__APPLE__)

const Functions *search(int requested) {
  if (requested == 0) return nullptr;
  // Not on disk since macOS 11, but dlopen finds it in the shared cache.
  if (Library core = openLibrary("/usr/lib/libicucore.A.dylib")) {
    if (fill(core, nullptr, -1)) return &gTable;
    closeLibrary(core);
  }
  return nullptr;
}

#else

const Functions *tryVersion(int version) {
  const std::string n = std::to_string(version);
  Library i18n = openLibrary("libicui18n.so." + n);
  if (i18n == nullptr) return nullptr;
  Library uc = openLibrary("libicuuc.so." + n);
  if (fill(i18n, uc, version)) return &gTable;
  if (uc != nullptr) closeLibrary(uc);
  closeLibrary(i18n);
  return nullptr;
}

const Functions *search(int requested) {
  if (requested == 0) return nullptr;
  if (requested > 0) return tryVersion(requested);
  for (int version = 100; version >= kMinimumVersion; --version) {
    if (const Functions *f = tryVersion(version)) return f;
  }
  return nullptr;
}

#endif

}  // namespace

const Functions *load() {
  static const Functions *const table = [] {
    const int requested = requestedVersion();
    const Functions *f = search(requested);
    if (f == nullptr && requested != 0) {
      std::fprintf(
          stderr,
          "intl: no usable system ICU (version %d or later); Intl uses its "
          "built-in en-US fallback\n",
          kMinimumVersion);
    }
    return f;
  }();
  return table;
}

}  // namespace rnqjs::intl::icu
