/*
 * Copyright (c) Ammar Ahmed.
 * SPDX-License-Identifier: MIT
 *
 * A minimal third-party Node-API addon, used to PROVE the dependency contract.
 *
 * Its whole point is what it does NOT do:
 *
 *   - it includes <node_api.h> and nothing else -- no quickjs.h, no
 *     rnqjs_napi.h, no header from cpp/vendor/;
 *   - it is compiled by consumer-test/CMakeLists.txt with the single line
 *     `target_link_libraries(rnqjs_napi_consumer PRIVATE rnqjs_napi)` and no
 *     manual include paths at all;
 *   - it is byte-for-byte the source you would write for Node.
 *
 * If this stops compiling, the contract described in modules/napi/README.md
 * has been broken -- which is the point. A dependency contract nobody compiled
 * against is not a contract.
 */

#include <node_api.h>

static napi_value Add(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value argv[2];
  double a = 0, b = 0;
  napi_value result;

  if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok) return NULL;
  if (argc < 2) {
    napi_throw_type_error(env, NULL, "expected two numbers");
    return NULL;
  }
  if (napi_get_value_double(env, argv[0], &a) != napi_ok) return NULL;
  if (napi_get_value_double(env, argv[1], &b) != napi_ok) return NULL;
  if (napi_create_double(env, a + b, &result) != napi_ok) return NULL;
  return result;
}

/* Exercises the version-management surface, so the consumer also asserts that
 * napi_get_version links -- it did not, before this port. */
static napi_value Version(napi_env env, napi_callback_info info) {
  (void)info;
  uint32_t v = 0;
  napi_value result;
  if (napi_get_version(env, &v) != napi_ok) return NULL;
  if (napi_create_uint32(env, v, &result) != napi_ok) return NULL;
  return result;
}

static napi_value Init(napi_env env, napi_value exports) {
  napi_property_descriptor desc[] = {
      {"add", NULL, Add, NULL, NULL, NULL, napi_default, NULL},
      {"version", NULL, Version, NULL, NULL, NULL, napi_default, NULL},
  };
  if (napi_define_properties(env, exports, 2, desc) != napi_ok) return NULL;
  return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
