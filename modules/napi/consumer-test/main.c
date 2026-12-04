/*
 * Copyright (c) Ammar Ahmed.
 * SPDX-License-Identifier: MIT
 *
 * The embedder half of the consumer test: creates a runtime, registers the
 * addon statically (no dlopen), and asserts the addon answers correctly.
 *
 * This is the shape an app takes -- see modules/napi/README.md, "Static
 * linking, not .node files". The addon's napi_register_module_v1 is called
 * directly by name; nothing is loaded at runtime.
 *
 * Exit 0 on success, non-zero with a message on failure. No test framework, on
 * purpose: this must be buildable by anyone with a compiler and the two
 * targets, since that is exactly what it is asserting.
 */

#include <stdio.h>
#include <string.h>

#include <node_api.h>
#include <rnqjs_napi.h>

/* Provided by example_addon.c via NAPI_MODULE(). */
extern napi_value napi_register_module_v1(napi_env env, napi_value exports);

#define REQUIRE(cond, msg)                                                     \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "consumer-test FAIL: %s (%s:%d)\n", msg, __FILE__,       \
              __LINE__);                                                       \
      return 1;                                                                \
    }                                                                          \
  } while (0)

int main(void) {
  napi_runtime rt = NULL;
  napi_env env = NULL;
  REQUIRE(qjs_create_runtime(&rt) == napi_ok, "qjs_create_runtime");
  REQUIRE(qjs_create_napi_env(&env, rt) == napi_ok, "qjs_create_napi_env");

  napi_handle_scope scope;
  REQUIRE(napi_open_handle_scope(env, &scope) == napi_ok, "open handle scope");

  napi_value exports;
  REQUIRE(napi_create_object(env, &exports) == napi_ok, "create exports");
  napi_value module = napi_register_module_v1(env, exports);
  REQUIRE(module != NULL, "napi_register_module_v1 returned NULL");

  /* add(2, 3) === 5 */
  napi_value add, a, b, ret;
  double out = 0;
  REQUIRE(napi_get_named_property(env, module, "add", &add) == napi_ok, "get add");
  REQUIRE(napi_create_double(env, 2, &a) == napi_ok, "create 2");
  REQUIRE(napi_create_double(env, 3, &b) == napi_ok, "create 3");
  {
    napi_value args[2] = {a, b};
    napi_value undef;
    REQUIRE(napi_get_undefined(env, &undef) == napi_ok, "undefined");
    REQUIRE(napi_call_function(env, undef, add, 2, args, &ret) == napi_ok, "call add");
  }
  REQUIRE(napi_get_value_double(env, ret, &out) == napi_ok, "read result");
  REQUIRE(out == 5.0, "add(2,3) != 5");

  /* The addon is reachable from JavaScript exactly as `require()` would give
   * it, which is what an embedder actually needs to demonstrate. */
  {
    napi_value global, script, evaluated;
    uint32_t version = 0;
    REQUIRE(napi_get_global(env, &global) == napi_ok, "get global");
    REQUIRE(napi_set_named_property(env, global, "addon", module) == napi_ok, "install addon");
    const char *src = "addon.add(40, 2)";
    REQUIRE(napi_create_string_utf8(env, src, NAPI_AUTO_LENGTH, &script) == napi_ok, "make script");
    REQUIRE(qjs_execute_script(env, script, "consumer-test", &evaluated) == napi_ok, "eval");
    REQUIRE(napi_get_value_double(env, evaluated, &out) == napi_ok, "read eval result");
    REQUIRE(out == 42.0, "addon.add(40,2) != 42 from JS");

    REQUIRE(napi_get_version(env, &version) == napi_ok, "napi_get_version");
    REQUIRE(version == RNQJS_NODE_API_SUPPORTED_VERSION_MAX,
            "napi_get_version disagrees with RNQJS_NODE_API_SUPPORTED_VERSION_MAX");
  }

  napi_close_handle_scope(env, scope);
  qjs_free_napi_env(env);
  qjs_free_runtime(rt);
  printf("consumer-test OK\n");
  return 0;
}
